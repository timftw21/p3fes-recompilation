#pragma once
// The header every generated translation unit includes: inline helpers for the R5900's memory accesses,
// integer arithmetic and 128-bit multimedia (MMI) instructions (DESIGN.txt section 2). Keep it lean; it is
// parsed into every shard. Float and VU0 arithmetic lives in ps2float.h and vu0.h (declared here) because it
// is exact integer code that does not belong in each shard.
//
// Generated code builds with -fwrapv and -fno-strict-aliasing, but nothing here relies on either: signed
// arithmetic goes through unsigned types or the overflow builtins.
//
// Conventions: a GPR's low half is a u64 (a 32-bit result is sign-extended into it), a whole GPR or a
// multimedia operand is a V128, and `pc` is the guest address of the instruction, a constant at every call
// site, that a stop reports. Scalar writes preserve the upper 64 bits. LQ and QMFC2 transfer a full
// quadword, as do full-width multimedia operations (knowledge/fp_semantics.md F-INT-UPPER).

#include "cpu/context.h"
#include "cpu/layout.h"
#include "cpu/fpfast.h"
#include "cpu/ps2float.h"
#include "cpu/runtime.h"
#include "cpu/stop.h"
#include "cpu/vu0.h"
#include "cpu/vu0_fast.h"

namespace p3fes::cpu {

#define P3FES_INLINE inline __attribute__((always_inline))

// Every `JR $ra` compares ra with the value it had when the function was entered and stops with
// ReturnMismatch when they differ, because a return to any other address cannot be a native return. This is
// the one switch for that check: build the guest library with -DP3FES_CHECK_RETURNS=0 to remove it.
#ifndef P3FES_CHECK_RETURNS
#define P3FES_CHECK_RETURNS 1
#endif
#if P3FES_CHECK_RETURNS
#define P3FES_RA0(c) const u32 ra0 = static_cast<u32>((c).gpr[31].lo)
#define P3FES_CHECK_RETURN(pc, target) \
    if (__builtin_expect(static_cast<u32>(target) != ra0, 0)) stop_return_mismatch(pc, static_cast<u32>(ra0), static_cast<u32>(target))
#else
#define P3FES_RA0(c)
#define P3FES_CHECK_RETURN(pc, target)
#endif

using S8x16 = s8 __attribute__((vector_size(16)));
using U8x16 = u8 __attribute__((vector_size(16)));
using S16x8 = s16 __attribute__((vector_size(16)));
using U16x8 = u16 __attribute__((vector_size(16)));
using S32x4 = s32 __attribute__((vector_size(16)));
using U32x4 = u32 __attribute__((vector_size(16)));
using U64x2 = u64 __attribute__((vector_size(16)));

template <class To, class From>
P3FES_INLINE To as(From v) {
    return __builtin_bit_cast(To, v);
}

// ---------------------------------------------------------------------------------------------------------
// Memory: the guest address is the low 32 bits of the effective address, added to the window base.
// ---------------------------------------------------------------------------------------------------------

P3FES_INLINE u8* host(u32 a) { return layout::host_address(a); }

template <class T>
P3FES_INLINE T peek(u32 a) {
    // Even a discarded or overwritten load can fault. All instruction helpers supply a naturally
    // aligned address. The alias attribute allows different guest widths to access the same bytes.
    using Alias [[gnu::may_alias, gnu::aligned(1)]] = T;
    return *reinterpret_cast<const volatile Alias*>(host(a));
}
template <class T>
P3FES_INLINE void poke(u32 a, T v, u32 pc = 0) {
    using Alias [[gnu::may_alias, gnu::aligned(1)]] = T;
    // Aligned EE stores touch one block. Most writes to a matrix, vertex or
    // stack frame follow a write that already saved that block.
    if (__builtin_expect(g_store_hook != nullptr, 0) &&
        !(g_saved_blocks && a < layout::kRamSize && g_saved_blocks[a / kJournalBlock])) {
        if constexpr (sizeof(T) <= 4) g_store_hook(a, sizeof(T), pc, static_cast<u32>(v));
        else g_store_hook(a, sizeof(T), pc, 0);
    }
    *reinterpret_cast<volatile Alias*>(host(a)) = v;
}

P3FES_INLINE u32 frame_step(u32 increment) {
    if (g_frame_fraction == 0) return increment;
    u8 flags = 0;
    return fastf::mul(increment, as<u32>(g_frame_fraction), flags);
}

// These visual clocks have already advanced by one increment before the game evaluates their curve.
// The cyclic form is for a clock the game wraps to zero and feeds to a periodic curve: at zero it has just advanced
// too, and the elapsed part of that step lies before zero. The plain form leaves zero alone (a clock not started yet).
P3FES_INLINE u32 frame_phase_cyclic(u32 phase, u32 increment = 0x3f800000u) {
    if (g_frame_fraction == 0) return phase;
    u8 flags = 0;
    const u32 remaining = fastf::mul(increment, as<u32>(1.0f - g_frame_fraction), flags);
    return fastf::sub(phase, remaining, flags);
}
P3FES_INLINE u32 frame_phase(u32 phase, u32 increment = 0x3f800000u) {
    return phase ? frame_phase_cyclic(phase, increment) : phase;
}

P3FES_INLINE u32 pulse_alpha(u32 tick, u32 peak) {
    if (tick == 0 || tick > 2 * peak) return 0;
    const float t = static_cast<float>(tick - 1) + g_frame_fraction;
    const float height = tick <= peak ? t : static_cast<float>(2 * peak) - t;
    return static_cast<u32>(height * 255.0f / static_cast<float>(peak));
}

P3FES_INLINE u64 sx32(u32 v) { return static_cast<u64>(static_cast<s64>(static_cast<s32>(v))); }

// A misaligned halfword, word or doubleword access is an address error (MIPS III: the exception the R5900
// raises); the run stops instead of delivering it.
P3FES_INLINE void require_aligned(u32 a, u32 size, u32 pc, bool store) {
    if (__builtin_expect((a & (size - 1)) != 0, 0)) stop_address_error(pc, a, size, store);
}

P3FES_INLINE u64 lb(u32 a) { return static_cast<u64>(static_cast<s64>(peek<s8>(a))); }
P3FES_INLINE u64 lbu(u32 a) { return peek<u8>(a); }
P3FES_INLINE u64 lh(u32 a, u32 pc) {
    require_aligned(a, 2, pc, false);
    return static_cast<u64>(static_cast<s64>(peek<s16>(a)));
}
P3FES_INLINE u64 lhu(u32 a, u32 pc) {
    require_aligned(a, 2, pc, false);
    return peek<u16>(a);
}
P3FES_INLINE u64 lw(u32 a, u32 pc) {
    require_aligned(a, 4, pc, false);
    return sx32(peek<u32>(a));
}
P3FES_INLINE u64 lwu(u32 a, u32 pc) {
    require_aligned(a, 4, pc, false);
    return peek<u32>(a);
}
P3FES_INLINE u64 ld(u32 a, u32 pc) {
    require_aligned(a, 8, pc, false);
    return peek<u64>(a);
}
// Integer LQ and SQ silently align. COP2 transfers signal an address error (VU manual).
P3FES_INLINE V128 lq(u32 a) { return peek<V128>(a & ~15u); }
P3FES_INLINE V128 lqc2(u32 a, u32 pc) {
    require_aligned(a, 16, pc, false);
    return peek<V128>(a);
}
P3FES_INLINE u32 lwc1(u32 a, u32 pc) {
    require_aligned(a, 4, pc, false);
    return peek<u32>(a);
}

P3FES_INLINE void sb(u32 a, u64 v, u32 pc = 0) { poke<u8>(a, static_cast<u8>(v), pc); }
P3FES_INLINE void sh(u32 a, u64 v, u32 pc) {
    require_aligned(a, 2, pc, true);
    poke<u16>(a, static_cast<u16>(v), pc);
}
P3FES_INLINE void sw(u32 a, u64 v, u32 pc) {
    require_aligned(a, 4, pc, true);
    poke<u32>(a, static_cast<u32>(v), pc);
}
P3FES_INLINE void sd(u32 a, u64 v, u32 pc) {
    require_aligned(a, 8, pc, true);
    poke<u64>(a, v, pc);
}
P3FES_INLINE void sq(u32 a, V128 v, u32 pc = 0) { poke<V128>(a & ~15u, v, pc); }
P3FES_INLINE void sqc2(u32 a, V128 v, u32 pc) {
    require_aligned(a, 16, pc, true);
    poke<V128>(a, v, pc);
}
P3FES_INLINE void swc1(u32 a, u32 v, u32 pc) {
    require_aligned(a, 4, pc, true);
    poke<u32>(a, v, pc);
}

// The unaligned pairs, little-endian (MIPS III architecture manual, LWL, LWR, LDL, LDR, SWL, SWR, SDL, SDR).
// LWL and LDL fill the register's high bytes from the aligned word or doubleword up to the addressed byte;
// LWR and LDR fill its low bytes from the addressed byte to the end of the aligned unit. LWL sign-extends its
// 32-bit result; LWR does so only when it loads the whole word, otherwise bits 63:32 stay.
P3FES_INLINE u64 lwl(u64 rt, u32 a) {
    const u32 word = peek<u32>(a & ~3u);
    const unsigned shift = (~a & 3) * 8;
    return sx32((static_cast<u32>(rt) & ((1u << shift) - 1)) | (word << shift));
}
P3FES_INLINE u64 lwr(u64 rt, u32 a) {
    const u32 word = peek<u32>(a & ~3u);
    const unsigned shift = (a & 3) * 8;
    const u32 merged = (static_cast<u32>(rt) & ~(0xFFFF'FFFFu >> shift)) | (word >> shift);
    return shift == 0 ? sx32(merged) : (rt & 0xFFFF'FFFF'0000'0000ull) | merged;
}
P3FES_INLINE u64 ldl(u64 rt, u32 a) {
    const u64 dword = peek<u64>(a & ~7u);
    const unsigned shift = (~a & 7) * 8;
    return (rt & ((1ull << shift) - 1)) | (dword << shift);
}
P3FES_INLINE u64 ldr(u64 rt, u32 a) {
    const u64 dword = peek<u64>(a & ~7u);
    const unsigned shift = (a & 7) * 8;
    return (rt & ~(~0ull >> shift)) | (dword >> shift);
}
// The store pairs write only their selected bytes. In particular an inaccessible destination must
// fault on a write, and a write must never replace neighbouring bytes with a stale read.
// Report the whole selected range once, before the first byte changes.
P3FES_INLINE void store_partial(u32 a, u64 value, unsigned count, u32 pc) {
    if (__builtin_expect(g_store_hook != nullptr, 0)) {
        const u32 data = count <= 4 ? static_cast<u32>(value) & (UINT32_MAX >> (8 * (4 - count))) : 0;
        g_store_hook(a, count, pc, data);
    }
    volatile u8* bytes = host(a);
    for (unsigned i = 0; i < count; ++i) bytes[i] = static_cast<u8>(value >> (8 * i));
}
template <class Word>
P3FES_INLINE void store_left(u32 a, Word value, u32 pc) {
    const u32 start = a & ~static_cast<u32>(sizeof(Word) - 1);
    const unsigned count = a - start + 1;
    value >>= 8 * (sizeof(Word) - count);
    store_partial(start, value, count, pc);
}
template <class Word>
P3FES_INLINE void store_right(u32 a, Word value, u32 pc) {
    const unsigned count = sizeof(Word) - (a & (sizeof(Word) - 1));
    store_partial(a, value, count, pc);
}
P3FES_INLINE void swl(u32 a, u64 rt, u32 pc = 0) { store_left(a, static_cast<u32>(rt), pc); }
P3FES_INLINE void swr(u32 a, u64 rt, u32 pc = 0) { store_right(a, static_cast<u32>(rt), pc); }
P3FES_INLINE void sdl(u32 a, u64 rt, u32 pc = 0) { store_left(a, rt, pc); }
P3FES_INLINE void sdr(u32 a, u64 rt, u32 pc = 0) { store_right(a, rt, pc); }

// SYNC, SYNC.P and the CACHE instructions: the native bindings read guest memory coherently, so only the
// compiler needs to keep its order. Loop back-edges carry this too, so polling loops keep their loads.
P3FES_INLINE void barrier() { __atomic_signal_fence(__ATOMIC_SEQ_CST); }

// ---------------------------------------------------------------------------------------------------------
// Integer arithmetic
// ---------------------------------------------------------------------------------------------------------

// ADDU, ADDIU, SUBU: the 32-bit result sign-extended.
P3FES_INLINE u64 addu(u64 a, u64 b) { return sx32(static_cast<u32>(a) + static_cast<u32>(b)); }
P3FES_INLINE u64 subu(u64 a, u64 b) { return sx32(static_cast<u32>(a) - static_cast<u32>(b)); }

// ADD, ADDI, SUB, DADD, DADDI, DSUB: signed overflow raises an exception on the EE; here it stops the run.
P3FES_INLINE u64 add(u64 a, u64 b, u32 pc) {
    s32 r;
    if (__builtin_expect(__builtin_add_overflow(static_cast<s32>(a), static_cast<s32>(b), &r), 0))
        stop_integer_overflow(pc, a, b);
    return sx32(static_cast<u32>(r));
}
P3FES_INLINE u64 sub(u64 a, u64 b, u32 pc) {
    s32 r;
    if (__builtin_expect(__builtin_sub_overflow(static_cast<s32>(a), static_cast<s32>(b), &r), 0))
        stop_integer_overflow(pc, a, b);
    return sx32(static_cast<u32>(r));
}
P3FES_INLINE u64 dadd(u64 a, u64 b, u32 pc) {
    s64 r;
    if (__builtin_expect(__builtin_add_overflow(static_cast<s64>(a), static_cast<s64>(b), &r), 0))
        stop_integer_overflow(pc, a, b);
    return static_cast<u64>(r);
}
P3FES_INLINE u64 dsub(u64 a, u64 b, u32 pc) {
    s64 r;
    if (__builtin_expect(__builtin_sub_overflow(static_cast<s64>(a), static_cast<s64>(b), &r), 0))
        stop_integer_overflow(pc, a, b);
    return static_cast<u64>(r);
}

// Shifts take their count modulo the width: the 32-bit forms use 5 bits and sign-extend the result, the
// doubleword forms use 6 bits. DSLL32, DSRL32 and DSRA32 are the same with the count plus 32.
P3FES_INLINE u64 sll(u64 rt, u32 sa) { return sx32(static_cast<u32>(rt) << (sa & 31)); }
P3FES_INLINE u64 srl(u64 rt, u32 sa) { return sx32(static_cast<u32>(rt) >> (sa & 31)); }
P3FES_INLINE u64 sra(u64 rt, u32 sa) { return sx32(static_cast<u32>(static_cast<s32>(rt) >> (sa & 31))); }
P3FES_INLINE u64 dsll(u64 rt, u32 sa) { return rt << (sa & 63); }
P3FES_INLINE u64 dsrl(u64 rt, u32 sa) { return rt >> (sa & 63); }
P3FES_INLINE u64 dsra(u64 rt, u32 sa) { return static_cast<u64>(static_cast<s64>(rt) >> (sa & 63)); }

// Conditional traps and BREAK stop the run.
P3FES_INLINE void teq(u64 a, u64 b, u32 pc) { if (__builtin_expect(a == b, 0)) stop_trap(pc, a, b); }
P3FES_INLINE void tne(u64 a, u64 b, u32 pc) { if (__builtin_expect(a != b, 0)) stop_trap(pc, a, b); }
P3FES_INLINE void tge(u64 a, u64 b, u32 pc) {
    if (__builtin_expect(static_cast<s64>(a) >= static_cast<s64>(b), 0)) stop_trap(pc, a, b);
}
P3FES_INLINE void tgeu(u64 a, u64 b, u32 pc) { if (__builtin_expect(a >= b, 0)) stop_trap(pc, a, b); }
P3FES_INLINE void tlt(u64 a, u64 b, u32 pc) {
    if (__builtin_expect(static_cast<s64>(a) < static_cast<s64>(b), 0)) stop_trap(pc, a, b);
}
P3FES_INLINE void tltu(u64 a, u64 b, u32 pc) { if (__builtin_expect(a < b, 0)) stop_trap(pc, a, b); }
[[noreturn]] P3FES_INLINE void brk(u32 pc, u32 code) { stop_break(pc, code); }

// The multiply and divide family writes a (LO, HI) pair; the caller stores it in LO and HI, or in LO1 and HI1
// for the MULT1, DIV1 and MADD1 forms, and for MULT, MULTU, MADD and MADDU (the R5900's three-operand forms)
// also copies LO into rd. Both halves are the 32-bit results sign-extended; the accumulating forms read
// only the low 32 bits of the LO and HI they are given.
struct LoHi {
    u64 lo, hi;
};

P3FES_INLINE LoHi mult32(u64 rs, u64 rt) {
    const u64 p = static_cast<u64>(static_cast<s64>(static_cast<s32>(rs)) * static_cast<s32>(rt));
    return {sx32(static_cast<u32>(p)), sx32(static_cast<u32>(p >> 32))};
}
P3FES_INLINE LoHi multu32(u64 rs, u64 rt) {
    const u64 p = static_cast<u64>(static_cast<u32>(rs)) * static_cast<u32>(rt);
    return {sx32(static_cast<u32>(p)), sx32(static_cast<u32>(p >> 32))};
}
P3FES_INLINE LoHi madd32(u64 lo, u64 hi, u64 rs, u64 rt) {
    const u64 acc = (static_cast<u64>(static_cast<u32>(hi)) << 32) | static_cast<u32>(lo);
    const u64 r = acc + static_cast<u64>(static_cast<s64>(static_cast<s32>(rs)) * static_cast<s32>(rt));
    return {sx32(static_cast<u32>(r)), sx32(static_cast<u32>(r >> 32))};
}
P3FES_INLINE LoHi maddu32(u64 lo, u64 hi, u64 rs, u64 rt) {
    const u64 acc = (static_cast<u64>(static_cast<u32>(hi)) << 32) | static_cast<u32>(lo);
    const u64 r = acc + static_cast<u64>(static_cast<u32>(rs)) * static_cast<u32>(rt);
    return {sx32(static_cast<u32>(r)), sx32(static_cast<u32>(r >> 32))};
}

// The two 32-bit results of a division, before sign extension.
struct Quotient {
    u32 lo, hi;
};
// Division by zero and INT_MIN / -1 raise no exception on the R5900; the results are the ones emulators
// settled on from hardware tests: x / 0 gives LO = -1 (1 when x is negative) and HI = x, and INT_MIN / -1
// gives LO = INT_MIN and HI = 0 (F-INT-DIV).
P3FES_INLINE Quotient div_words(s32 a, s32 b) {
    if (b == 0) return {a >= 0 ? 0xFFFF'FFFFu : 1u, static_cast<u32>(a)};
    if (a == INT32_MIN && b == -1) return {0x8000'0000u, 0};
    return {static_cast<u32>(a / b), static_cast<u32>(a % b)};
}
P3FES_INLINE Quotient divu_words(u32 a, u32 b) {
    if (b == 0) return {0xFFFF'FFFFu, a};
    return {a / b, a % b};
}
P3FES_INLINE LoHi div32(u64 rs, u64 rt) {
    const Quotient q = div_words(static_cast<s32>(rs), static_cast<s32>(rt));
    return {sx32(q.lo), sx32(q.hi)};
}
P3FES_INLINE LoHi divu32(u64 rs, u64 rt) {
    const Quotient q = divu_words(static_cast<u32>(rs), static_cast<u32>(rt));
    return {sx32(q.lo), sx32(q.hi)};
}

// MTSAB and MTSAH: the funnel shift amount SA in bytes, from a byte (0-15) or halfword (0-7) count
// (F-INT-SA).
P3FES_INLINE u32 mtsab(u64 rs, u32 imm) { return (static_cast<u32>(rs) ^ imm) & 15; }
P3FES_INLINE u32 mtsah(u64 rs, u32 imm) { return ((static_cast<u32>(rs) ^ imm) & 7) << 1; }

// ---------------------------------------------------------------------------------------------------------
// Multimedia instructions (MMI). Operands are whole 128-bit registers; lane 0 is the lowest. Results that
// involve HI and LO return them for the caller to store.
// ---------------------------------------------------------------------------------------------------------

// Parallel add, subtract, compare and maximum, wrapping (EE Core Instruction Set Manual, MMI0 and MMI1).
P3FES_INLINE V128 paddw(V128 rs, V128 rt) { return as<V128>(as<U32x4>(rs) + as<U32x4>(rt)); }
P3FES_INLINE V128 psubw(V128 rs, V128 rt) { return as<V128>(as<U32x4>(rs) - as<U32x4>(rt)); }
P3FES_INLINE V128 paddh(V128 rs, V128 rt) { return as<V128>(as<U16x8>(rs) + as<U16x8>(rt)); }
P3FES_INLINE V128 psubh(V128 rs, V128 rt) { return as<V128>(as<U16x8>(rs) - as<U16x8>(rt)); }
P3FES_INLINE V128 paddb(V128 rs, V128 rt) { return as<V128>(as<U8x16>(rs) + as<U8x16>(rt)); }
P3FES_INLINE V128 psubb(V128 rs, V128 rt) { return as<V128>(as<U8x16>(rs) - as<U8x16>(rt)); }
P3FES_INLINE V128 pcgtw(V128 rs, V128 rt) { return as<V128>(as<S32x4>(rs) > as<S32x4>(rt)); }
P3FES_INLINE V128 pcgth(V128 rs, V128 rt) { return as<V128>(as<S16x8>(rs) > as<S16x8>(rt)); }
P3FES_INLINE V128 pcgtb(V128 rs, V128 rt) { return as<V128>(as<S8x16>(rs) > as<S8x16>(rt)); }
P3FES_INLINE V128 pceqw(V128 rs, V128 rt) { return as<V128>(as<U32x4>(rs) == as<U32x4>(rt)); }
P3FES_INLINE V128 pceqh(V128 rs, V128 rt) { return as<V128>(as<U16x8>(rs) == as<U16x8>(rt)); }
P3FES_INLINE V128 pceqb(V128 rs, V128 rt) { return as<V128>(as<U8x16>(rs) == as<U8x16>(rt)); }
P3FES_INLINE V128 pmaxw(V128 rs, V128 rt) { return as<V128>(__builtin_elementwise_max(as<S32x4>(rs), as<S32x4>(rt))); }
P3FES_INLINE V128 pmaxh(V128 rs, V128 rt) { return as<V128>(__builtin_elementwise_max(as<S16x8>(rs), as<S16x8>(rt))); }
P3FES_INLINE V128 pminw(V128 rs, V128 rt) { return as<V128>(__builtin_elementwise_min(as<S32x4>(rs), as<S32x4>(rt))); }
P3FES_INLINE V128 pminh(V128 rs, V128 rt) { return as<V128>(__builtin_elementwise_min(as<S16x8>(rs), as<S16x8>(rt))); }

// Saturating add and subtract: signed (PADDS*, PSUBS*) and unsigned (PADDU*, PSUBU*).
P3FES_INLINE V128 paddsw(V128 rs, V128 rt) {
    return as<V128>(__builtin_elementwise_add_sat(as<S32x4>(rs), as<S32x4>(rt)));
}
P3FES_INLINE V128 psubsw(V128 rs, V128 rt) {
    return as<V128>(__builtin_elementwise_sub_sat(as<S32x4>(rs), as<S32x4>(rt)));
}
P3FES_INLINE V128 paddsh(V128 rs, V128 rt) {
    return as<V128>(__builtin_elementwise_add_sat(as<S16x8>(rs), as<S16x8>(rt)));
}
P3FES_INLINE V128 psubsh(V128 rs, V128 rt) {
    return as<V128>(__builtin_elementwise_sub_sat(as<S16x8>(rs), as<S16x8>(rt)));
}
P3FES_INLINE V128 paddsb(V128 rs, V128 rt) {
    return as<V128>(__builtin_elementwise_add_sat(as<S8x16>(rs), as<S8x16>(rt)));
}
P3FES_INLINE V128 psubsb(V128 rs, V128 rt) {
    return as<V128>(__builtin_elementwise_sub_sat(as<S8x16>(rs), as<S8x16>(rt)));
}
P3FES_INLINE V128 padduw(V128 rs, V128 rt) {
    return as<V128>(__builtin_elementwise_add_sat(as<U32x4>(rs), as<U32x4>(rt)));
}
P3FES_INLINE V128 psubuw(V128 rs, V128 rt) {
    return as<V128>(__builtin_elementwise_sub_sat(as<U32x4>(rs), as<U32x4>(rt)));
}
P3FES_INLINE V128 padduh(V128 rs, V128 rt) {
    return as<V128>(__builtin_elementwise_add_sat(as<U16x8>(rs), as<U16x8>(rt)));
}
P3FES_INLINE V128 psubuh(V128 rs, V128 rt) {
    return as<V128>(__builtin_elementwise_sub_sat(as<U16x8>(rs), as<U16x8>(rt)));
}
P3FES_INLINE V128 paddub(V128 rs, V128 rt) {
    return as<V128>(__builtin_elementwise_add_sat(as<U8x16>(rs), as<U8x16>(rt)));
}
P3FES_INLINE V128 psubub(V128 rs, V128 rt) {
    return as<V128>(__builtin_elementwise_sub_sat(as<U8x16>(rs), as<U8x16>(rt)));
}

// PABSW and PABSH take rt; the most negative value saturates to the most positive.
P3FES_INLINE V128 pabsw(V128 rt) {
    return as<V128>(__builtin_elementwise_abs(__builtin_elementwise_sub_sat(S32x4{}, as<S32x4>(rt))));
}
P3FES_INLINE V128 pabsh(V128 rt) {
    return as<V128>(__builtin_elementwise_abs(__builtin_elementwise_sub_sat(S16x8{}, as<S16x8>(rt))));
}
// PADSBH: the low four halfwords are rs - rt, the high four rs + rt.
P3FES_INLINE V128 padsbh(V128 rs, V128 rt) {
    const U16x8 a = as<U16x8>(rs), b = as<U16x8>(rt);
    return as<V128>(__builtin_shufflevector(a - b, a + b, 0, 1, 2, 3, 12, 13, 14, 15));
}

// Interleave and pack. Names follow the manual: EXTL takes the low half of each source, EXTU the high half,
// rt supplying the even lanes of the result.
P3FES_INLINE V128 pextlw(V128 rs, V128 rt) {
    return as<V128>(__builtin_shufflevector(as<U32x4>(rt), as<U32x4>(rs), 0, 4, 1, 5));
}
P3FES_INLINE V128 pextuw(V128 rs, V128 rt) {
    return as<V128>(__builtin_shufflevector(as<U32x4>(rt), as<U32x4>(rs), 2, 6, 3, 7));
}
P3FES_INLINE V128 pextlh(V128 rs, V128 rt) {
    return as<V128>(__builtin_shufflevector(as<U16x8>(rt), as<U16x8>(rs), 0, 8, 1, 9, 2, 10, 3, 11));
}
P3FES_INLINE V128 pextuh(V128 rs, V128 rt) {
    return as<V128>(__builtin_shufflevector(as<U16x8>(rt), as<U16x8>(rs), 4, 12, 5, 13, 6, 14, 7, 15));
}
P3FES_INLINE V128 pextlb(V128 rs, V128 rt) {
    return as<V128>(
        __builtin_shufflevector(as<U8x16>(rt), as<U8x16>(rs), 0, 16, 1, 17, 2, 18, 3, 19, 4, 20, 5, 21, 6, 22, 7, 23));
}
P3FES_INLINE V128 pextub(V128 rs, V128 rt) {
    return as<V128>(__builtin_shufflevector(as<U8x16>(rt), as<U8x16>(rs), 8, 24, 9, 25, 10, 26, 11, 27, 12, 28, 13, 29,
                                            14, 30, 15, 31));
}
P3FES_INLINE V128 ppacw(V128 rs, V128 rt) {
    return as<V128>(__builtin_shufflevector(as<U32x4>(rt), as<U32x4>(rs), 0, 2, 4, 6));
}
P3FES_INLINE V128 ppach(V128 rs, V128 rt) {
    return as<V128>(__builtin_shufflevector(as<U16x8>(rt), as<U16x8>(rs), 0, 2, 4, 6, 8, 10, 12, 14));
}
P3FES_INLINE V128 ppacb(V128 rs, V128 rt) {
    return as<V128>(__builtin_shufflevector(as<U8x16>(rt), as<U8x16>(rs), 0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24,
                                            26, 28, 30));
}
P3FES_INLINE V128 pinth(V128 rs, V128 rt) {
    return as<V128>(__builtin_shufflevector(as<U16x8>(rt), as<U16x8>(rs), 0, 12, 1, 13, 2, 14, 3, 15));
}
P3FES_INLINE V128 pinteh(V128 rs, V128 rt) {
    return as<V128>(__builtin_shufflevector(as<U16x8>(rt), as<U16x8>(rs), 0, 8, 2, 10, 4, 12, 6, 14));
}
P3FES_INLINE V128 pcpyld(V128 rs, V128 rt) {
    return as<V128>(__builtin_shufflevector(as<U64x2>(rt), as<U64x2>(rs), 0, 2));
}
P3FES_INLINE V128 pcpyud(V128 rs, V128 rt) {
    return as<V128>(__builtin_shufflevector(as<U64x2>(rs), as<U64x2>(rt), 1, 3));
}

// Permutations of rt.
P3FES_INLINE V128 pexeh(V128 rt) {
    return as<V128>(__builtin_shufflevector(as<U16x8>(rt), as<U16x8>(rt), 2, 1, 0, 3, 6, 5, 4, 7));
}
P3FES_INLINE V128 prevh(V128 rt) {
    return as<V128>(__builtin_shufflevector(as<U16x8>(rt), as<U16x8>(rt), 3, 2, 1, 0, 7, 6, 5, 4));
}
P3FES_INLINE V128 pexch(V128 rt) {
    return as<V128>(__builtin_shufflevector(as<U16x8>(rt), as<U16x8>(rt), 0, 2, 1, 3, 4, 6, 5, 7));
}
P3FES_INLINE V128 pexew(V128 rt) { return as<V128>(__builtin_shufflevector(as<U32x4>(rt), as<U32x4>(rt), 2, 1, 0, 3)); }
P3FES_INLINE V128 pexcw(V128 rt) { return as<V128>(__builtin_shufflevector(as<U32x4>(rt), as<U32x4>(rt), 0, 2, 1, 3)); }
P3FES_INLINE V128 prot3w(V128 rt) {
    return as<V128>(__builtin_shufflevector(as<U32x4>(rt), as<U32x4>(rt), 1, 2, 0, 3));
}
P3FES_INLINE V128 pcpyh(V128 rt) {
    return as<V128>(__builtin_shufflevector(as<U16x8>(rt), as<U16x8>(rt), 0, 0, 0, 0, 4, 4, 4, 4));
}

P3FES_INLINE V128 pand(V128 rs, V128 rt) { return rs & rt; }
P3FES_INLINE V128 pxor(V128 rs, V128 rt) { return rs ^ rt; }
P3FES_INLINE V128 por(V128 rs, V128 rt) { return rs | rt; }
P3FES_INLINE V128 pnor(V128 rs, V128 rt) { return ~(rs | rt); }

// Shifts of rt by an immediate (PSLLH, PSRLH, PSRAH take 4 bits; PSLLW, PSRLW, PSRAW 5 bits).
P3FES_INLINE V128 psllh(V128 rt, u32 sa) { return as<V128>(as<U16x8>(rt) << static_cast<u16>(sa & 15)); }
P3FES_INLINE V128 psrlh(V128 rt, u32 sa) { return as<V128>(as<U16x8>(rt) >> static_cast<u16>(sa & 15)); }
P3FES_INLINE V128 psrah(V128 rt, u32 sa) { return as<V128>(as<S16x8>(rt) >> static_cast<s16>(sa & 15)); }
P3FES_INLINE V128 psllw(V128 rt, u32 sa) { return as<V128>(as<U32x4>(rt) << (sa & 31)); }
P3FES_INLINE V128 psrlw(V128 rt, u32 sa) { return as<V128>(as<U32x4>(rt) >> (sa & 31)); }
P3FES_INLINE V128 psraw(V128 rt, u32 sa) { return as<V128>(as<S32x4>(rt) >> static_cast<s32>(sa & 31)); }

// PSLLVW, PSRLVW and PSRAVW shift words 0 and 2 of rt by the low five bits of the same words of rs and
// sign-extend each 32-bit result into a doubleword.
P3FES_INLINE V128 psllvw(V128 rs, V128 rt) {
    const U32x4 s = as<U32x4>(rs), t = as<U32x4>(rt);
    return V128{sx32(t[0] << (s[0] & 31)), sx32(t[2] << (s[2] & 31))};
}
P3FES_INLINE V128 psrlvw(V128 rs, V128 rt) {
    const U32x4 s = as<U32x4>(rs), t = as<U32x4>(rt);
    return V128{sx32(t[0] >> (s[0] & 31)), sx32(t[2] >> (s[2] & 31))};
}
P3FES_INLINE V128 psravw(V128 rs, V128 rt) {
    const U32x4 s = as<U32x4>(rs), t = as<U32x4>(rt);
    return V128{sx32(static_cast<u32>(static_cast<s32>(t[0]) >> (s[0] & 31))),
                sx32(static_cast<u32>(static_cast<s32>(t[2]) >> (s[2] & 31)))};
}

// PEXT5 and PPAC5 convert between 1:5:5:5 pixels (in the low halfword of each word) and 8:8:8:8 pixels.
P3FES_INLINE V128 pext5(V128 rt) {
    const U32x4 v = as<U32x4>(rt);
    return as<V128>(((v & 0x001F) << 3) | ((v & 0x03E0) << 6) | ((v & 0x7C00) << 9) | ((v & 0x8000) << 16));
}
P3FES_INLINE V128 ppac5(V128 rt) {
    const U32x4 v = as<U32x4>(rt);
    return as<V128>(((v >> 3) & 0x001F) | ((v >> 6) & 0x03E0) | ((v >> 9) & 0x7C00) | ((v >> 16) & 0x8000));
}

// QFSRV: the 256-bit value rs:rt shifted right by SA bytes, low 128 bits.
P3FES_INLINE V128 qfsrv(V128 rs, V128 rt, u32 sa) {
    sa = (sa & 15) * 8;
    if (sa == 0) return rt;
    const unsigned __int128 hi = as<unsigned __int128>(rs), lo = as<unsigned __int128>(rt);
    return as<V128>((lo >> sa) | (hi << (128 - sa)));
}

// PLZCW: for words 0 and 1 of rs, the number of leading bits equal to the sign bit, not counting the sign bit.
// Only the low doubleword of rd is written.
P3FES_INLINE u64 plzcw(V128 rs) {
    const U32x4 v = as<U32x4>(rs);
    const u32 a = static_cast<u32>(__builtin_clzg(v[0] ^ static_cast<u32>(static_cast<s32>(v[0]) >> 31), 32)) - 1;
    const u32 b = static_cast<u32>(__builtin_clzg(v[1] ^ static_cast<u32>(static_cast<s32>(v[1]) >> 31), 32)) - 1;
    return static_cast<u64>(a) | (static_cast<u64>(b) << 32);
}

// The multiplies that fill HI and LO also return the value rd receives (when rd is not $zero). HI and LO are
// whole 128-bit registers: pipeline 0 owns doubleword 0 and pipeline 1 doubleword 1.
struct MmiMul {
    V128 rd, hi, lo;
};

// PMULTW/PMULTUW, PMADDW/PMADDUW, PMSUBW: words 0 and 2 of rs and rt multiply into doublewords 0 and 1 of rd.
// Acc selects 0 plain, +1 add to, -1 subtract from the 64-bit value (HI word : LO word) of each pipeline;
// HI and LO then hold the sign-extended halves of that result (EE Core Instruction Set Manual).
template <bool Signed, int Acc>
P3FES_INLINE MmiMul mmi_mulw(V128 hi, V128 lo, V128 rs, V128 rt) {
    const U32x4 s = as<U32x4>(rs), t = as<U32x4>(rt), h = as<U32x4>(hi), l = as<U32x4>(lo);
    u64 r[2], hi_out[2], lo_out[2];
    for (int k = 0; k < 2; ++k) {
        const int i = 2 * k;
        const u64 product = Signed ? static_cast<u64>(static_cast<s64>(static_cast<s32>(s[i])) * static_cast<s32>(t[i]))
                                   : static_cast<u64>(s[i]) * t[i];
        const u64 acc = (static_cast<u64>(h[i]) << 32) | l[i];
        r[k] = Acc > 0 ? acc + product : Acc < 0 ? acc - product : product;
        lo_out[k] = sx32(static_cast<u32>(r[k]));
        hi_out[k] = sx32(static_cast<u32>(r[k] >> 32));
    }
    return {V128{r[0], r[1]}, V128{hi_out[0], hi_out[1]}, V128{lo_out[0], lo_out[1]}};
}
P3FES_INLINE MmiMul pmultw(V128 rs, V128 rt) { return mmi_mulw<true, 0>({}, {}, rs, rt); }
P3FES_INLINE MmiMul pmultuw(V128 rs, V128 rt) { return mmi_mulw<false, 0>({}, {}, rs, rt); }
P3FES_INLINE MmiMul pmaddw(V128 hi, V128 lo, V128 rs, V128 rt) { return mmi_mulw<true, 1>(hi, lo, rs, rt); }
P3FES_INLINE MmiMul pmadduw(V128 hi, V128 lo, V128 rs, V128 rt) { return mmi_mulw<false, 1>(hi, lo, rs, rt); }
P3FES_INLINE MmiMul pmsubw(V128 hi, V128 lo, V128 rs, V128 rt) { return mmi_mulw<true, -1>(hi, lo, rs, rt); }

// PMULTH, PMADDH, PMSUBH: the eight signed halfword products go to the words LO0, LO1, HI0, HI1, LO2, LO3,
// HI2, HI3 (in that order), 32 bits each, and rd receives LO0, HI0, LO2, HI2.
template <int Acc>
P3FES_INLINE MmiMul mmi_mulh(V128 hi, V128 lo, V128 rs, V128 rt) {
    const S16x8 s = as<S16x8>(rs), t = as<S16x8>(rt);
    U32x4 h = as<U32x4>(hi), l = as<U32x4>(lo);
    for (int i = 0; i < 8; ++i) {
        const u32 product = static_cast<u32>(static_cast<s32>(s[i]) * static_cast<s32>(t[i]));
        const int group = 2 * (i >> 2), lane = i & 3;
        if (lane < 2)
            l[group + lane] = Acc > 0 ? l[group + lane] + product : Acc < 0 ? l[group + lane] - product : product;
        else
            h[group + lane - 2] = Acc > 0   ? h[group + lane - 2] + product
                                  : Acc < 0 ? h[group + lane - 2] - product
                                            : product;
    }
    return {as<V128>(U32x4{l[0], h[0], l[2], h[2]}), as<V128>(h), as<V128>(l)};
}
P3FES_INLINE MmiMul pmulth(V128 rs, V128 rt) { return mmi_mulh<0>({}, {}, rs, rt); }
P3FES_INLINE MmiMul pmaddh(V128 hi, V128 lo, V128 rs, V128 rt) { return mmi_mulh<1>(hi, lo, rs, rt); }
P3FES_INLINE MmiMul pmsubh(V128 hi, V128 lo, V128 rs, V128 rt) { return mmi_mulh<-1>(hi, lo, rs, rt); }

// PHMADH and PHMSBH: pairs of halfword products added or subtracted (high of the pair minus low for PHMSBH)
// into LO0, HI0, LO2 and HI2; rd receives them. The odd words hold the odd product (its complement for PHMSBH).
template <bool Sub>
P3FES_INLINE MmiMul mmi_hmulh(V128 hi, V128 lo, V128 rs, V128 rt) {
    const S16x8 s = as<S16x8>(rs), t = as<S16x8>(rt);
    U32x4 h = as<U32x4>(hi), l = as<U32x4>(lo);
    for (int g = 0; g < 2; ++g) {
        u32 p[4];
        for (int j = 0; j < 4; ++j)
            p[j] = static_cast<u32>(static_cast<s32>(s[4 * g + j]) * static_cast<s32>(t[4 * g + j]));
        l[2 * g] = Sub ? p[1] - p[0] : p[1] + p[0];
        h[2 * g] = Sub ? p[3] - p[2] : p[3] + p[2];
        l[2 * g + 1] = Sub ? ~p[1] : p[1];
        h[2 * g + 1] = Sub ? ~p[3] : p[3];
    }
    return {as<V128>(U32x4{l[0], h[0], l[2], h[2]}), as<V128>(h), as<V128>(l)};
}
P3FES_INLINE MmiMul phmadh(V128 hi, V128 lo, V128 rs, V128 rt) { return mmi_hmulh<false>(hi, lo, rs, rt); }
P3FES_INLINE MmiMul phmsbh(V128 hi, V128 lo, V128 rs, V128 rt) { return mmi_hmulh<true>(hi, lo, rs, rt); }

struct HiLo {
    V128 hi, lo;
};

// PDIVW and PDIVUW divide words 0 and 2 of rs by the same words of rt into doublewords 0 and 1 of LO
// (quotients) and HI (remainders), each sign-extended. PDIVBW divides the four words of rs by the low
// halfword of rt (sign-extended), into the four words of LO and HI.
P3FES_INLINE HiLo pdivw(V128 rs, V128 rt) {
    const U32x4 s = as<U32x4>(rs), t = as<U32x4>(rt);
    const Quotient a = div_words(static_cast<s32>(s[0]), static_cast<s32>(t[0]));
    const Quotient b = div_words(static_cast<s32>(s[2]), static_cast<s32>(t[2]));
    return {V128{sx32(a.hi), sx32(b.hi)}, V128{sx32(a.lo), sx32(b.lo)}};
}
P3FES_INLINE HiLo pdivuw(V128 rs, V128 rt) {
    const U32x4 s = as<U32x4>(rs), t = as<U32x4>(rt);
    const Quotient a = divu_words(s[0], t[0]);
    const Quotient b = divu_words(s[2], t[2]);
    return {V128{sx32(a.hi), sx32(b.hi)}, V128{sx32(a.lo), sx32(b.lo)}};
}
P3FES_INLINE HiLo pdivbw(V128 rs, V128 rt) {
    const U32x4 s = as<U32x4>(rs);
    const s32 divisor = as<S16x8>(rt)[0];
    U32x4 q, r;
    for (int i = 0; i < 4; ++i) {
        const Quotient d = div_words(static_cast<s32>(s[i]), divisor);
        q[i] = d.lo;
        r[i] = d.hi;
    }
    return {as<V128>(r), as<V128>(q)};
}

// PMFHL.* read HI and LO into rd; PMTHL.LW writes words 0 and 2 of LO and HI from rs. The words not named
// keep their values.
P3FES_INLINE V128 pmfhl_lw(V128 hi, V128 lo) {
    const U32x4 h = as<U32x4>(hi), l = as<U32x4>(lo);
    return as<V128>(U32x4{l[0], h[0], l[2], h[2]});
}
P3FES_INLINE V128 pmfhl_uw(V128 hi, V128 lo) {
    const U32x4 h = as<U32x4>(hi), l = as<U32x4>(lo);
    return as<V128>(U32x4{l[1], h[1], l[3], h[3]});
}
// PMFHL.SLW: the 64-bit (HI word : LO word) of each pipeline saturated to a signed 32-bit value, sign-extended.
P3FES_INLINE V128 pmfhl_slw(V128 hi, V128 lo) {
    const U32x4 h = as<U32x4>(hi), l = as<U32x4>(lo);
    u64 r[2];
    for (int k = 0; k < 2; ++k) {
        const s64 v = static_cast<s64>((static_cast<u64>(h[2 * k]) << 32) | l[2 * k]);
        r[k] = v >= 0x7FFF'FFFF ? 0x7FFF'FFFFull : v <= -0x8000'0000ll ? 0xFFFF'FFFF'8000'0000ull : static_cast<u64>(v);
    }
    return V128{r[0], r[1]};
}
P3FES_INLINE V128 pmfhl_lh(V128 hi, V128 lo) {
    const U16x8 h = as<U16x8>(hi), l = as<U16x8>(lo);
    return as<V128>(U16x8{l[0], l[2], h[0], h[2], l[4], l[6], h[4], h[6]});
}
// PMFHL.SH: the words LO0, LO1, HI0, HI1, LO2, LO3, HI2, HI3 each saturated to a signed 16-bit value.
P3FES_INLINE V128 pmfhl_sh(V128 hi, V128 lo) {
    const S32x4 h = as<S32x4>(hi), l = as<S32x4>(lo);
    const S32x4 words0 = {l[0], l[1], h[0], h[1]}, words1 = {l[2], l[3], h[2], h[3]};
    const S32x4 low = __builtin_elementwise_min(__builtin_elementwise_max(words0, S32x4{} - 0x8000), S32x4{} + 0x7FFF);
    const S32x4 high = __builtin_elementwise_min(__builtin_elementwise_max(words1, S32x4{} - 0x8000), S32x4{} + 0x7FFF);
    return as<V128>(__builtin_shufflevector(as<S16x8>(low), as<S16x8>(high), 0, 2, 4, 6, 8, 10, 12, 14));
}
P3FES_INLINE HiLo pmthl_lw(V128 hi, V128 lo, V128 rs) {
    const U32x4 s = as<U32x4>(rs);
    U32x4 h = as<U32x4>(hi), l = as<U32x4>(lo);
    l[0] = s[0];
    h[0] = s[1];
    l[2] = s[2];
    h[2] = s[3];
    return {as<V128>(h), as<V128>(l)};
}

// ---------------------------------------------------------------------------------------------------------
// What generated code uses to move registers, take safe points and call through the function table.
// ---------------------------------------------------------------------------------------------------------

// The effective address of a load or store: the 32-bit sum of the base register's low word and the offset.
P3FES_INLINE u32 ea(u64 base, s32 offset) { return static_cast<u32>(base) + static_cast<u32>(offset); }

P3FES_INLINE V128 read128(const Gpr& r) { return V128{r.lo, r.hi}; }
P3FES_INLINE void write128(Gpr& r, V128 v) {
    r.lo = v[0];
    r.hi = v[1];
}
// A VU0 register as a quadword, for QMFC2, QMTC2, LQC2 and SQC2.
P3FES_INLINE V128 read_vf(const u32* vf) { return as<V128>(U32x4{vf[0], vf[1], vf[2], vf[3]}); }
P3FES_INLINE void write_vf(u32* vf, V128 v) {
    const U32x4 w = as<U32x4>(v);
    vf[0] = w[0];
    vf[1] = w[1];
    vf[2] = w[2];
    vf[3] = w[3];
}

// A VU0 register (four words) between the context and a function's local copy of it (emit_state.h). The local's
// address never leaves the function.
P3FES_INLINE void copy_vector(u32* P3FES_NOESCAPE dst, const u32* src) { __builtin_memcpy(dst, src, 16); }

// A register local of a translated function; it may end up unused when every path to it stops.
#define P3FES_REG [[maybe_unused]]

// Safe points sit at function entries and loop back-edges (DESIGN.txt section 2). Function entries only look at
// the asynchronous request flag. A back-edge also counts down the context's budget, which is what makes the
// virtual clock advance in a loop that waits for something (runtime.h); when the budget runs out the slow path
// advances the clock, runs due events, delivers interrupts and lets a higher-priority thread run. Back-edges
// also keep the compiler from caching loads across iterations.
P3FES_INLINE void poll(Context& c, u32 pc) {
    if (__builtin_expect(stop_requested(), 0)) safe_point(c, pc);
}
// The last budgeted edge reaches the deadline. Promoted code must write back its locals
// between this check and safe_point, so both forms use the same predicate.
P3FES_INLINE bool poll_loop_due(Context& c) {
    barrier();
    return __builtin_expect(--c.budget <= 0 || stop_requested(), 0);
}
P3FES_INLINE void poll_loop(Context& c, u32 pc) {
    if (poll_loop_due(c)) safe_point(c, pc);
}

}  // namespace p3fes::cpu
