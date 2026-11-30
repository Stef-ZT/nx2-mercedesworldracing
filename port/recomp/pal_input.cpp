// PAL input group: DirectInput8 as guest COM objects (pal_com.h). Keyboard and mouse report the host's input
// (pal_input_key / pal_input_mouse, fed by the host); with no input they report idle devices.
#include "pal_com.h"
#include "pal.h"
#include "pal_sound.h"

#include <stdio.h>

#include <string.h>
#include <ctype.h>
#include <string>

#include <stdlib.h>

#include <chrono>
#include <deque>
#include <mutex>
#include <thread>

namespace {
#define A(i) harg(s, (i))
#define RET(v, n) return hret(s, (uint32_t)(v), (n))

struct Event { uint32_t ofs, data; };
const uint32_t kPadGuid = 0x50414431u;  // instance GUID of the virtual pad (first word; the rest as GUID_Joystick)
struct Device
{
    bool mouse;
    std::deque<Event> events;      // buffered data (GetDeviceData)
    bool pad = false;              // a virtual gamepad (DIJOYSTATE)
    int pad_index = 0;             // which host pad (0 = player 1, 1 = player 2: pal_gamepad_state_n)
    int32_t lo = 0, hi = 65535;    // axis range (DIPROP_RANGE)
};
std::mutex g_mx;
uint8_t g_keys[256];               // DIK_ scan codes, 0x80 = down
int32_t g_dx, g_dy, g_dz;          // mouse deltas since the last GetDeviceState
uint8_t g_buttons[8];
Device g_keyboard{false, {}}, g_mouse{true, {}}, g_pad{false, {}, true}, g_pad2{false, {}, true, 1};
uint32_t g_seq;

Device* dev(MwrCpu& s) { return (Device*)com_host(A(0)); }
}  // namespace
uint32_t dik_to_vk(int dik);
void mwr_image_range(uint32_t* lo, uint32_t* hi);
namespace {

// The pad in the menus (World Racing's front end reads window key messages, the race reads DirectInput): d-pad and left
// stick = arrow keys (held: repeat), Switch A = Return, Switch B = Escape, X = Del and Y = Ins (the script's own X and Y
// buttons: its X/Y pictures are the Del/Ins key pictures on the PC), + = Escape. Del removes an event from the race
// schedule and edits the plate text, Ins edits a player's name. Only messages are sent, the DirectInput keyboard stays
// untouched, except + also holds Escape there (pause in a race).
void post_key(int dik, bool down)
{
    uint32_t vk = dik_to_vk(dik);
    uint32_t lp = 1u | ((uint32_t)(dik & 0x7f) << 16) | (dik & 0x80 ? 1u << 24 : 0) | (down ? 0 : 0xC0000000u);
    pal_user_post(down ? 0x100u : 0x101u, vk, lp);
    if (down && (vk == 0x0D || vk == 0x1B)) pal_user_post(0x102u, vk, lp);
}
void pad_keys()
{
    uint32_t b = 0, l = 0, r = 0;
    if (!pal_gamepad_state(&b, &l, &r)) b = l = 0;
    int16_t lx = (int16_t)(l & 0xffff), ly = (int16_t)(l >> 16);
    const int kT = 16000;
    struct K { int dik; bool on; };
    K keys[] = {{0xC8, (b & 1) || ly > kT}, {0xD0, (b & 2) || ly < -kT}, {0xCB, (b & 4) || lx < -kT}, {0xCD, (b & 8) || lx > kT},
                {0x1C, (b & 0x1000) != 0}, {0x01, (b & 0x2000) != 0},     // A Return, B Esc (Switch labels; + is plus_key's)
                {0xD3, (b & 0x4000) != 0}, {0xD2, (b & 0x8000) != 0}};    // X Del, Y Ins
    static bool was[8];
    static std::chrono::steady_clock::time_point next[8];
    auto now = std::chrono::steady_clock::now();
    for (int i = 0; i < 8; ++i)
    {
        if (keys[i].on && !was[i]) { post_key(keys[i].dik, true); next[i] = now + std::chrono::milliseconds(400); }
        else if (keys[i].on && i < 4 && now >= next[i]) { post_key(keys[i].dik, true); next[i] = now + std::chrono::milliseconds(120); }
        else if (!keys[i].on && was[i]) post_key(keys[i].dik, false);
        was[i] = keys[i].on;
    }
}

// ---- IDirectInputDevice8A ----------------------------------------------------------------------------------------
void d_ok1(MwrCpu& s) { RET(0, 1); }     // Acquire, Unacquire, Poll (this only)
void d_ok2(MwrCpu& s) { RET(0, 2); }     // SetDataFormat, SetEventNotification
void d_ok3(MwrCpu& s) { RET(0, 3); }     // SetCooperativeLevel, SetProperty, GetProperty
void d_GetCapabilities(MwrCpu& s)
{
    uint32_t c = A(1);
    uint32_t size = M32(c);
    memset(gbuf(c + 4), 0, size > 4 ? size - 4 : 0);
    M32(c + 4) = 0x5;                                    // DIDC_ATTACHED | DIDC_POLLEDDEVICE
    M32(c + 8) = dev(s)->pad ? 0x115 : dev(s)->mouse ? 0x12 : 0x13;   // DI8DEVTYPE_GAMEPAD (standard) / MOUSE / KEYBOARD
    M32(c + 12) = dev(s)->pad ? 8 : dev(s)->mouse ? 3 : 0;            // axes
    M32(c + 16) = dev(s)->pad ? 12 : dev(s)->mouse ? 8 : 256;         // buttons
    if (dev(s)->pad && M32(c) >= 24) M32(c + 20) = 1;                  // POVs
    RET(0, 2);
}
// The host pad as a DirectInput game pad, Xbox-style layout (XInput-style state from pal_gamepad_state):
//   lX/lY left stick, lRx/lRy right stick, lZ triggers combined (centre at rest, right trigger lowers it as the
//   Xbox 360 DirectInput driver does), slider 0 right trigger, slider 1 left trigger (rest at the minimum);
//   buttons 0 A, 1 B, 2 X, 3 Y, 4 LB, 5 RB, 6 Back, 7 Start, 8 left stick, 9 right stick, 10 LT, 11 RT; POV d-pad
// Menus or race: the race HUD was drawn in the last second (pal_d3d_hud_ms).
bool in_race()
{
    long long now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    return now - pal_d3d_hud_ms() < 1000;
}
void pad_state(Device* d, uint32_t out, uint32_t cb)
{
    uint8_t st[80] = {};
    uint32_t b = 0, l = 0, r = 0;
    pal_gamepad_state_n(d->pad_index, &b, &l, &r);
    // Controller 1 in the menus: only as keys (pad_keys), as the game's own pad reading there would count each press
    // twice, and the split-screen menus read player 1 (port 1) from the keyboard only. Controller 2 stays a pad.
    if (d->pad_index == 0 && !in_race() && !getenv("MWR_PAD_KEYS_OFF")) b = l = r = 0;
    auto axis = [&](int v, bool flip) {                  // -32768..32767 -> range
        double t = (v + 32768.0) / 65535.0;
        if (flip) t = 1.0 - t;
        return (int32_t)(d->lo + t * (double)(d->hi - d->lo) + 0.5);
    };
    auto unit = [&](double t) { return (int32_t)(d->lo + t * (double)(d->hi - d->lo) + 0.5); };
    int32_t ax[8];
    ax[0] = axis((int16_t)(l & 0xffff), false);
    ax[1] = axis((int16_t)(l >> 16), true);            // DirectInput: down is positive
    double lt = ((b >> 16) & 0xff) / 255.0, rt = ((b >> 24) & 0xff) / 255.0;
    ax[2] = unit(0.5 + 0.5 * lt - 0.5 * rt);
    ax[3] = axis((int16_t)(r & 0xffff), false);
    ax[4] = axis((int16_t)(r >> 16), true);
    ax[5] = unit(0.5);
    ax[6] = unit(rt);
    ax[7] = unit(lt);
    memcpy(st, ax, 32);
    bool up = b & 1, down = b & 2, left = b & 4, right = b & 8;
    int32_t pov = -1;
    if (up) pov = right ? 4500 : left ? 31500 : 0;
    else if (down) pov = right ? 13500 : left ? 22500 : 18000;
    else if (right) pov = 9000;
    else if (left) pov = 27000;
    uint32_t povs[4] = {(uint32_t)pov, 0xffffffffu, 0xffffffffu, 0xffffffffu};
    memcpy(st + 32, povs, 16);
    // + (0x0010, Start) is not a pad button for the game: in the pause menu it confirmed "Continue" in the same moment it
    // opened (plus_key: + is Escape in a race)
    static const uint32_t kBit[10] = {0x1000, 0x2000, 0x4000, 0x8000, 0x0100, 0x0200, 0x0020, 0, 0x0040, 0x0080};
    for (int i = 0; i < 10; ++i) st[48 + i] = (b & kBit[i]) ? 0x80 : 0;
    st[48 + 10] = lt > 0.5 ? 0x80 : 0;
    st[48 + 11] = rt > 0.5 ? 0x80 : 0;
    memcpy(gbuf(out), st, cb < 80 ? cb : 80);
    if (cb > 80) memset(gbuf(out + 80), 0, cb - 80);
}
void d_SetProperty(MwrCpu& s)
{
    Device* d = dev(s);
    if (d->pad && A(1) == 4)                             // DIPROP_RANGE (applied to every axis)
    {
        uint32_t p = A(2);
        d->lo = (int32_t)M32(p + 16); d->hi = (int32_t)M32(p + 20);
    }
    RET(0, 3);
}
// GetObjectInfo(this, DIDEVICEOBJECTINSTANCEA*, obj, how): the pad's objects by offset (DIPH_BYOFFSET)
void d_GetObjectInfo(MwrCpu& s)
{
    Device* d = dev(s);
    uint32_t p = A(1), obj = A(2), how = A(3);
    if (how != 1) RET(0x80070002u, 4);
    uint32_t type;
    const char* name;
    char kname[16];
    if (!d->pad)
    {                                                    // keyboard: every scan code; mouse: 3 axes, 8 buttons
        if (d->mouse ? obj >= 20 : obj >= 256) RET(0x80070002u, 4);
        snprintf(kname, sizeof kname, d->mouse ? "Mouse %u" : "Key %u", obj);
        uint32_t size = M32(p);
        memset(gbuf(p + 4), 0, size > 4 ? size - 4 : 0);
        M32(p + 20) = obj;
        M32(p + 24) = d->mouse ? (obj < 12 ? 0x1 | ((obj / 4) << 8) : 0xC | ((obj - 12) << 8)) : 0xC | (obj << 8);
        snprintf(gbuf(p + 32), 260, "%s", kname);
        RET(0, 4);
    }
    static const char* const kAxis[6] = {"X Axis", "Y Axis", "Z Axis", "X Rotation", "Y Rotation", "Z Rotation"};
    static const char* const kBtn[12] = {"A", "B", "X", "Y", "LB", "RB", "Back", "Start", "Left Stick", "Right Stick",
                                         "Left Trigger", "Right Trigger"};
    if (obj < 24 && obj % 4 == 0) { type = 0x2 | ((obj / 4) << 8); name = kAxis[obj / 4]; }      // DIDFT_ABSAXIS
    else if (obj == 24 || obj == 28) { type = 0x2 | ((6 + (obj - 24) / 4) << 8); name = obj == 24 ? "Right Trigger" : "Left Trigger"; }
    else if (obj == 32) { type = 0x10; name = "D-Pad"; }                                         // DIDFT_POV
    else if (obj >= 48 && obj < 60) { type = 0xC | ((obj - 48) << 8); name = kBtn[obj - 48]; }    // DIDFT_PSHBUTTON
    else RET(0x80070002u, 4);
    uint32_t size = M32(p);
    memset(gbuf(p + 4), 0, size > 4 ? size - 4 : 0);
    M32(p + 20) = obj;                                   // dwOfs (after dwSize and guidType)
    M32(p + 24) = type;
    snprintf(gbuf(p + 32), 260, "%s", name);
    RET(0, 4);
}

// + in a race: Escape, as a DirectInput key and as window messages (the game wants both), which opens the pause menu.
// "In a race": the race HUD was drawn in the last second (pal_d3d_hud_ms); + again closes the pause menu (no HUD while it
// is open). In the other menus + does nothing (A confirms, B goes back).
void plus_key()
{
    static bool was, paused;
    static long long sent_ms;
    uint32_t b = 0, l = 0, r = 0;
    bool on = pal_gamepad_state(&b, &l, &r) && (b & 0x0010);
    if (pal_gamepad_state_n(1, &b, &l, &r) && (b & 0x0010)) on = true;     // player 2's + pauses too
    long long now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    bool race = now - pal_d3d_hud_ms() < 1000;
    if (paused && pal_d3d_hud_ms() > sent_ms + 700) paused = false;    // the race goes on (Continue with A)
    if (on && !was)
    {
        char m[96];
        snprintf(m, sizeof m, "[input] +: %s\n", race ? "Escape (race)" : paused ? "Escape (pause menu)" : "not in a race");
        mwr_host_log(m);
        if (race || paused)
        {
            paused = race;
            sent_ms = now;
            pal_input_key(0x01, true);
            std::thread([] {
                std::this_thread::sleep_for(std::chrono::milliseconds(120));
                pal_input_key(0x01, false);
            }).detach();
        }
    }
    was = on;
}
void d_GetDeviceState(MwrCpu& s)
{
    if (!dev(s)->mouse && !dev(s)->pad) plus_key();
    if (!dev(s)->mouse) pal_start_tick(s);
    // Controller 1 outside races: key presses (pad_keys: A Return, B Esc, X Del, Y Ins, d-pad/stick arrows), and pad_state hides it
    // from the game there (its own pad reading would count each press twice; the split-screen menus read player 1 from
    // the keyboard). Videos: the game reads only the keyboard. MWR_PAD_KEYS_OFF=1: the old way (the game reads the pad).
    static const bool pad_keys_on = getenv("MWR_PAD_KEYS") != nullptr, pad_keys_off = getenv("MWR_PAD_KEYS_OFF") != nullptr;
    if (!dev(s)->mouse && !dev(s)->pad && (pad_keys_on || pal_media_video_playing() || (!pad_keys_off && !in_race())))
    { std::lock_guard<std::mutex> lk(g_mx); pad_keys(); }
    if (!dev(s)->pad) { static int n[2]; if (n[dev(s)->mouse]++ == 0) mwr_host_log(dev(s)->mouse ? "[input] GetDeviceState (mouse)\n" : "[input] GetDeviceState (keyboard)\n"); }     // the main thread's input poll: a safe point for console lines
    uint32_t cb = A(1), out = A(2);
    if (dev(s)->pad)
    {
        static int n;
        if (n++ == 0) mwr_host_log("[input] the game polls the pad\n");
        static int n2;
        if (dev(s)->pad_index == 1 && n2++ == 0) mwr_host_log("[input] the game polls pad 2\n");
        pad_state(dev(s), out, cb);
        RET(0, 3);
    }
    std::lock_guard<std::mutex> lk(g_mx);
    memset(gbuf(out), 0, cb);
    if (!dev(s)->mouse)
    {
        memcpy(gbuf(out), g_keys, cb < 256 ? cb : 256);
        // the pad on the keyboard's driving keys (World Racing's default control device is the keyboard): RT/ZR
        // accelerates (Up), LT/ZL brakes (Down), left stick or d-pad steers (Left/Right). Analog steering: pick
        // "Controller" under Options > Game Controls.
        uint32_t b = 0, l = 0, r = 0;
        if (cb >= 256 && pal_gamepad_state(&b, &l, &r))
        {
            int16_t lx = (int16_t)(l & 0xffff);
            uint8_t* k = (uint8_t*)gbuf(out);
            if (((b >> 24) & 0xff) > 76) k[0xC8] = 0x80;
            if (((b >> 16) & 0xff) > 76) k[0xD0] = 0x80;
            if (lx < -12000 || (b & 4)) k[0xCB] = 0x80;
            if (lx > 12000 || (b & 8)) k[0xCD] = 0x80;
            // the other driving keys (the game's defaults; the Switch host maps its buttons by label, A = 0x1000 ...
            // Y = 0x8000): Y handbrake (Alt), X camera (F1), R/L shift up/down (Shift/Ctrl, manual gearbox), - reset
            // the car (R); right stick: down looks back (Space), left/right looks left/right in the cockpit (Q/W)
            int16_t rx = (int16_t)(r & 0xffff), ry = (int16_t)(r >> 16);
            if (b & 0x8000) k[0x38] = 0x80;
            if (b & 0x4000) k[0x3B] = 0x80;
            if (b & 0x0200) k[0x2A] = 0x80;
            if (b & 0x0100) k[0x1D] = 0x80;
            if (b & 0x0020) k[0x13] = 0x80;
            if (ry < -16000 || (b & 0x0080)) k[0x39] = 0x80;
            if (rx < -16000) k[0x10] = 0x80;
            if (rx > 16000) k[0x11] = 0x80;
        }
    }
    else
    {
        M32(out) = (uint32_t)g_dx; M32(out + 4) = (uint32_t)g_dy;
        if (cb >= 12) M32(out + 8) = (uint32_t)g_dz;
        for (uint32_t i = 0; i < 8 && 12 + i < cb; ++i) M8(out + 12 + i) = g_buttons[i];
        g_dx = g_dy = g_dz = 0;
    }
    RET(0, 3);
}
void d_GetDeviceData(MwrCpu& s)
{
    { static int n[4]; int t = dev(s)->mouse ? 0 : !dev(s)->pad ? 1 : 2 + dev(s)->pad_index;
      if (n[t]++ == 0) { static const char* const kN[4] = {"mouse", "keyboard", "pad", "pad 2"}; char m[64];
                         snprintf(m, sizeof m, "[input] GetDeviceData (%s)\n", kN[t]); mwr_host_log(m); } }
    uint32_t cbo = A(1), rg = A(2), pn = A(3), flags = A(4);
    std::lock_guard<std::mutex> lk(g_mx);
    Device* d = dev(s);
    uint32_t want = M32(pn), n = 0;
    while (n < want && n < d->events.size())
    {
        const Event& e = d->events[n];
        if (rg)
        {
            uint32_t p = rg + n * cbo;
            memset(gbuf(p), 0, cbo);
            M32(p) = e.ofs; M32(p + 4) = e.data; M32(p + 12) = ++g_seq;
        }
        ++n;
    }
    if (!(flags & 1))                                    // DIGDD_PEEK leaves them
        d->events.erase(d->events.begin(), d->events.begin() + n);
    M32(pn) = n;
    RET(0, 5);
}
void d_GetDeviceInfo(MwrCpu& s)
{
    uint32_t p = A(1), size = M32(p);
    memset(gbuf(p + 4), 0, size > 4 ? size - 4 : 0);
    M32(p + 36) = dev(s)->pad ? 0x115 : dev(s)->mouse ? 0x12 : 0x13;
    RET(0, 2);
}

// ---- IDirectInput8A ------------------------------------------------------------------------------------------------
void i_CreateDevice(MwrCpu& s)
{
    static ComClass* cls = com_class("IDirectInputDevice8A", {
        {"GetCapabilities", d_GetCapabilities}, {"SetProperty", d_SetProperty}, {"GetObjectInfo", d_GetObjectInfo}, {"GetProperty", d_ok3},
        {"Acquire", d_ok1}, {"Unacquire", d_ok1}, {"GetDeviceState", d_GetDeviceState},
        {"GetDeviceData", d_GetDeviceData}, {"SetDataFormat", d_ok2}, {"SetEventNotification", d_ok2},
        {"SetCooperativeLevel", d_ok3}, {"GetDeviceInfo", d_GetDeviceInfo}, {"Poll", d_ok1}});
    uint32_t guid = A(1);
    bool mouse = M32(guid) == 0x6F1D2B60u;               // GUID_SysMouse (GUID_SysKeyboard is ...61)
    bool pad = M32(guid) == kPadGuid, pad2 = M32(guid) == kPadGuid + 1;
    M32(A(2)) = com_new(cls, pad2 ? &g_pad2 : pad ? &g_pad : mouse ? &g_mouse : &g_keyboard);
    RET(0, 4);
}
// EnumDevices(this, type, callback, ref, flags): keyboard, mouse and the game pad (World Racing enumerates everything
// and opens keyboards and game controllers by their instance GUID)
void i_EnumDevices(MwrCpu& s)
{
    uint32_t type = A(1), cb = A(2), ref = A(3);
    struct Dev { uint32_t guid, devtype; const char* name; };
    // the pad first: World Racing makes the first game controller it finds the default control device of new profiles
    // controller 2 (player 2 in split screen) is listed with controller 1 even while it is not connected yet: the game
    // looks for controllers only at start, and a second controller may be connected later
    static const Dev kDevs[] = {{kPadGuid, 0x0115, "Controller"}, {kPadGuid + 1, 0x0115, "Controller 2"},
                                {0x6F1D2B61u, 0x0413, "Keyboard"}, {0x6F1D2B60u, 0x0112, "Mouse"}};
    uint32_t inst = gmalloc(0x244);
    for (const Dev& d : kDevs)
    {
        uint32_t t = d.devtype & 0xff;
        bool want = type == 0 || type == t || (type == 4 && t >= 0x14) || (type == 3 && t == 0x13) || (type == 2 && t == 0x12);
        if (!want) continue;
        if (d.guid == kPadGuid || d.guid == kPadGuid + 1)
        { uint32_t b, l, r; if (!pal_gamepad_state(&b, &l, &r) && !getenv("MWR_PAD_ALWAYS")) continue; }
        memset(gbuf(inst), 0, 0x244);
        M32(inst) = 0x244;
        M32(inst + 4) = d.guid; M32(inst + 8) = 0x11CF0000u | 0xE91E; M32(inst + 12) = 0x4544C000u; M32(inst + 16) = 0x00005453u;
        M32(inst + 20) = d.guid; M32(inst + 24) = 0x0000E91Eu;
        M32(inst + 36) = d.devtype;
        snprintf(gbuf(inst + 40), 260, "%s", d.name);
        snprintf(gbuf(inst + 300), 260, "%s", d.name);
        uint32_t args[2] = {inst, ref};
        if (!mwr_guest_call(s, cb, args, 2)) break;     // DIENUM_STOP
    }
    gfree(inst);
    RET(0, 5);
}
void i_GetDeviceStatus(MwrCpu& s) { RET(M32(A(1)) == 0x6F1D2B60u || M32(A(1)) == 0x6F1D2B61u ? 0 : 0x80040154u, 2); }

// World Racing's default layout for a game pad (new control settings of a pad, e.g. player 2 in split screen): 16
// actions of (kind 0 button/key or 1 axis, source 0 keyboard or 1 the pad, index). The game's own table drives with
// A/B and keeps handbrake, camera, reset and look-back on keyboard keys, which in split screen are player 1's. Here the
// pad gets them all, on this layer's pad buttons (0 A, 1 B, 2 X, 3 Y, 4 L, 5 R, 6 -, 9 R3, 10 ZL, 11 ZR): ZR gas, ZL
// brake, Y handbrake, X camera, R/L shift up/down, - reset, R3 look back (1.1.6 and 1.1.7: the same table).
void patch_pad_defaults()
{
    static bool done;
    if (done) return;
    done = true;
    static const int16_t kGame[48] = {1, 1, 0, 1, 1, 0, 0, 1, 0, 0, 1, 1, -1, 0, 0, -1, 0, 0, 0, 0, 25, 0, 0, 56, 0, 0, 59,
                                      0, 1, 2, 0, 1, 3, 0, 0, 19, 0, 0, 57, -1, 0, 0, -1, 0, 0, -1, 0, 0};
    static const int16_t kNew[48] = {1, 1, 0, 1, 1, 0, 0, 1, 11, 0, 1, 10, -1, 0, 0, -1, 0, 0, 0, 0, 25, 0, 1, 3, 0, 1, 2,
                                     0, 1, 5, 0, 1, 4, 0, 1, 6, 0, 1, 9, -1, 0, 0, -1, 0, 0, -1, 0, 0};
    uint32_t lo = 0, hi = 0;
    mwr_image_range(&lo, &hi);
    if (getenv("MWR_PAD_DEFAULTS_GAME") || hi <= lo + sizeof kGame) return;
    const uint8_t* img = (const uint8_t*)gbuf(lo);
    size_t size = hi - lo;
    for (size_t i = 0; i + sizeof kGame <= size; i += 2)
        if (!memcmp(img + i, kGame, sizeof kGame))
        {
            memcpy(gbuf(lo + (uint32_t)i), kNew, sizeof kNew);
            char m[96];
            snprintf(m, sizeof m, "[input] pad default layout at %08x: ZR gas, ZL brake, Y handbrake, X camera\n", lo + (uint32_t)i);
            mwr_host_log(m);
            return;
        }
    mwr_host_log("[input] pad default layout not found (other exe version): the game's own (A gas, B brake)\n");
}

void p_DirectInput8Create(MwrCpu& s)
{
    patch_pad_defaults();
    static ComClass* cls = com_class("IDirectInput8A", {
        {"CreateDevice", i_CreateDevice}, {"EnumDevices", i_EnumDevices}, {"GetDeviceStatus", i_GetDeviceStatus}});
    M32(A(3)) = com_new(cls, nullptr);
    RET(0, 5);
}

const PalEntry kInput[] = {{"DirectInput8Create", p_DirectInput8Create}, {nullptr, nullptr}};
} // namespace

const PalEntry* pal_input_entries() { return kInput; }

// MWR_INPUT_SCRIPT="ms:dik,ms:dik,..." (hex scan codes, delays from the previous step, the first from start-up): key
// taps for unattended runs
void pal_input_script(const char* script)
{
    std::string sc(script);
    std::thread([sc]() {
        size_t i = 0;
        while (i < sc.size())
        {
            size_t comma = sc.find(',', i);
            std::string step = sc.substr(i, comma == std::string::npos ? std::string::npos : comma - i);
            i = comma == std::string::npos ? sc.size() : comma + 1;
            size_t colon = step.find(':');
            if (colon == std::string::npos) continue;
            {
                char* unit = nullptr;
                long n = strtol(step.c_str(), &unit, 10);
                if (unit && *unit == 'f')               // "<n>f:...": wait n presented frames (independent of the host's speed)
                {
                    uint32_t until = pal_d3d_frames() + (uint32_t)n;
                    while ((int32_t)(pal_d3d_frames() - until) < 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                else std::this_thread::sleep_for(std::chrono::milliseconds(n));
            }
            if (step[colon + 1] == 'p' || step[colon + 1] == 'q')   // "p<hex>": XInput buttons (0x1000 A, 0x0002 down, ...)
            {                                                       // "q<hex>": the same on pad 2
                int pad = step[colon + 1] == 'q';
                mwr_gamepad_n(pad, 1, (uint32_t)strtoul(step.c_str() + colon + 2, nullptr, 16), 0, 0);
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
                mwr_gamepad_n(pad, 1, 0, 0, 0);
                continue;
            }
            if (step[colon + 1] == 'W')                 // "W<hex pad 1>/<hex pad 2>/<ms>[/<stick 1>/<stick 2>]": both pads held
            {
                char* e = nullptr;
                uint32_t b1 = (uint32_t)strtoul(step.c_str() + colon + 2, &e, 16), b2 = 0, l1 = 0, l2 = 0;
                int ms = 1000;
                if (e && *e == '/') b2 = (uint32_t)strtoul(e + 1, &e, 16);
                if (e && *e == '/') ms = (int)strtol(e + 1, &e, 10);
                if (e && *e == '/') l1 = (uint32_t)strtoul(e + 1, &e, 16);
                if (e && *e == '/') l2 = (uint32_t)strtoul(e + 1, &e, 16);
                mwr_gamepad_n(0, 1, b1, l1, 0);
                mwr_gamepad_n(1, 1, b2, l2, 0);
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                mwr_gamepad_n(0, 1, 0, 0, 0);
                mwr_gamepad_n(1, 1, 0, 0, 0);
                continue;
            }
            if (step[colon + 1] == 'n')                 // "n": connect pad 2 (idle)
            {
                mwr_gamepad_n(1, 1, 0, 0, 0);
                continue;
            }
            if (step[colon + 1] == 'P' || step[colon + 1] == 'Q')   // "P<hex>/<ms>": hold XInput buttons (triggers: 0xff<<16 LT, 0xff<<24 RT)
            {                                                       // "Q...": the same on pad 2
                int pad = step[colon + 1] == 'Q';
                // "P<hex>/<ms>/<left stick hex>": with the left stick held too (x | y << 16, int16, y up)
                char* e = nullptr;
                uint32_t b = (uint32_t)strtoul(step.c_str() + colon + 2, &e, 16);
                int ms = e && *e == '/' ? atoi(e + 1) : 1000;
                uint32_t left = 0;
                if (e && *e == '/') { const char* e2 = strchr(e + 1, '/'); if (e2) left = (uint32_t)strtoul(e2 + 1, nullptr, 16); }
                mwr_gamepad_n(pad, 1, b, left, 0);
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                mwr_gamepad_n(pad, 1, 0, 0, 0);
                continue;
            }
            if (step[colon + 1] == 'T')                 // "T<text>": as the Switch keyboard types it
            {
                pal_input_type_text(step.c_str() + colon + 2);
                continue;
            }
            if (step[colon + 1] == 'C')                 // "C<hex>": a WM_CHAR only (text entry without key presses)
            {
                pal_user_post(0x102u, (uint32_t)strtoul(step.c_str() + colon + 2, nullptr, 16), 1u);
                continue;
            }
            if (step[colon + 1] == 'D')                 // "D<dik>": a DirectInput key tap only (no window messages)
            {
                int dik = (int)strtol(step.c_str() + colon + 2, nullptr, 16) & 255;
                { std::lock_guard<std::mutex> lk(g_mx); g_keys[dik] = 0x80; g_keyboard.events.push_back({(uint32_t)dik, 0x80u}); }
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
                { std::lock_guard<std::mutex> lk(g_mx); g_keys[dik] = 0; g_keyboard.events.push_back({(uint32_t)dik, 0u}); }
                continue;
            }
            if (step[colon + 1] == 'M')                 // "M<dik>": WM_KEYDOWN/UP only (no DirectInput, no WM_CHAR)
            {
                int dik = (int)strtol(step.c_str() + colon + 2, nullptr, 16) & 255;
                uint32_t vk = dik_to_vk(dik), lp = 1u | ((uint32_t)(dik & 0x7f) << 16);
                pal_user_post(0x100u, vk, lp);
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
                pal_user_post(0x101u, vk, lp | 0xC0000000u);
                continue;
            }
            if (step[colon + 1] == 'K')                 // "K<dik>/<ms>": hold a key
            {
                char* e = nullptr;
                int dik = (int)strtol(step.c_str() + colon + 2, &e, 16);
                int ms = e && *e == '/' ? atoi(e + 1) : 1000;
                pal_input_key(dik, true);
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                pal_input_key(dik, false);
                continue;
            }
            int dik = (int)strtol(step.c_str() + colon + 1, nullptr, 16);
            pal_input_key(dik, true);
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            pal_input_key(dik, false);
        }
    }).detach();
}

// host input: DirectInput scan code (DIK_*) down/up, mouse movement and buttons
// DIK scan code -> Windows virtual key (the keys the menus and the host mapping use)
uint32_t dik_to_vk(int dik)
{
    switch (dik)
    {
    case 0x01: return 0x1B; case 0x1C: return 0x0D; case 0x0E: return 0x08; case 0x0F: return 0x09; case 0x39: return 0x20;
    case 0xC8: return 0x26; case 0xD0: return 0x28; case 0xCB: return 0x25; case 0xCD: return 0x27;
    case 0xC9: return 0x21; case 0xD1: return 0x22; case 0xC7: return 0x24; case 0xCF: return 0x23;
    case 0xD2: return 0x2D; case 0xD3: return 0x2E; case 0x1D: return 0x11; case 0x2A: return 0x10; case 0x36: return 0x10;
    case 0x38: return 0x12; case 0x9C: return 0x0D;
    default: break;
    }
    if (dik >= 0x3B && dik <= 0x44) return 0x70 + (dik - 0x3B);            // F1..F10
    static const char kRow1[] = "1234567890", kQ[] = "QWERTYUIOP", kA[] = "ASDFGHJKL", kZ[] = "ZXCVBNM";
    if (dik >= 0x02 && dik <= 0x0B) return (uint32_t)kRow1[dik - 0x02];
    if (dik >= 0x10 && dik <= 0x19) return (uint32_t)kQ[dik - 0x10];
    if (dik >= 0x1E && dik <= 0x26) return (uint32_t)kA[dik - 0x1E];
    if (dik >= 0x2C && dik <= 0x32) return (uint32_t)kZ[dik - 0x2C];
    return 0;
}
void pal_input_key(int dik, bool down)
{
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_keys[dik & 255] = down ? 0x80 : 0;
        g_keyboard.events.push_back({(uint32_t)(dik & 255), down ? 0x80u : 0u});
    }
    // and as window messages (World Racing's menus read WM_KEYDOWN / WM_CHAR)
    if (uint32_t vk = dik_to_vk(dik))
    {
        uint32_t lp = 1u | ((uint32_t)(dik & 0x7f) << 16) | (dik & 0x80 ? 1u << 24 : 0) | (down ? 0 : 0xC0000000u);
        pal_user_post(down ? 0x100u : 0x101u, vk, lp);
        bool shift;
        {
            std::lock_guard<std::mutex> lk(g_mx);
            shift = (g_keys[0x2a] | g_keys[0x36]) != 0;
        }
        if (down && (vk == 0x0D || vk == 0x1B || vk == 0x08 || vk == 0x20 || (vk >= '0' && vk <= 'Z')))
            pal_user_post(0x102u, vk >= 'A' && vk <= 'Z' && !shift ? vk + 32 : vk, lp);   // WM_CHAR (capital with Shift)
    }
}
// typed text (Switch keyboard): into the text field the player opened (A on "Name"): Backspace x24 clears the old text
// (inside a field it deletes; outside one it is the menus' "Back"), then the characters (Shift held for capitals),
// then Return. Blocks (~0.12 s per key): run it on its own thread.
static int dik_of(char c)
{
    static const char* rows[] = {"1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"};
    static const int base[] = {0x02, 0x10, 0x1e, 0x2c};
    c = (char)tolower((unsigned char)c);
    for (int r = 0; r < 4; ++r)
        if (const char* at = strchr(rows[r], c)) return base[r] + (int)(at - rows[r]);
    if (c == ' ') return 0x39;
    if (c == '-') return 0x0c;
    if (c == '.') return 0x34;
    return 0;
}
void pal_input_type_text(const char* text)
{
    auto press = [](int dik, bool shift) {
        if (shift) pal_input_key(0x2a, true);
        pal_input_key(dik, true);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));    // a few game frames see the key down
        pal_input_key(dik, false);
        if (shift) pal_input_key(0x2a, false);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
    };
    for (int i = 0; i < 24; ++i) press(0x0e, false);
    for (const char* c = text; *c; ++c)
        if (int d = dik_of(*c)) press(d, isupper((unsigned char)*c) != 0);
    press(0x1c, false);
}
void pal_input_mouse(int dx, int dy, int dz, int button, bool down)
{
    std::lock_guard<std::mutex> lk(g_mx);
    g_dx += dx; g_dy += dy; g_dz += dz;
    if (dx) g_mouse.events.push_back({0, (uint32_t)dx});
    if (dy) g_mouse.events.push_back({4, (uint32_t)dy});
    if (dz) g_mouse.events.push_back({8, (uint32_t)dz});
    if (button >= 0 && button < 8)
    {
        g_buttons[button] = down ? 0x80 : 0;
        g_mouse.events.push_back({12u + (uint32_t)button, down ? 0x80u : 0u});
    }
}
