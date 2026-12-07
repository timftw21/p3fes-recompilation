#pragma once
// A bit-exact integer model of the PS2's floating point (DESIGN.txt sections 2 and 6): the EE's FPU (COP1)
// and the FMAC and FDIV arithmetic VU0 shares with it. It works on raw bit patterns with integer
// arithmetic only, so it is exact whatever the host's rounding mode, flush modes or fused multiply-add are.
//
// The numbers are not IEEE 754 (ps2tek, EE COP1 floating point format): exponent 0 is zero, with denormals
// flushed to a zero that keeps its sign, in the inputs and in the results; exponent 255 is an ordinary
// finite value; there are no infinities or NaNs; every result is truncated toward zero; a result whose
// exponent would reach 255 saturates to +/-0x7F7FFFFF and one whose exponent would fall to 0 becomes a
// signed zero, each raising a flag. knowledge/fp_semantics.md gives the source of every rule and marks the
// ones no documentation settles.
//
// This header is the model. fpfast.h has the functions generated code calls (host double arithmetic with the
// results truncated by bit operations); `p3fes-tool cpu --model` compares the two.

#include "common/bytes.h"

namespace p3fes::cpu::ps2f {

// What an operation raised. The FPU maps these to FCR31 bits and VU0 to MAC and status bits.
inline constexpr u8 kOverflow = 1, kUnderflow = 2, kInvalid = 4, kDivZero = 8;

inline constexpr u32 kSignBit = 0x8000'0000;
inline constexpr u32 kMaxFloat = 0x7F7F'FFFF;  // the saturated magnitude

// A denormal becomes a zero with the same sign.
inline u32 flush(u32 v) { return ((v >> 23) & 0xFF) == 0 ? v & kSignBit : v; }

// a + b, a - b, a * b and a / b, truncated toward zero. `raised` is ORed with what happened.
u32 add(u32 a, u32 b, u8& raised);
u32 sub(u32 a, u32 b, u8& raised);
u32 mul(u32 a, u32 b, u8& raised);
// A zero divisor gives +/-max (sign from both operands), raising kInvalid for 0/0 and kDivZero otherwise.
u32 div(u32 a, u32 b, u8& raised);
// sqrt(|x|); kInvalid when x is negative and not zero.
u32 sqrt(u32 x, u8& raised);
// a / sqrt(|b|); a zero b behaves like div's zero divisor, and kInvalid is raised when b is negative.
u32 rsqrt(u32 a, u32 b, u8& raised);
// acc + a * b and acc - a * b with the product truncated to a float first: never fused.
u32 madd(u32 acc, u32 a, u32 b, u8& raised);
u32 msub(u32 acc, u32 a, u32 b, u8& raised);

// Float to a signed fixed-point integer with `fraction_bits` fraction bits, truncated toward zero and
// saturated to 0x7FFFFFFF or 0x80000000 (CVT.W.S, VU FTOI0/4/12/15).
inline u32 to_int(u32 v, unsigned fraction_bits) {
    const int exponent = static_cast<int>((v >> 23) & 0xFF);
    if (exponent == 0) return 0;
    const int e = exponent - 127 + static_cast<int>(fraction_bits);  // the value is man * 2^(e - 23)
    const bool negative = (v >> 31) != 0;
    if (e < 0) return 0;
    if (e >= 31) return negative ? 0x8000'0000u : 0x7FFF'FFFFu;
    const u32 man = (v & 0x7F'FFFF) | 0x80'0000;
    const u32 mag = e >= 23 ? man << (e - 23) : man >> (23 - e);
    return negative ? 0u - mag : mag;
}
// A signed integer to float, truncated toward zero (CVT.S.W).
inline u32 from_int(u32 w) {
    if (w == 0) return 0;
    const bool negative = (w >> 31) != 0;
    const u32 mag = negative ? 0u - w : w;
    const int p = 31 - __builtin_clz(mag);
    const u32 man = p >= 23 ? mag >> (p - 23) : mag << (23 - p);
    return (negative ? kSignBit : 0) | static_cast<u32>(127 + p) << 23 | (man & 0x7F'FFFF);
}

// Numeric order of flushed values: both zeros are 0.
inline s64 value_key(u32 v) {
    const s64 mag = ((v >> 23) & 0xFF) == 0 ? 0 : static_cast<s64>(v & 0x7FFF'FFFF);
    return (v >> 31) ? -mag : mag;
}
// Numeric comparisons on flushed values; -0 equals +0.
inline bool equal(u32 a, u32 b) { return value_key(a) == value_key(b); }
inline bool less(u32 a, u32 b) { return value_key(a) < value_key(b); }
inline bool less_equal(u32 a, u32 b) { return value_key(a) <= value_key(b); }
// MAX and MIN order -0 below +0 and return the flushed operand.
inline s64 total_key(u32 v) {
    const s64 mag = ((v >> 23) & 0xFF) == 0 ? 0 : static_cast<s64>(v & 0x7FFF'FFFF);
    return (v >> 31) ? -mag - 1 : mag;
}
inline u32 max(u32 a, u32 b) { return total_key(a) >= total_key(b) ? flush(a) : flush(b); }
inline u32 min(u32 a, u32 b) { return total_key(a) <= total_key(b) ? flush(a) : flush(b); }

}  // namespace p3fes::cpu::ps2f

namespace p3fes::cpu::fpu {

// FCR31 as the R5900 implements it. ps2tek names the register without a bit table; the layout is recalled from
// the EE Core User's Manual (knowledge/fp_semantics.md, F-FCR31-LAYOUT).
namespace fcr31 {
inline constexpr u32 C = 1u << 23;                // condition, set by C.cond.S
inline constexpr u32 I = 1u << 17, D = 1u << 16;  // invalid, divide by zero
inline constexpr u32 O = 1u << 15, U = 1u << 14;  // overflow, underflow
inline constexpr u32 SI = 1u << 6, SD = 1u << 5;  // sticky copies, cleared only by CTC1
inline constexpr u32 SO = 1u << 4, SU = 1u << 3;
inline constexpr u32 kWritable = C | I | D | O | U | SI | SD | SO | SU;
inline constexpr u32 kReadOr = 0x0100'0001;  // CFC1 reports flush-to-zero (bit 24) and round toward zero (bit 0)
inline constexpr u32 kRevision = 0x2E00;     // FCR0
}  // namespace fcr31

// CFC1 and CTC1 on the control registers: 0 is the revision, 31 the status, the others read as zero.
inline u32 cfc1(unsigned reg, u32 status) {
    return reg == 0 ? fcr31::kRevision : reg == 31 ? (status & fcr31::kWritable) | fcr31::kReadOr : 0;
}
inline u32 ctc1_status(u32 value) { return value & fcr31::kWritable; }

// C.F, C.EQ, C.LT and C.LE: the new condition bit. FCR31's C bit is `(status & ~fcr31::C) | (c ? fcr31::C : 0)`.
inline bool c_f_s(u32, u32) { return false; }
inline bool c_eq_s(u32 fs, u32 ft) { return ps2f::equal(fs, ft); }
inline bool c_lt_s(u32 fs, u32 ft) { return ps2f::less(fs, ft); }
inline bool c_le_s(u32 fs, u32 ft) { return ps2f::less_equal(fs, ft); }
inline u32 with_condition(u32 status, bool c) { return (status & ~fcr31::C) | (c ? fcr31::C : 0); }
inline u32 cvt_w_s(u32 fs) { return ps2f::to_int(fs, 0); }
inline u32 cvt_s_w(u32 fs) { return ps2f::from_int(fs); }

// The COP1 operations on the exact model. Each takes the operands' raw bits and FCR31 and returns the result;
// the flags the operation can raise are updated in `status` (the cause bits it can raise are cleared first,
// the sticky bits only set). ADDA.S, SUBA.S, MULA.S, MADDA.S and MSUBA.S are the same functions with the result
// going to the accumulator. The functions of the same names directly in fpu:: (fpfast.h) are the ones generated
// code calls.
namespace exact {
u32 add_s(u32 fs, u32 ft, u32& status);
u32 sub_s(u32 fs, u32 ft, u32& status);
u32 mul_s(u32 fs, u32 ft, u32& status);
u32 div_s(u32 fs, u32 ft, u32& status);
u32 sqrt_s(u32 ft, u32& status);
u32 rsqrt_s(u32 fs, u32 ft, u32& status);
u32 madd_s(u32 acc, u32 fs, u32 ft, u32& status);  // acc + fs * ft
u32 msub_s(u32 acc, u32 fs, u32 ft, u32& status);  // acc - fs * ft
u32 abs_s(u32 fs, u32& status);
u32 neg_s(u32 fs, u32& status);
u32 max_s(u32 fs, u32 ft, u32& status);
u32 min_s(u32 fs, u32 ft, u32& status);
}  // namespace exact

}  // namespace p3fes::cpu::fpu
