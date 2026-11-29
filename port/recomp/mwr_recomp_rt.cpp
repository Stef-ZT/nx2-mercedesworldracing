// Portable part of the whole-game recompiler runtime: the address -> function table that indirect
// calls dispatch through, host functions, traps. Platform code (host_posix.cpp and the Switch host) supplies
// mwr_host_unknown() for addresses that are neither lifted nor host functions, and mwr_host_log().
#include "mwr_recomp.h"
#include "mwr_recomp_host.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>

// 1: lock-releasing zero stores are release stores (mwr_recomp.h MREL); set by the host before the game's threads start
extern "C" int mwr_weak_memory = 0;

namespace {
// open-addressing table, power-of-two size, key 0 = empty (no function lives at address 0)
uint32_t* g_keys;
MwrFn* g_vals;
uint32_t g_mask, g_count;
HostFn g_host[kHostFnMax];
const char* g_host_names[kHostFnMax];
uint32_t g_host_n;
// import tracing: the first N calls into the platform layer are logged (MWR_TRACE_IMPORTS=<N>, any other value: all).
// Off by default (builds 4-5 traced 40000 on the Switch for the start-up crash: 3 MB of log).
std::atomic<int64_t> g_trace_host_left{[] {
    if (const char* e = getenv("MWR_TRACE_IMPORTS")) { long long n = atoll(e); return (int64_t)(n > 0 ? n : INT64_MAX); }
    return (int64_t)0;
}()};
thread_local uint32_t t_host_index;              // the host function being dispatched (generic stubs read it)

inline uint32_t hash(uint32_t a) { a ^= a >> 15; a *= 0x2c1b3c6du; a ^= a >> 12; return a; }

void grow()
{
    uint32_t n = g_mask ? (g_mask + 1) * 2 : 1u << 18;
    uint32_t* keys = (uint32_t*)calloc(n, 4);
    MwrFn* vals = (MwrFn*)calloc(n, sizeof(MwrFn));
    for (uint32_t i = 0; g_mask && i <= g_mask; ++i)
        if (g_keys[i])
        {
            uint32_t j = hash(g_keys[i]) & (n - 1);
            while (keys[j]) j = (j + 1) & (n - 1);
            keys[j] = g_keys[i];
            vals[j] = g_vals[i];
        }
    free(g_keys);
    free(g_vals);
    g_keys = keys;
    g_vals = vals;
    g_mask = n - 1;
    mwr_fn_slots = vals;
}
} // namespace
// starts the import trace now for n calls (MWR_TRACE_AT_FRAME, pal_d3d9.cpp)
void mwr_trace_imports_now(int64_t n) { g_trace_host_left.store(n); }

extern "C" void mwr_register_functions(const uint32_t* addrs, const MwrFn* fns, uint32_t n)
{
    for (uint32_t i = 0; i < n; ++i)
    {
        if ((g_count + 1) * 2 > g_mask)
            grow();
        uint32_t j = hash(addrs[i]) & g_mask;
        while (g_keys[j] && g_keys[j] != addrs[i]) j = (j + 1) & g_mask;
        if (!g_keys[j]) ++g_count;
        g_keys[j] = addrs[i];
        g_vals[j] = fns[i];
    }
}

MwrFn mwr_lookup(uint32_t addr)
{
    if (!g_mask) return nullptr;
    uint32_t j = hash(addr) & g_mask;
    while (g_keys[j])
    {
        if (g_keys[j] == addr) return g_vals[j];
        j = (j + 1) & g_mask;
    }
    return nullptr;
}

uint32_t mwr_function_count() { return g_count; }

MwrFn* mwr_fn_slots;
// a miss of a call site's inline cache: look the target up, remember (target, slot) at the site, call it. The table
// only grows while the shards register (static constructors), so a slot stays valid for the whole run.
extern "C" void mwr_dispatch_ic(MwrCpu& s, uint32_t addr, uint64_t* ic)
{
    if (addr - mwr_host_base() < 16u * g_host_n) return mwr_dispatch(s, addr);   // an import: as before
    if (g_mask && addr)
    {
        uint32_t j = hash(addr) & g_mask;
        while (g_keys[j])
        {
            if (g_keys[j] == addr)
            {
                __atomic_store_n(ic, ((uint64_t)addr << 32) | j, __ATOMIC_RELAXED);
                return g_vals[j](s);
            }
            j = (j + 1) & g_mask;
        }
    }
    mwr_dispatch(s, addr);
}

uint32_t mwr_host_register(const char* name, HostFn fn)
{
    if (g_host_n >= kHostFnMax) { mwr_host_log("[recomp] too many host functions\n"); abort(); }
    g_host[g_host_n] = fn;
    g_host_names[g_host_n] = name;
    return mwr_host_base() + 16u * g_host_n++;
}

uint32_t mwr_host_current() { return t_host_index; }

#ifdef MWR_CALL_TRACE
// The first thread to enter recompiled code (the game's main thread) writes its first 4M function entries to the file
// named by MWR_CALL_TRACE_FILE, as little-endian u32 addresses (tools compare two builds' files).
namespace {
FILE* g_trace_file;
uint32_t g_trace_n;
thread_local int t_trace_role;   // 0 unknown, 1 traced, 2 not traced
std::atomic<bool> g_trace_claimed;
}
extern "C" void mwr_trace_enter(uint32_t addr)
{
    if (t_trace_role == 0)
    {
        bool f = false;
        t_trace_role = g_trace_claimed.compare_exchange_strong(f, true) ? 1 : 2;
        if (t_trace_role == 1 && getenv("MWR_CALL_TRACE_FILE")) g_trace_file = fopen(getenv("MWR_CALL_TRACE_FILE"), "wb");
    }
    if (t_trace_role != 1 || !g_trace_file || g_trace_n >= (4u << 20)) return;
    fwrite(&addr, 4, 1, g_trace_file);
    if ((++g_trace_n & 0xfff) == 0) fflush(g_trace_file);
}
#endif

const char* mwr_host_name(uint32_t addr)
{
    uint32_t i = (addr - mwr_host_base()) / 16u;
    return i < g_host_n ? g_host_names[i] : "?";
}

extern "C" void mwr_dispatch(MwrCpu& s, uint32_t addr)
{
    if (MwrFn f = mwr_lookup(addr))
        return f(s);
    uint32_t hb = mwr_host_base();
    if (addr - hb < 16u * g_host_n && (addr - hb) % 16u == 0)
    {
        t_host_index = (addr - hb) / 16u;
        if (g_trace_host_left.load(std::memory_order_relaxed) <= 0)
            return g_host[(addr - hb) / 16u](s);
        const char* nm = g_host_names[(addr - hb) / 16u];
        // the frequent ones stay out (TlsGetValue only when it finds nothing)
        static const char* const kQuiet[] = {"GetCurrentThreadId", "EnterCriticalSection", "LeaveCriticalSection",
                                             "HeapSize", "TryEnterCriticalSection", "InterlockedIncrement",
                                             "InterlockedDecrement", "GetTickCount", "QueryPerformanceCounter", "timeGetTime",
                                             "HeapAlloc", "HeapFree", "HeapReAlloc", "GetLastError", "SetLastError", "TlsSetValue", "ReadFile", "SetFilePointer"};
        for (const char* q : kQuiet)
            if (!strcmp(nm, q)) return g_host[(addr - hb) / 16u](s);
        uint32_t ret = M32(s.esp), a0 = M32(s.esp + 4), a1 = M32(s.esp + 8), a2 = M32(s.esp + 12);
        g_host[(addr - hb) / 16u](s);
        if (!strcmp(nm, "TlsGetValue") && s.eax) return;
        if (g_trace_host_left.fetch_sub(1) <= 0) return;
        char buf[200];
        snprintf(buf, sizeof buf, "[host] %s(%08x, %08x, %08x) -> %08x (from %08x)%c", g_host_names[(addr - hb) / 16u], a0, a1,
                 a2, s.eax, ret, 10);
        mwr_host_log(buf);
        return;
    }
    mwr_host_unknown(s, addr);
}

extern "C" void mwr_rtrap(MwrCpu& s, uint32_t addr, const char* what)
{
    char buf[256];
    snprintf(buf, sizeof buf, "[recomp] trap at %08x: %s (eax=%08x ecx=%08x edx=%08x esp=%08x ebp=%08x)\n", addr, what,
             s.eax, s.ecx, s.edx, s.esp, s.ebp);
    mwr_host_log(buf);
    mwr_host_fatal(s, addr, what);
}

extern "C" void mwr_rtrap_soft(uint32_t addr, const char* what)
{
    static uint32_t seen[256];
    static uint32_t nseen;
    for (uint32_t i = 0; i < nseen; ++i)
        if (seen[i] == addr) return;
    if (nseen < 256) seen[nseen++] = addr;
    char buf[256];
    snprintf(buf, sizeof buf, "[recomp] warning at %08x: %s\n", addr, what);
    mwr_host_log(buf);
}

// Host -> guest call: arguments are pushed right to left (stdcall/cdecl), then a sentinel return address. Returns
// eax; the callee's pop (stdcall) or the caller's cleanup (cdecl) are both handled by restoring esp.
uint32_t mwr_guest_call(MwrCpu& s, uint32_t fn, const uint32_t* args, int nargs)
{
    uint32_t esp0 = s.esp;
    for (int i = nargs - 1; i >= 0; --i)
        PUSH(args[i]);
    PUSH(kGuestReturnSentinel);
    mwr_dispatch(s, fn);
    s.esp = esp0;
    return s.eax;
}
