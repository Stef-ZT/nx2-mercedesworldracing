// Machine state and calling convention for the whole-game recompiler (tools/recomp.py).
// Every original function 0xXXXXXXXX becomes `void f_XXXXXXXX(MwrCpu& s)`. Guest memory is host memory at the
// original addresses (one guest memory block), guest stacks included, so a
// guest pointer is used directly. The same generated code builds for the Linux test host and the Switch.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

struct MwrCpu
{
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
    int zf, sf, cf, of, pf, df;
    int c0, c2, c3;                  // x87 condition codes from the last compare
    double st[8];
    int depth;                       // x87 stack depth (st[depth-1] is ST(0))
    int x87rc;                       // x87 rounding control (control word bits 10-11): 0 nearest, 1 down, 2 up, 3 chop
    alignas(16) uint8_t xmm[8][16];
    uint8_t mm[8][8];
    uint32_t fs_base;                // guest address of this thread's TEB block (fs:[0] = SEH chain head)
    void* host;                     // the host's per-thread data (mwr_recomp_rt.cpp)
};

typedef void (*MwrFn)(MwrCpu&);

extern "C" {
void mwr_dispatch(MwrCpu& s, uint32_t addr);                  // indirect call/jump to a guest address
// inline cache: every indirect call site keeps its last target and that target's
// slot in the function table in one word, so a repeat call skips the table's hash and probe
void mwr_dispatch_ic(MwrCpu& s, uint32_t addr, uint64_t* ic);
extern MwrFn* mwr_fn_slots;                                    // the table's functions (fixed once the shards registered)
void mwr_rtrap(MwrCpu& s, uint32_t addr, const char* what);   // unrecoverable: report and stop the guest
void mwr_rtrap_soft(uint32_t addr, const char* what);         // report once, continue
void mwr_register_functions(const uint32_t* addrs, const MwrFn* fns, uint32_t n);   // one table per shard
}

// Call trace (compile with -DMWR_CALL_TRACE): every recompiled function records its address on entry, so two builds
// (two builds) can be compared until they diverge (mwr_recomp_rt.cpp writes the main thread's sequence).
#ifdef MWR_CALL_TRACE
extern "C" void mwr_trace_enter(uint32_t addr);
#define MWR_ENTER(a) mwr_trace_enter(a)
#else
#define MWR_ENTER(a) ((void)0)
#endif

// Guest memory. MWR_GUEST_BASE_RUNTIME (64-bit hosts: the Switch 2 and the Linux test host): guest address a lives
// at mwr_guest_base + a, inside one plain memory block the host allocates (no fixed or second mappings). Without it,
// guest addresses are host addresses (32-bit x86). MWR_G(a) is the host address as an integer.
#ifdef MWR_GUEST_BASE_RUNTIME
extern "C" uint8_t* mwr_guest_base;
#define MWR_G(a) ((uintptr_t)mwr_guest_base + (uintptr_t)(uint32_t)(a))
#else
#define MWR_G(a) ((uintptr_t)(uint32_t)(a))
#endif
#define M8(a) (*(uint8_t*)MWR_G(a))
#define M16(a) (*(uint16_t*)MWR_G(a))
#define M32(a) (*(uint32_t*)MWR_G(a))
#define M64(a) (*(uint64_t*)MWR_G(a))
#define MF(a) (*(float*)MWR_G(a))
#define MD(a) (*(double*)MWR_G(a))
#define X(i) (s.xmm[i])
#define MMX(i) (s.mm[i])
// Lock release on weakly ordered CPUs (ARM: Apple Silicon, phones). The game releases its spinlocks with a plain
// store of 0 (`owner = 0`, inlined in dozens of functions), which on x86 orders every earlier store and load before it.
// A plain store on ARM64 (`str`) is unordered, so another core could take the lock and still see the critical section's
// writes half done (heap pool lists, scene lists: a wild `free` in report 20261117-M5S4QA). tools/recomp.py lowers
// every 32-bit store of zero to non-stack memory as MREL: with mwr_weak_memory set (MWR_MEMORY_ORDER=weak
// unless the CPU is x86) a zero becomes a release store (`stlr`), elsewhere it stays a plain store.
extern "C" int mwr_weak_memory;
inline void mwr_store_release0(uint32_t a)
{
    if (a & 3u) { __atomic_thread_fence(__ATOMIC_RELEASE); M32(a) = 0u; }      // atomics need natural alignment
    else __atomic_store_n((uint32_t*)MWR_G(a), 0u, __ATOMIC_RELEASE);
}
#define MREL(a, v) do { uint32_t a__ = (uint32_t)(a), v__ = (uint32_t)(v); \
    if (__builtin_expect(v__ == 0u && mwr_weak_memory, 0)) mwr_store_release0(a__); else M32(a__) = v__; } while (0)
#define PUSH(v) do { uint32_t v__ = (uint32_t)(v); s.esp -= 4; M32(s.esp) = v__; } while (0)
#define POP() (s.esp += 4, M32(s.esp - 4))
#define ST(i) (s.st[s.depth - 1 - (i)])
#define FPUSH(v) do { double v__ = (v); s.st[s.depth++] = v__; } while (0)
#define FPOP() (s.depth--)
// fist/fistp/frndint under the x87 rounding control the game set with fldcw. Games truncate with their own
// `fnstcw; or 0xc00; fldcw; fistp` sequences; rounding to nearest there would move values by one.
// Out of range or NaN gives the x86 "integer indefinite" (0x8000...).
inline double mwr_x87_round(double v, int rc)
{
    switch (rc & 3) { case 1: return floor(v); case 2: return ceil(v); case 3: return trunc(v); default: return nearbyint(v); }
}
inline uint16_t mwr_fist16(double v, int rc) { double r = mwr_x87_round(v, rc); return r >= -32768.0 && r < 32768.0 ? (uint16_t)(int16_t)r : 0x8000u; }
inline uint32_t mwr_fist32(double v, int rc) { double r = mwr_x87_round(v, rc); return r >= -2147483648.0 && r < 2147483648.0 ? (uint32_t)(int32_t)r : 0x80000000u; }
inline uint64_t mwr_fist64(double v, int rc)
{
    double r = mwr_x87_round(v, rc);
    return r >= -9223372036854775808.0 && r < 9223372036854775808.0 ? (uint64_t)(int64_t)r : 0x8000000000000000ull;
}

#include "../runtime/mwr_lift_ops.h"

// x86 intrinsics the lifted code uses (rdtsc, cpuid, MXCSR), as mwr_* functions: native on 32-bit x86, emulated on
// every other host (64-bit hosts too: the game must see the CPU mwr_host_cpuid describes, SSE2 and nothing newer)
#if defined(__i386__) || defined(_M_IX86)
#include <intrin.h>
#include <xmmintrin.h>
inline uint64_t mwr_rdtsc() { return __rdtsc(); }
inline void mwr_cpuidex(int out[4], int leaf, int sub) { __cpuidex(out, leaf, sub); }
inline uint32_t mwr_getcsr() { return _mm_getcsr(); }
inline void mwr_setcsr(uint32_t v) { _mm_setcsr(v); }
#else
uint64_t mwr_host_rdtsc(void);                          // host clock in "cycles" (Switch: the system tick, never cntvct_el0)
void mwr_host_cpuid(int out[4], int leaf, int sub);     // the CPU the game should see (SSE2, no newer)
inline uint64_t mwr_rdtsc() { return mwr_host_rdtsc(); }
inline void mwr_cpuidex(int out[4], int leaf, int sub) { mwr_host_cpuid(out, leaf, sub); }
inline uint32_t& mwr_mxcsr() { static thread_local uint32_t v = 0x1f80u; return v; }
inline uint32_t mwr_getcsr() { return mwr_mxcsr(); }
inline void mwr_setcsr(uint32_t v) { mwr_mxcsr() = v; }
#endif

// Registers in locals. A recompiled function body names its machine state `s`, which is an MwrLocal over the
// thread's MwrCpu (`s_`): the integer registers and the flags the body uses are plain locals, so the compiler keeps
// them in registers. Through the MwrCpu they would be reloaded after every guest store, since guest memory may alias
// anything (the build has no strict aliasing). The locals go back to the MwrCpu before anything else can see it (a
// call, a return, a tail jump, a trap) and are reloaded after a call returns. M (tools/recomp.py) says which fields
// the body uses: bit 0-7 eax..edi, bit 8 zf/sf/cf/of/pf, bit 9 df. A field outside M is never touched, so the
// MwrCpu's value passes through unchanged. x87, SSE, MMX and fs_base stay in the MwrCpu (references).
template <unsigned M>
struct MwrLocal
{
    MwrCpu& c;
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
    int zf, sf, cf, of, pf, df;
    int &c0, &c2, &c3;
    double (&st)[8];
    int& depth;
    int& x87rc;
    uint8_t (&xmm)[8][16];
    uint8_t (&mm)[8][8];
    uint32_t& fs_base;
    explicit MwrLocal(MwrCpu& c_)
        : c(c_), c0(c_.c0), c2(c_.c2), c3(c_.c3), st(c_.st), depth(c_.depth), x87rc(c_.x87rc), xmm(c_.xmm), mm(c_.mm), fs_base(c_.fs_base)
    {
        in();
    }
    inline __attribute__((always_inline)) void in()
    {
        if (M & 1) eax = c.eax;
        if (M & 2) ecx = c.ecx;
        if (M & 4) edx = c.edx;
        if (M & 8) ebx = c.ebx;
        if (M & 16) esp = c.esp;
        if (M & 32) ebp = c.ebp;
        if (M & 64) esi = c.esi;
        if (M & 128) edi = c.edi;
        if (M & 256) { zf = c.zf; sf = c.sf; cf = c.cf; of = c.of; pf = c.pf; }
        if (M & 512) df = c.df;
    }
    // after a call to a function that keeps the registers in NR (tools/callee_saved.py): those stay as they are
    inline __attribute__((always_inline)) void in_keep(unsigned nr)
    {
        if ((M & 1) && !(nr & 1)) eax = c.eax;
        if ((M & 2) && !(nr & 2)) ecx = c.ecx;
        if ((M & 4) && !(nr & 4)) edx = c.edx;
        if ((M & 8) && !(nr & 8)) ebx = c.ebx;
        if ((M & 16) && !(nr & 16)) esp = c.esp;
        if ((M & 32) && !(nr & 32)) ebp = c.ebp;
        if ((M & 64) && !(nr & 64)) esi = c.esi;
        if ((M & 128) && !(nr & 128)) edi = c.edi;
        if (M & 256) { zf = c.zf; sf = c.sf; cf = c.cf; of = c.of; pf = c.pf; }
        if (M & 512) df = c.df;
    }
    inline __attribute__((always_inline)) void out()
    {
        if (M & 1) c.eax = eax;
        if (M & 2) c.ecx = ecx;
        if (M & 4) c.edx = edx;
        if (M & 8) c.ebx = ebx;
        if (M & 16) c.esp = esp;
        if (M & 32) c.ebp = ebp;
        if (M & 64) c.esi = esi;
        if (M & 128) c.edi = edi;
        if (M & 256) { c.zf = zf; c.sf = sf; c.cf = cf; c.of = of; c.pf = pf; }
        if (M & 512) c.df = df;
    }
};
inline MwrCpu& mwr_c(MwrCpu& s) { return s; }
inline void mwr_out(MwrCpu&) {}
inline void mwr_in(MwrCpu&) {}
template <unsigned M> inline MwrCpu& mwr_c(MwrLocal<M>& s) { return s.c; }
template <unsigned M> inline __attribute__((always_inline)) void mwr_out(MwrLocal<M>& s) { s.out(); }
template <unsigned M> inline __attribute__((always_inline)) void mwr_in(MwrLocal<M>& s) { s.in(); }
inline void mwr_in_keep(MwrCpu&, unsigned) {}
template <unsigned M> inline __attribute__((always_inline)) void mwr_in_keep(MwrLocal<M>& s, unsigned nr) { s.in_keep(nr); }

// call: the original return address goes on the guest stack, then the callee's host function runs; its `ret N`
// pops that address and N argument bytes. Direct calls name the function; indirect ones dispatch on the address.
#define RCALL(fn, ret) do { PUSH(ret); mwr_out(s); fn(mwr_c(s)); mwr_in(s); } while (0)
#define MWR_IDISPATCH(c, t) do { static uint64_t ic__; const uint64_t v__ = __atomic_load_n(&ic__, __ATOMIC_RELAXED); \
    if (__builtin_expect((uint32_t)(v__ >> 32) == (t) && v__ != 0, 1)) mwr_fn_slots[(uint32_t)v__](c); \
    else mwr_dispatch_ic((c), (t), &ic__); } while (0)
#define RCALLI(target, ret) do { uint32_t t__ = (uint32_t)(target); PUSH(ret); mwr_out(s); MWR_IDISPATCH(mwr_c(s), t__); mwr_in(s); } while (0)
// tail jump: the target's ret returns for both
// calls whose callee keeps the registers in NR (bits: 8 ebx, 32 ebp, 64 esi, 128 edi): not reloaded afterwards.
// NS (registers not stored before the call) is always 0 from tools/recomp.py.
#define RCALLK(fn, ret, ns, nr) do { PUSH(ret); mwr_out(s); fn(mwr_c(s)); mwr_in_keep(s, (nr)); } while (0)
#define RCALLIK(target, ret, ns, nr) do { uint32_t t__ = (uint32_t)(target); PUSH(ret); mwr_out(s); \
    MWR_IDISPATCH(mwr_c(s), t__); mwr_in_keep(s, (nr)); } while (0)
#define RJMP(fn) do { mwr_out(s); fn(mwr_c(s)); return; } while (0)
#define TAILCALL(target) do { uint32_t t__ = (uint32_t)(uintptr_t)(target); mwr_out(s); MWR_IDISPATCH(mwr_c(s), t__); return; } while (0)
#define RETURN(nbytes) do { s.esp += 4u + (uint32_t)(nbytes); mwr_out(s); return; } while (0)

// traps emitted by the lifter code paths the recompiler reuses
#define mwr_trap(a, w) (mwr_out(s), mwr_rtrap(mwr_c(s), (a), (w)))
#define mwr_trap_soft(a, w) mwr_rtrap_soft((a), (w))

// ---- additions for the newer tools/recomp.py passes ----

// tools/x87_static.py: x87 values in locals x87_N above the entry depth x87_base. FSW_AT(r): the status word with
// TOP for the real depth (x87_base + r). X87_CHECK(n, ret): after a call, the callee must have left n values.
#define FSW_AT(r) ((uint32_t)((s.c0 << 8) | (s.c2 << 10) | (((8 - (s.depth + (r))) & 7) << 11) | (s.c3 << 14)))
#define X87_CHECK(n, ret) do { if (__builtin_expect(s.depth != x87_base + (n), 0)) \
    mwr_trap((ret), "x87 stack depth after this call differs from the static analysis"); } while (0)

// tools/stack_slots.py: [ebp +/- N] frame slots as C++ locals (sl_pNN arguments, sl_mNN locals). MWR_SLA/MWR_SLL
// load a slot from the guest frame once it is set up; MWR_SL/MWR_SLF/MWR_SLD name it as an integer/float/double.
#define MWR_SL(name, addr, fn, off) (name)
#define MWR_SLF(name, addr, fn, off) (*(float*)&(name))
#define MWR_SF(name) (*(float*)&(name))
#define MWR_SLD(name, addr, fn, off) (*(double*)&(name))
#define MWR_SLA(name, addr) memcpy(&(name), (const void*)MWR_G(addr), sizeof(name))
#define MWR_SLL(name, addr) memcpy(&(name), (const void*)MWR_G(addr), sizeof(name))

// tools/recomp.py INLINE_IMPORTS and instruction helpers
uint32_t mwr_tls_get(MwrCpu& c, uint32_t index);          // TlsGetValue (pal_kernel.cpp)
