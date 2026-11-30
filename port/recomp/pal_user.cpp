// PAL user group: user32 (one main window, its class, a message queue, window procedures called on the guest), gdi32,
// comctl32, shell32, ole32, winmm's mmio, WinSock (no network) and XInput.
#include <chrono>
#include <thread>
#include "guest_mem.h"
#include "pal.h"
#include "pal_fs.h"
#include <stdlib.h>

uint32_t pal_dshow_create(uint32_t clsid);   // pal_dshow.cpp: the DirectShow filter graph

#include <stdio.h>
#include <string.h>

#ifdef MWR_HAVE_VORBIS
#include <vorbis/vorbisfile.h>
#endif

#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace {
#define A(i) harg(s, (i))
#define RET(v, n) return hret(s, (uint32_t)(v), (n))
#define RETC(v) do { s.eax = (uint32_t)(v); s.esp += 4; return; } while (0)   // cdecl: the caller pops

struct Window
{
    uint32_t wndproc = 0, style = 0, exstyle = 0, userdata = 0;
    int x = 0, y = 0, w = 1280, h = 720;
    std::string cls, title;
};
std::mutex g_mx;
std::map<std::string, uint32_t> g_classes;     // class name (lower case) -> window procedure
std::map<uint32_t, Window> g_windows;          // HWND -> window
uint32_t g_next_hwnd = 0x00010010u;
uint32_t g_main_hwnd;
struct Msg { uint32_t hwnd, msg, wp, lp; };
std::deque<Msg> g_queue;
int g_cursor_count;
int g_screen_w = 1280, g_screen_h = 720;

std::string lower(const char* p)
{
    std::string s(p ? p : "");
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

uint32_t call_wndproc(MwrCpu& s, uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp)
{
    uint32_t proc;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        auto it = g_windows.find(hwnd);
        proc = it == g_windows.end() ? 0 : it->second.wndproc;
    }
    if (!proc) return 0;
    uint32_t args[4] = {hwnd, msg, wp, lp};
    return mwr_guest_call(s, proc, args, 4);
}

// ---- user32 ------------------------------------------------------------------------------------------------------
void u_RegisterClassA(MwrCpu& s)
{
    uint32_t wc = A(0);
    const char* name = gstr(M32(wc + 36));
    std::lock_guard<std::mutex> lk(g_mx);
    g_classes[lower(name)] = M32(wc + 4);
    RET(0xc000 + g_classes.size(), 1);                       // an atom
}
void u_CreateWindowExA(MwrCpu& s)
{
    uint32_t a[12];
    for (int i = 0; i < 12; ++i) a[i] = A(i);
    Window w;
    w.exstyle = a[0];
    w.cls = gstr(a[1]) && (a[1] >> 16) ? gstr(a[1]) : "";
    w.title = a[2] ? gstr(a[2]) : "";
    w.style = a[3];
    w.x = (int)a[4]; w.y = (int)a[5];
    if ((int)a[6] > 0) w.w = (int)a[6];
    if ((int)a[7] > 0) w.h = (int)a[7];
    uint32_t hwnd;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        auto it = g_classes.find(lower(w.cls.c_str()));
        w.wndproc = it == g_classes.end() ? 0 : it->second;
        hwnd = g_next_hwnd += 0x10;
        g_windows[hwnd] = w;
        if (!g_main_hwnd && !a[8]) g_main_hwnd = hwnd;
    }
    char buf[200];
    snprintf(buf, sizeof buf, "[user] CreateWindowExA(\"%s\", \"%s\", %dx%d) -> %08x%c", w.cls.c_str(), w.title.c_str(),
             w.w, w.h, hwnd, 10);
    mwr_host_log(buf);
    // WM_CREATE with a CREATESTRUCTA, as CreateWindowEx sends it before returning
    uint32_t cs = gcalloc(1, 48);
    M32(cs + 0) = a[11]; M32(cs + 4) = a[10]; M32(cs + 8) = a[9]; M32(cs + 12) = a[8];
    M32(cs + 16) = w.h; M32(cs + 20) = w.w; M32(cs + 24) = w.y; M32(cs + 28) = w.x;
    M32(cs + 32) = w.style; M32(cs + 36) = a[2]; M32(cs + 40) = a[1]; M32(cs + 44) = w.exstyle;
    call_wndproc(s, hwnd, 0x0001, 0, cs);
    gfree(cs);
    RET(hwnd, 12);
}
void u_DestroyWindow(MwrCpu& s)
{
    call_wndproc(s, A(0), 0x0002, 0, 0);                     // WM_DESTROY
    std::lock_guard<std::mutex> lk(g_mx);
    g_windows.erase(A(0));
    RET(1, 1);
}
void u_DefWindowProcA(MwrCpu& s)
{
    if (A(1) == 0x0010)                                      // WM_CLOSE -> DestroyWindow
    {
        uint32_t hwnd = A(0);
        call_wndproc(s, hwnd, 0x0002, 0, 0);
    }
    RET(0, 4);
}
void u_PeekMessageA(MwrCpu& s)
{
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_queue.empty()) RET(0, 5);
    Msg m = g_queue.front();
    if (A(4) & 1) g_queue.pop_front();                       // PM_REMOVE
    uint32_t p = A(0);
    M32(p) = m.hwnd; M32(p + 4) = m.msg; M32(p + 8) = m.wp; M32(p + 12) = m.lp; M32(p + 16) = 0; M32(p + 20) = 0; M32(p + 24) = 0;
    RET(1, 5);
}
// GetMessageA(msg, hwnd, min, max): waits for the next message; 0 for WM_QUIT
void u_GetMessageA(MwrCpu& s)
{
    for (;;)
    {
        {
            std::lock_guard<std::mutex> lk(g_mx);
            if (!g_queue.empty())
            {
                Msg m = g_queue.front();
                g_queue.pop_front();
                uint32_t p = A(0);
                M32(p) = m.hwnd; M32(p + 4) = m.msg; M32(p + 8) = m.wp; M32(p + 12) = m.lp; M32(p + 16) = 0; M32(p + 20) = 0; M32(p + 24) = 0;
                RET(m.msg == 0x12 ? 0 : 1, 4);
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
void u_TranslateMessage(MwrCpu& s) { RET(1, 1); }
void u_DispatchMessageA(MwrCpu& s)
{
    uint32_t p = A(0);
    uint32_t r = call_wndproc(s, M32(p), M32(p + 4), M32(p + 8), M32(p + 12));
    RET(r, 1);
}
void u_SendMessageA(MwrCpu& s) { uint32_t r = call_wndproc(s, A(0), A(1), A(2), A(3)); RET(r, 4); }
void u_GetSystemMetrics(MwrCpu& s)
{
    switch (A(0))
    {
    case 0: case 78: RET(g_screen_w, 1);                     // SM_CXSCREEN, SM_CXVIRTUALSCREEN
    case 1: case 79: RET(g_screen_h, 1);
    case 80: RET(1, 1);                                      // SM_CMONITORS
    default: RET(0, 1);
    }
}
void u_AdjustWindowRect(MwrCpu& s) { RET(1, 3); }
void u_AdjustWindowRectEx(MwrCpu& s) { RET(1, 4); }
void u_GetClientRect(MwrCpu& s)
{
    std::lock_guard<std::mutex> lk(g_mx);
    auto it = g_windows.find(A(0));
    uint32_t r = A(1);
    M32(r) = 0; M32(r + 4) = 0;
    M32(r + 8) = it == g_windows.end() ? g_screen_w : it->second.w;
    M32(r + 12) = it == g_windows.end() ? g_screen_h : it->second.h;
    RET(1, 2);
}
void u_SetWindowPos(MwrCpu& s)
{
    std::lock_guard<std::mutex> lk(g_mx);
    auto it = g_windows.find(A(0));
    if (it != g_windows.end() && !(A(6) & 1) && (int)A(4) > 0) { it->second.w = (int)A(4); it->second.h = (int)A(5); }
    RET(1, 7);
}
void u_true1(MwrCpu& s) { RET(1, 1); }
void u_true2(MwrCpu& s) { RET(1, 2); }
void u_zero0(MwrCpu& s) { RET(0, 0); }
void u_zero1(MwrCpu& s) { RET(0, 1); }
void u_zero2(MwrCpu& s) { RET(0, 2); }
void u_GetActiveWindow(MwrCpu& s) { RET(g_main_hwnd, 0); }
void u_SetForegroundWindow(MwrCpu& s) { RET(1, 1); }
void u_ShowCursor(MwrCpu& s) { g_cursor_count += A(0) ? 1 : -1; RET(g_cursor_count, 1); }
void u_GetDoubleClickTime(MwrCpu& s) { RET(500, 0); }
void u_LoadIconA(MwrCpu& s) { RET(0x00020001, 2); }
void u_LoadCursorA(MwrCpu& s) { RET(0x00020003, 2); }
void u_GetWindowLongA(MwrCpu& s)
{
    std::lock_guard<std::mutex> lk(g_mx);
    auto it = g_windows.find(A(0));
    if (it == g_windows.end()) RET(0, 2);
    int32_t idx = (int32_t)A(1);
    RET(idx == -16 ? it->second.style : idx == -20 ? it->second.exstyle : idx == -4 ? it->second.wndproc :
        idx == -21 ? it->second.userdata : 0, 2);
}
void u_GetClassLongA(MwrCpu& s) { RET(0, 2); }
void u_GetClassNameA(MwrCpu& s)
{
    std::lock_guard<std::mutex> lk(g_mx);
    auto it = g_windows.find(A(0));
    std::string n = it == g_windows.end() ? "" : it->second.cls;
    strncpy(gbuf(A(1)), n.c_str(), A(2));
    RET(n.size(), 3);
}
void u_GetWindowTextA(MwrCpu& s)
{
    std::lock_guard<std::mutex> lk(g_mx);
    auto it = g_windows.find(A(0));
    std::string n = it == g_windows.end() ? "" : it->second.title;
    if (A(2)) { strncpy(gbuf(A(1)), n.c_str(), A(2) - 1); gbuf(A(1))[A(2) - 1] = 0; }
    RET(n.size(), 3);
}
void u_SetWindowTextA(MwrCpu& s)
{
    std::lock_guard<std::mutex> lk(g_mx);
    auto it = g_windows.find(A(0));
    if (it != g_windows.end()) it->second.title = gstr(A(1));
    RET(1, 2);
}
void u_SetWindowsHookExA(MwrCpu& s) { RET(0x00030001, 4); }  // a hook handle; the hook is never called
void u_CallNextHookEx(MwrCpu& s) { RET(0, 4); }
void u_EnumChildWindows(MwrCpu& s) { RET(1, 3); }
void u_EnumDisplayDevicesA(MwrCpu& s)
{
    if (A(0) || A(1) != 0) RET(0, 4);                        // one adapter
    uint32_t d = A(2);
    memset(gbuf(d + 4), 0, 420);
    strcpy(gbuf(d + 4), "\\\\.\\DISPLAY1");
    strcpy(gbuf(d + 36), "Vulkan");
    M32(d + 164) = 0x5;                                      // attached to desktop, primary
    RET(1, 4);
}
void u_GetWindow(MwrCpu& s) { RET(0, 2); }
void u_SendInput(MwrCpu& s) { RET(0, 3); }
void u_GetAsyncKeyState(MwrCpu& s) { RET(0, 1); }
void u_FindWindowA(MwrCpu& s) { RET(0, 2); }
void u_SwapMouseButton(MwrCpu& s) { RET(0, 1); }

// ---- gdi32, comctl32, shell32 --------------------------------------------------------------------------------------
void g_GetStockObject(MwrCpu& s) { RET(0x00040000 + A(0), 1); }
void c_InitCommonControlsEx(MwrCpu& s) { RET(1, 1); }
void c_ImageList_LoadImageA(MwrCpu& s) { RET(0, 7); }
void c_ImageList_Destroy(MwrCpu& s) { RET(1, 1); }
void sh_CommandLineToArgvW(MwrCpu& s)
{
    // argv = {"mbwr_pc.exe"}: an array of pointers followed by the strings, freed by LocalFree in the game
    static const uint16_t w[] = {'F', 'a', 'l', 'l', 'o', 'u', 't', '3', '.', 'e', 'x', 'e', 0};
    static uint32_t arg0 = gstatic_buf(w, sizeof w);
    uint32_t argv = gcalloc(2, 4);                           // freed by the game (LocalFree -> heap_free ignores it)
    M32(argv) = arg0;
    if (A(1)) M32(A(1)) = 1;
    RET(argv, 2);
}
void sh_ShellExecuteA(MwrCpu& s) { RET(2, 6); }              // <= 32: failure, the game carries on

// ---- ole32 (DirectShow is not there: music players fall back) ---------------------------------------------------------
void o_CoInitialize(MwrCpu& s) { RET(0, 1); }
void o_CoInitializeEx(MwrCpu& s) { RET(0, 2); }
void o_CoUninitialize(MwrCpu& s) { RET(0, 0); }
void o_CoCreateInstance(MwrCpu& s)
{
    uint32_t obj = pal_media_create(A(0));                     // multimedia streaming (World Racing: videos, music)
    if (!obj) obj = pal_dshow_create(A(0));                  // the DirectShow filter graph (music)
    if (A(4)) M32(A(4)) = obj;
    RET(obj ? 0 : 0x80040154u, 5);                           // REGDB_E_CLASSNOTREG
}
void o_CoFreeUnusedLibraries(MwrCpu& s) { RET(0, 0); }
void o_CoTaskMemAlloc(MwrCpu& s) { RET(gmalloc(A(0) ? A(0) : 1), 1); }
void o_CoTaskMemFree(MwrCpu& s) { gfree(A(0)); RET(0, 1); }

// ---- winmm mmio: RIFF/WAV parsing for the game's sounds ----------------------------------------------------------------
// A file opens whole into memory (by name through pal_fs, or from the caller's memory block with FOURCC_MEM); the
// handle keeps a read position. mmioGetInfo/mmioAdvance expose the whole file as the I/O buffer.
struct Mmio { uint32_t data = 0, size = 0, pos = 0; bool owned = false; };
std::mutex g_mmio_mx;
std::map<uint32_t, Mmio*> g_mmio;
uint32_t g_mmio_next = 0x6d000010;
Mmio* mmio(uint32_t h)
{
    std::lock_guard<std::mutex> lk(g_mmio_mx);
    auto it = g_mmio.find(h);
    return it == g_mmio.end() ? nullptr : it->second;
}
uint32_t fcc(const char* c) { return (uint32_t)c[0] | ((uint32_t)c[1] << 8) | ((uint32_t)c[2] << 16) | ((uint32_t)c[3] << 24); }

void m_mmioOpenA(MwrCpu& s)
{
    uint32_t name = A(0), info = A(1), flags = A(2);
    Mmio* m = new Mmio;
    static int logged = 0;
    if (info && M32(info + 4) == fcc("MEM "))
    {
        m->data = M32(info + 24);
        m->size = M32(info + 20);
    }
    else if (info && M32(info + 8))
    {   // the caller's own I/O procedure (the game reads WAVs out of its BSA archives this way): open, read it all,
        // close, then parse from memory. MMIOM_READ 0, MMIOM_OPEN 3, MMIOM_CLOSE 4; the proc keeps its state in the
        // MMIOINFO, so it gets a private copy as on Windows.
        uint32_t proc = M32(info + 8);
        uint32_t mi = gcalloc(1, 72);
        memcpy(gbuf(mi), gbuf(info), 72);
        M32(mi + 44) = 0;
        uint32_t open_args[4] = {mi, 3, name, 0};
        if (mwr_guest_call(s, proc, open_args, 4) == 0)
        {
            std::string all;
            uint32_t chunk = gmalloc(65536);
            for (;;)
            {
                uint32_t read_args[4] = {mi, 0, chunk, 65536};
                int32_t n = (int32_t)mwr_guest_call(s, proc, read_args, 4);
                if (n <= 0) break;
                all.append((const char*)MWR_P(chunk), (size_t)n);
            }
            gfree(chunk);
            uint32_t close_args[4] = {mi, 4, 0, 0};
            mwr_guest_call(s, proc, close_args, 4);
            m->size = (uint32_t)all.size();
            m->data = gmalloc(m->size ? m->size : 4);
            memcpy((void*)MWR_P(m->data), all.data(), all.size());
            m->owned = true;
        }
        gfree(mi);
    }
    else if (name)
    {
        PalFile* f = pal_fs_open(gstr(name), "rb");
        if (f)
        {
            std::string all;
            char chunk[65536];
            for (size_t n; (n = pal_fs_read(chunk, sizeof chunk, f)) > 0;) all.append(chunk, n);
            pal_fs_close(f);
            m->size = (uint32_t)all.size();
            m->data = gmalloc(m->size ? m->size : 4);
            memcpy((void*)MWR_P(m->data), all.data(), all.size());
            m->owned = true;
        }
    }
    if (logged < 8)
    {
        ++logged;
        char msg[300];
        snprintf(msg, sizeof msg, "[mmio] open %s info %08x fcc %08x ioproc %08x flags %08x -> %u bytes%c", name ? gstr(name) : "(null)",
                 info, info ? M32(info + 4) : 0, info ? M32(info + 8) : 0, flags, m->data ? m->size : 0, 10);
        mwr_host_log(msg);
    }
    if (!m->data) { delete m; if (info) M32(info + 12) = 257; RET(0, 3); }   // MMIOERR_FILENOTFOUND
    std::lock_guard<std::mutex> lk(g_mmio_mx);
    uint32_t h = g_mmio_next += 16;
    g_mmio[h] = m;
    RET(h, 3);
}
void m_mmioClose(MwrCpu& s)
{
    std::lock_guard<std::mutex> lk(g_mmio_mx);
    auto it = g_mmio.find(A(0));
    if (it != g_mmio.end())
    {
        if (it->second->owned) gfree(it->second->data);
        delete it->second;
        g_mmio.erase(it);
    }
    RET(0, 2);
}
void m_mmioRead(MwrCpu& s)
{
    Mmio* m = mmio(A(0));
    if (!m) RET(0xffffffffu, 3);
    uint32_t n = A(2);
    if (m->pos >= m->size) n = 0;
    else if (n > m->size - m->pos) n = m->size - m->pos;
    memcpy(gbuf(A(1)), (const void*)MWR_P(m->data + m->pos), n);
    m->pos += n;
    RET(n, 3);
}
// MMCKINFO: ckid, cksize, fccType, dwDataOffset, dwFlags
void m_mmioDescend(MwrCpu& s)
{
    Mmio* m = mmio(A(0));
    uint32_t ck = A(1), parent = A(2), flags = A(3);
    if (!m) RET(265, 4);
    uint32_t end = parent ? M32(parent + 12) + M32(parent + 4) : m->size;
    if (end > m->size) end = m->size;
    uint32_t want_id = (flags & 0x10) ? M32(ck) : (flags & 0x20) ? fcc("RIFF") : (flags & 0x40) ? fcc("LIST") : 0;
    uint32_t want_type = (flags & 0x60) ? M32(ck + 8) : 0;
    uint32_t pos = m->pos;
    while (pos + 8 <= end)
    {
        const uint8_t* d = (const uint8_t*)MWR_P(m->data);
        uint32_t id, size;
        memcpy(&id, d + pos, 4);
        memcpy(&size, d + pos + 4, 4);
        bool riff = id == fcc("RIFF") || id == fcc("LIST");
        uint32_t type = 0;
        if (riff && pos + 12 <= end) memcpy(&type, d + pos + 8, 4);
        if (!want_id || (id == want_id && (!want_type || type == want_type)))
        {
            M32(ck) = id;
            M32(ck + 4) = size;
            M32(ck + 8) = riff ? type : 0;
            M32(ck + 12) = pos + 8;
            M32(ck + 16) = 0;
            m->pos = pos + 8 + (riff ? 4 : 0);
            RET(0, 4);
        }
        pos += 8 + size + (size & 1);
    }
    RET(265, 4);                                                    // MMIOERR_CHUNKNOTFOUND
}
void m_mmioAscend(MwrCpu& s)
{
    Mmio* m = mmio(A(0));
    if (!m) RET(265, 3);
    uint32_t ck = A(1);
    uint32_t size = M32(ck + 4);
    m->pos = M32(ck + 12) + size + (size & 1);
    RET(0, 3);
}
// MMIOINFO: dwFlags 0, fccIOProc 4, pIOProc 8, wErrorRet 12, htask 16, cchBuffer 20, pchBuffer 24, pchNext 28,
// pchEndRead 32, pchEndWrite 36, lBufOffset 40, lDiskOffset 44, adwInfo 48, reserved 60/64, hmmio 68
void m_mmioGetInfo(MwrCpu& s)
{
    Mmio* m = mmio(A(0));
    if (!m) RET(258, 3);
    uint32_t i = A(1);
    memset(gbuf(i), 0, 72);
    M32(i + 20) = m->size;
    M32(i + 24) = m->data;
    M32(i + 28) = m->data + m->pos;
    M32(i + 32) = m->data + m->size;
    M32(i + 36) = m->data + m->size;
    M32(i + 44) = m->size;
    M32(i + 68) = A(0);
    RET(0, 3);
}
void m_mmioAdvance(MwrCpu& s)
{
    Mmio* m = mmio(A(0));
    if (!m) RET(258, 3);
    uint32_t i = A(1);
    if (i)
    {
        uint32_t next = M32(i + 28);
        if (next >= m->data && next <= m->data + m->size) m->pos = next - m->data;
        M32(i + 28) = m->data + m->pos;
        M32(i + 32) = m->data + m->size;
    }
    RET(0, 3);
}

// ---- WinSock: no network -------------------------------------------------------------------------------------------
void w_WSAStartup(MwrCpu& s) { RET(10091, 2); }             // WSASYSNOTREADY
void w_WSAGetLastError(MwrCpu& s) { RET(10091, 0); }
void w_fail_n(MwrCpu& s, int n) { hret(s, 0xffffffffu, n); }
void w_socket(MwrCpu& s) { w_fail_n(s, 3); }
void w_err1(MwrCpu& s) { w_fail_n(s, 1); }
void w_err2(MwrCpu& s) { w_fail_n(s, 2); }
void w_err3(MwrCpu& s) { w_fail_n(s, 3); }
void w_err4(MwrCpu& s) { w_fail_n(s, 4); }
void w_err5(MwrCpu& s) { w_fail_n(s, 5); }
void w_htons(MwrCpu& s) { uint32_t v = A(0) & 0xffff; RET(((v >> 8) | (v << 8)) & 0xffff, 1); }
void w_inet_addr(MwrCpu& s) { RET(0xffffffffu, 1); }
void w_inet_ntoa(MwrCpu& s) { static uint32_t z = gstatic_str("0.0.0.0"); RET(z, 1); }
void w_gethostbyname(MwrCpu& s) { RET(0, 1); }
void w_gethostname(MwrCpu& s) { if (A(1)) strncpy(gbuf(A(0)), "localhost", A(1)); RET(0, 2); }
void w_FDIsSet(MwrCpu& s) { RET(0, 2); }

// ---- XInput: one host gamepad, with the XINPUT_STATE layout ------------------------------------------
std::mutex g_gamepad_mutex;
bool g_gamepad_connected;
uint32_t g_gamepad_packet, g_gamepad_buttons, g_gamepad_left, g_gamepad_right;

void x_XInputGetState(MwrCpu& s)
{
    if (A(0) == 0)
    {
        std::lock_guard<std::mutex> lock(g_gamepad_mutex);
        if (g_gamepad_connected)
        {
            const uint32_t state = A(1);
            if (!state) RET(87, 2); // ERROR_INVALID_PARAMETER
            M32(state) = g_gamepad_packet;
            M32(state + 4) = g_gamepad_buttons;
            M32(state + 8) = g_gamepad_left;
            M32(state + 12) = g_gamepad_right;
            RET(0, 2);
        }
    }
    RET(1167, 2); // ERROR_DEVICE_NOT_CONNECTED
}

void x_XInputSetState(MwrCpu& s)
{
    std::lock_guard<std::mutex> lock(g_gamepad_mutex);
    if (A(0) == 0 && g_gamepad_connected) RET(0, 2);   // vibration: accepted, not played
    RET(1167, 2);
}

// ---- libvorbisfile (cdecl): Ogg Vorbis voices ----------------------------------------------------------------------------
// ov_open_callbacks reads the whole stream through the game's own callbacks and decodes it into 16-bit PCM, which
// ov_read then serves. Without a decoder opening reports OV_ENOTVORBIS and the game skips the line. ov_info always answers a valid
// description (the game divides by the rate).
struct OvFile
{
    uint32_t pcm = 0, frames = 0, channels = 2, rate = 44100, pos = 0;   // pcm: int16 interleaved (page malloc)
    uint32_t info = 0;                                                  // guest vorbis_info
    uint32_t datasource = 0, close_fn = 0;
};
std::mutex g_ov_mx;
std::map<uint32_t, OvFile*> g_ov;
bool g_ov_decoder;
uint32_t g_vorbis_info[8] = {0, 2, 44100, 0, 0, 0, 0, 0};    // vorbis_info: version, channels, rate, bitrates

#ifdef MWR_HAVE_VORBIS
// native hosts: the whole stream decoded with libvorbisfile into 16-bit PCM in guest memory
struct MemStream { const std::string* data; size_t pos; };
size_t ms_read(void* p, size_t size, size_t n, void* d)
{
    MemStream* m = (MemStream*)d;
    size_t want = size * n, left = m->data->size() - m->pos;
    if (want > left) want = left;
    memcpy(p, m->data->data() + m->pos, want);
    m->pos += want;
    return size ? want / size : 0;
}
int ms_seek(void* d, ogg_int64_t off, int whence)
{
    MemStream* m = (MemStream*)d;
    int64_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (int64_t)m->pos : (int64_t)m->data->size();
    int64_t at = base + off;
    if (at < 0 || at > (int64_t)m->data->size()) return -1;
    m->pos = (size_t)at;
    return 0;
}
long ms_tell(void* d) { return (long)((MemStream*)d)->pos; }
bool vorbis_decode(const std::string& all, uint32_t& pcm, uint32_t& frames, uint32_t& channels, uint32_t& rate)
{
    MemStream ms{&all, 0};
    OggVorbis_File vf;
    ov_callbacks cb{ms_read, ms_seek, nullptr, ms_tell};
    if (ov_open_callbacks(&ms, &vf, nullptr, 0, cb) != 0) return false;
    vorbis_info* vi = ov_info(&vf, -1);
    channels = vi ? (uint32_t)vi->channels : 0;
    rate = vi ? (uint32_t)vi->rate : 0;
    std::vector<char> out;
    char tmp[16384];
    int section = 0;
    for (;;)
    {
        long n = ov_read(&vf, tmp, sizeof tmp, 0, 2, 1, &section);
        if (n == OV_HOLE) continue;
        if (n <= 0) break;
        out.insert(out.end(), tmp, tmp + n);
    }
    ov_clear(&vf);
    if (!channels || !rate || out.empty() || out.size() > 0x7fffffffu) return false;
    frames = (uint32_t)(out.size() / (2 * channels));
    pcm = gmalloc((uint32_t)out.size());
    if (!pcm) return false;
    memcpy((void*)MWR_P(pcm), out.data(), out.size());
    return true;
}
#endif
OvFile* ov(uint32_t vf)
{
    std::lock_guard<std::mutex> lk(g_ov_mx);
    auto it = g_ov.find(vf);
    return it == g_ov.end() ? nullptr : it->second;
}

void ov_open_callbacks_(MwrCpu& s)
{
    uint32_t ds = A(0), vf = A(1), initial = A(2), ibytes = A(3), read_fn = A(4), close_fn = A(6);
#if defined(MWR_HAVE_VORBIS)
    if (!read_fn) RETC(0xFFFFFF7Cu);                                     // OV_ENOTVORBIS (-132)
#else
    if (!g_ov_decoder || !read_fn) RETC(0xFFFFFF7Cu);                  // OV_ENOTVORBIS (-132)
#endif
    std::string all;
    if (initial && ibytes) all.append((const char*)MWR_P(initial), ibytes);
    uint32_t chunk = gmalloc(65536);
    for (;;)
    {
        uint32_t args[4] = {chunk, 1, 65536, ds};
        uint32_t n = mwr_guest_call(s, read_fn, args, 4);
        if (!n || n > 65536) break;
        all.append((const char*)MWR_P(chunk), n);
    }
    gfree(chunk);
#if   defined(MWR_HAVE_VORBIS)
    OvFile* f = new OvFile;
    // A failed open must not reach the game: a game may delete its file object on failure but keep
    // the pointer, and its cleanup deletes it again (use after free). An
    // undecodable stream becomes one frame of silence instead, which the game plays and ends normally.
    if (!g_ov_decoder || !vorbis_decode(all, f->pcm, f->frames, f->channels, f->rate))
    {
        static int warned;
        if (g_ov_decoder && warned++ < 20)
        {
            char m[160];
            snprintf(m, sizeof m, "[vorbis] vf %08x: %u bytes not decoded: silence\n", vf, (unsigned)all.size());
            mwr_host_log(m);
        }
        f->channels = 1;
        f->rate = 44100;
        f->frames = 1;
        f->pcm = gcalloc(1, 2);
    }
    f->datasource = ds;
    f->close_fn = close_fn;
    f->info = gcalloc(8, 4);
    M32(f->info + 4) = f->channels;
    M32(f->info + 8) = f->rate;
    std::lock_guard<std::mutex> lk(g_ov_mx);
    OvFile*& slot = g_ov[vf];
    if (slot) mwr_host_log("[vorbis] reopened without ov_clear\n");
    slot = f;
    RETC(0);
#else
    RETC(0xFFFFFF7Cu);
#endif
}
void ov_info_(MwrCpu& s)
{
    OvFile* f = ov(A(0));
    static uint32_t gi = gstatic_buf(g_vorbis_info, sizeof g_vorbis_info);   // the default info, in guest memory
    RETC(f ? f->info : gi);
}
void ov_pcm_total_(MwrCpu& s)
{
    OvFile* f = ov(A(0));
    s.edx = 0;
    RETC(f ? f->frames : 0);
}
// ov_read(vf, buffer, length, bigendianp, word, sgned, bitstream): 16-bit little-endian signed samples
void ov_read_(MwrCpu& s)
{
    OvFile* f = ov(A(0));
    if (A(6)) M32(A(6)) = 0;
    if (!f) RETC(0);
    uint32_t total = f->frames * f->channels * 2;
    uint32_t n = A(2) & ~1u;
    if (f->pos >= total) RETC(0);
    if (n > total - f->pos) n = total - f->pos;
    memcpy(gbuf(A(1)), (const void*)MWR_P(f->pcm + f->pos), n);
    f->pos += n;
    RETC(n);
}
void ov_clear_(MwrCpu& s)
{
    OvFile* f = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_ov_mx);
        auto it = g_ov.find(A(0));
        if (it != g_ov.end()) { f = it->second; g_ov.erase(it); }
    }
    if (f)
    {
        if (f->close_fn) { uint32_t args[1] = {f->datasource}; mwr_guest_call(s, f->close_fn, args, 1); }
        gfree(f->pcm);
        pal_mem_add(PAL_MEM_VORBIS, -(int64_t)f->frames * f->channels * 2);
        pal_mem_add(PAL_MEM_VORBIS_N, -1);
        gfree(f->info);
        delete f;
    }
    RETC(0);
}
void ov_seekable_(MwrCpu& s) { RETC(ov(A(0)) ? 1 : 0); }     // decoded whole: the game sizes its buffer from ov_pcm_total only when seekable
void ov_zero_(MwrCpu& s) { RETC(0); }

// ---- d3d9 module function ---------------------------------------------------------------------------------------------
void d_D3DPERF_SetOptions(MwrCpu& s) { RET(0, 1); }

const PalEntry kUser[] = {
    {"GetMessageA", u_GetMessageA},
    {"RegisterClassA", u_RegisterClassA}, {"CreateWindowExA", u_CreateWindowExA}, {"DestroyWindow", u_DestroyWindow},
    {"DefWindowProcA", u_DefWindowProcA}, {"PeekMessageA", u_PeekMessageA}, {"TranslateMessage", u_TranslateMessage},
    {"DispatchMessageA", u_DispatchMessageA}, {"SendMessageA", u_SendMessageA}, {"GetSystemMetrics", u_GetSystemMetrics},
    {"AdjustWindowRect", u_AdjustWindowRect}, {"AdjustWindowRectEx", u_AdjustWindowRectEx},
    {"GetClientRect", u_GetClientRect}, {"SetWindowPos", u_SetWindowPos}, {"ShowWindow", u_true2},
    {"UpdateWindow", u_true1}, {"GetActiveWindow", u_GetActiveWindow}, {"SetForegroundWindow", u_SetForegroundWindow},
    {"ShowCursor", u_ShowCursor}, {"GetDoubleClickTime", u_GetDoubleClickTime}, {"LoadIconA", u_LoadIconA},
    {"LoadCursorA", u_LoadCursorA}, {"GetWindowLongA", u_GetWindowLongA}, {"GetClassLongA", u_GetClassLongA},
    {"GetClassNameA", u_GetClassNameA}, {"GetWindowTextA", u_GetWindowTextA}, {"SetWindowTextA", u_SetWindowTextA},
    {"SetWindowsHookExA", u_SetWindowsHookExA}, {"CallNextHookEx", u_CallNextHookEx},
    {"UnhookWindowsHookEx", u_true1}, {"EnumChildWindows", u_EnumChildWindows},
    {"EnumDisplayDevicesA", u_EnumDisplayDevicesA}, {"GetWindow", u_GetWindow}, {"SendInput", u_SendInput},
    {"GetAsyncKeyState", u_GetAsyncKeyState}, {"FindWindowA", u_FindWindowA}, {"SwapMouseButton", u_SwapMouseButton},
    {"GetStockObject", g_GetStockObject}, {"InitCommonControlsEx", c_InitCommonControlsEx},
    {"ImageList_LoadImageA", c_ImageList_LoadImageA}, {"ImageList_Destroy", c_ImageList_Destroy},
    {"CommandLineToArgvW", sh_CommandLineToArgvW}, {"ShellExecuteA", sh_ShellExecuteA},
    {"CoInitialize", o_CoInitialize}, {"CoInitializeEx", o_CoInitializeEx}, {"CoUninitialize", o_CoUninitialize},
    {"CoCreateInstance", o_CoCreateInstance}, {"CoFreeUnusedLibraries", o_CoFreeUnusedLibraries},
    {"CoTaskMemAlloc", o_CoTaskMemAlloc}, {"CoTaskMemFree", o_CoTaskMemFree},
    {"mmioOpenA", m_mmioOpenA}, {"mmioClose", m_mmioClose}, {"mmioDescend", m_mmioDescend},
    {"mmioAscend", m_mmioAscend}, {"mmioAdvance", m_mmioAdvance}, {"mmioGetInfo", m_mmioGetInfo}, {"mmioRead", m_mmioRead},
    {"WSAStartup", w_WSAStartup}, {"WSAGetLastError", w_WSAGetLastError}, {"socket", w_socket},
    {"closesocket", w_err1}, {"accept", w_err3}, {"bind", w_err3}, {"connect", w_err3}, {"listen", w_err2},
    {"ioctlsocket", w_err3}, {"recv", w_err4}, {"send", w_err4}, {"select", w_err5}, {"setsockopt", w_err5},
    {"WSAAsyncSelect", w_err4}, {"htons", w_htons}, {"ntohs", w_htons}, {"inet_addr", w_inet_addr},
    {"inet_ntoa", w_inet_ntoa}, {"gethostbyname", w_gethostbyname}, {"gethostname", w_gethostname},
    {"__WSAFDIsSet", w_FDIsSet},
    {"XInputGetState", x_XInputGetState}, {"XInputSetState", x_XInputSetState},
    {"ov_open_callbacks", ov_open_callbacks_}, {"ov_info", ov_info_}, {"ov_pcm_total", ov_pcm_total_},
    {"ov_read", ov_read_}, {"ov_clear", ov_clear_}, {"ov_seekable", ov_seekable_},
    {"D3DPERF_SetOptions", d_D3DPERF_SetOptions},
    {nullptr, nullptr}};
} // namespace

void mwr_gamepad(int connected, uint32_t buttons, uint32_t left, uint32_t right)
{
    std::lock_guard<std::mutex> lock(g_gamepad_mutex);
    if (g_gamepad_connected == bool(connected) && g_gamepad_buttons == buttons &&
        g_gamepad_left == left && g_gamepad_right == right) return;
    g_gamepad_connected = connected;
    g_gamepad_buttons = buttons;
    g_gamepad_left = left;
    g_gamepad_right = right;
    ++g_gamepad_packet;
}

const PalEntry* pal_user_entries() { return kUser; }

// the host pad as mwr_gamepad last reported it (DirectInput joystick in pal_input.cpp)
bool pal_gamepad_state(uint32_t* buttons, uint32_t* left, uint32_t* right)
{
    std::lock_guard<std::mutex> lock(g_gamepad_mutex);
    *buttons = g_gamepad_buttons; *left = g_gamepad_left; *right = g_gamepad_right;
    return g_gamepad_connected;
}

// pads 2.. (split screen: player 2's controller as the game's second DirectInput game pad); pad 0 = mwr_gamepad
namespace { struct HostPad { bool connected; uint32_t buttons, left, right; }; HostPad g_more_pads[3]; }
void mwr_gamepad_n(int pad, int connected, uint32_t buttons, uint32_t left, uint32_t right)
{
    if (pad == 0) { mwr_gamepad(connected, buttons, left, right); return; }
    if (pad < 1 || pad > 3) return;
    std::lock_guard<std::mutex> lock(g_gamepad_mutex);
    g_more_pads[pad - 1] = {connected != 0, buttons, left, right};
}
bool pal_gamepad_state_n(int pad, uint32_t* buttons, uint32_t* left, uint32_t* right)
{
    if (pad == 0) return pal_gamepad_state(buttons, left, right);
    *buttons = *left = *right = 0;
    if (pad < 1 || pad > 3) return false;
    std::lock_guard<std::mutex> lock(g_gamepad_mutex);
    const HostPad& h = g_more_pads[pad - 1];
    if (!h.connected) return false;
    *buttons = h.buttons; *left = h.left; *right = h.right;
    return true;
}
void pal_vorbis_enable_decoder() { g_ov_decoder = true; }

void pal_user_set_screen(int w, int h) { g_screen_w = w; g_screen_h = h; }
void pal_user_post(uint32_t msg, uint32_t wp, uint32_t lp)
{
    std::lock_guard<std::mutex> lk(g_mx);
    g_queue.push_back({g_main_hwnd, msg, wp, lp});
}
uint32_t pal_user_main_window() { return g_main_hwnd; }
