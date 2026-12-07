#pragma once
// The per-thread guest context (DESIGN.txt section 2): everything guest code can observe about one EE
// thread. Generated functions promote the registers they use to locals, load them from the context on
// entry and store them back around calls, stops and returns, so the context is the only place registers
// live between functions.
//
// The layout is fixed: generated code and runtime hooks index it by offset.

#include <cstddef>
#include <type_traits>

#include "common/bytes.h"

namespace p3fes::cpu {

// One 128-bit value as Clang vector extension code sees it (MMI instructions, LQ and SQ).
using V128 = u64 __attribute__((vector_size(16)));

// A 128-bit general-purpose register. Non-MMI instructions read and write only `lo` and leave `hi`
// unchanged.
struct alignas(16) Gpr {
    u64 lo;
    u64 hi;
};

// COP0 register numbers (ps2tek, EE COP0 registers).
namespace cop0reg {
inline constexpr unsigned Index = 0, Random = 1, EntryLo0 = 2, EntryLo1 = 3, Context = 4, PageMask = 5, Wired = 6,
                          BadVAddr = 8, Count = 9, EntryHi = 10, Compare = 11, Status = 12, Cause = 13, EPC = 14,
                          PRId = 15, Config = 16, BadPAddr = 23, Debug = 24, Perf = 25, TagLo = 28, TagHi = 29,
                          ErrorEPC = 30;
}  // namespace cop0reg

// COP0 Status bits (ps2tek, $12 COP0.Status): interrupts are delivered only when IE and EIE are set and
// neither EXL nor ERL is.
namespace status_bit {
inline constexpr u32 IE = 1u << 0, EXL = 1u << 1, ERL = 1u << 2, KSU = 3u << 3, EIE = 1u << 16, EDI = 1u << 17;
}  // namespace status_bit

struct alignas(16) Context {
    Gpr gpr[32];  // $zero is never written; HI/LO live below
    Gpr hi;       // .lo is HI, .hi is HI1
    Gpr lo;       // .lo is LO, .hi is LO1
    u32 sa;       // the QFSRV shift amount, in bytes (MTSAB and MTSAH set it)
    u32 fcr31;    // COP1 control/status; only the bits ps2float.h's fcr31 namespace lists are kept
    u32 fpu_acc;  // COP1 accumulator, raw float bits
    u32 pc;       // the guest address the running code last reported, for stop reports

    u32 fpr[32];  // COP1 registers, raw float bits

    // VU0 in macro mode (COP2). vf[0] always reads (0, 0, 0, 1.0f) and vi[0] always reads 0: generated code
    // never writes them. Float registers hold raw bits, x in element 0 and w in element 3.
    alignas(16) u32 vf[32][4];
    alignas(16) u32 vu_acc[4];
    u32 vu_q, vu_p, vu_i, vu_r;
    u32 vu_mac;     // 16 bits: Z (3:0), S (7:4), U (11:8), O (15:12), x in the high bit of each nibble
    u32 vu_status;  // 12 bits: Z S U O I D (5:0), their sticky copies (11:6)
    u32 vu_clip;    // 24 bits: the last four CLIP results, six bits each, newest in the low bits
    u32 vu_cmsar0;
    u16 vi[16];

    u32 cop0[32];  // the COP0 registers the game can read; Status holds the interrupt-enable state

    u8 fpu_acc_overflow;  // overflow of the operation that last wrote the FPU accumulator
    u8 vu_acc_overflow;   // one latched overflow bit per ACC lane, x in bit 3
    // Loop back-edges count down this budget; at zero the safe point's slow path runs and advances the virtual
    // clock by what was used (runtime.h, system/kernel.cpp). One unit stands for kCyclesPerBackEdge EE cycles.
    s32 budget;
    u32 thread_id;  // the guest thread this context belongs to (0: none), for stop reports
};

// A translated guest function: it reads its arguments from the context and leaves its results there.
using GuestFn = void (*)(Context&);

static_assert(std::is_standard_layout_v<Context>);
static_assert(sizeof(Context) % 16 == 0 && alignof(Context) == 16);
// Offsets generated code relies on.
static_assert(offsetof(Context, gpr) == 0);
static_assert(offsetof(Context, hi) == 512 && offsetof(Context, lo) == 528);
static_assert(offsetof(Context, sa) == 544 && offsetof(Context, fcr31) == 548);
static_assert(offsetof(Context, fpu_acc) == 552 && offsetof(Context, pc) == 556);
static_assert(offsetof(Context, fpr) == 560);
static_assert(offsetof(Context, vf) == 688);
static_assert(offsetof(Context, vu_acc) == 1200);
static_assert(offsetof(Context, vu_q) == 1216 && offsetof(Context, vu_p) == 1220);
static_assert(offsetof(Context, vu_i) == 1224 && offsetof(Context, vu_r) == 1228);
static_assert(offsetof(Context, vu_mac) == 1232 && offsetof(Context, vu_status) == 1236);
static_assert(offsetof(Context, vu_clip) == 1240 && offsetof(Context, vu_cmsar0) == 1244);
static_assert(offsetof(Context, vi) == 1248);
static_assert(offsetof(Context, cop0) == 1280);
static_assert(offsetof(Context, fpu_acc_overflow) == 1408);
static_assert(offsetof(Context, budget) == 1412 && offsetof(Context, thread_id) == 1416);

// A budget no run uses up: contexts that no kernel drives (the CPU checks) never reach the slow path.
inline constexpr s32 kUnlimitedBudget = 0x4000'0000;

// All registers zero, VF0 = (0, 0, 0, 1.0f), the kernel's interrupt state (IE and EIE set, kernel mode).
inline void context_reset(Context& c) {
    c = Context{};
    c.vf[0][3] = 0x3F80'0000;
    c.cop0[cop0reg::Status] = status_bit::IE | status_bit::EIE;
    c.budget = kUnlimitedBudget;
}

// EI and DI change EIE only where the manual allows: in kernel mode, in exception or error level, or when
// EDI is set (ps2tek, $12 COP0.Status bit 17).
inline bool can_change_eie(const Context& c) {
    const u32 status = c.cop0[cop0reg::Status];
    return (status & (status_bit::EXL | status_bit::ERL | status_bit::EDI)) != 0 || (status & status_bit::KSU) == 0;
}
inline void ei(Context& c) {
    if (can_change_eie(c)) c.cop0[cop0reg::Status] |= status_bit::EIE;
}
inline void di(Context& c) {
    if (can_change_eie(c)) c.cop0[cop0reg::Status] &= ~status_bit::EIE;
}
inline bool interrupts_enabled(const Context& c) {
    const u32 status = c.cop0[cop0reg::Status];
    return (status & (status_bit::IE | status_bit::EIE | status_bit::EXL | status_bit::ERL)) ==
           (status_bit::IE | status_bit::EIE);
}

}  // namespace p3fes::cpu
