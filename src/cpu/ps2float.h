#pragma once
// A bit-exact integer model of the PS2's floating point (DESIGN.txt sections 2 and 6): the EE's FPU (COP1)
// and the FMAC and FDIV arithmetic VU0 shares with it. It works on raw bit patterns with integer
// arithmetic only, so it is exact whatever the host's rounding mode, flush modes or fused multiply-add are.
//
// Exponent zero reads as signed zero for arithmetic. Exponent 255 is finite. The adder
// has one alignment guard bit, and the multiplier and FDIV unit have observable low-bit
// behavior. Overflow saturates to a signed all-ones magnitude. An underflowing add can
// leave a readable fraction below the minimum normal exponent. See knowledge/fp_semantics.md.

#include "common/bytes.h"

namespace p3fes::cpu::ps2f {

// What an operation raised. The FPU maps these to FCR31 bits and VU0 to MAC and status bits.
inline constexpr u8 kOverflow = 1, kUnderflow = 2, kInvalid = 4, kDivZero = 8, kProductUnderflow = 16,
                    kProductZero = 32, kProductNegative = 64;

inline constexpr u32 kSignBit = 0x8000'0000;
inline constexpr u32 kMaxFloat = 0x7FFF'FFFF;  // the saturated magnitude

// A denormal becomes a zero with the same sign.
inline u32 flush(u32 v) { return ((v >> 23) & 0xFF) == 0 ? v & kSignBit : v; }

// The 24 by 24 bit multiplier's product of two significands (F-MUL): the plain product, less the carry its
// radix-four Booth array drops across column 15 when that carry would have changed the result.
P3FES_API u64 significand_product(u32 a, u32 b);

// Whether the dropped carry applies to a multiplicand whose low 16 bits are zero (a power of two, a short fraction:
// 1.0, 0.5, 129.5), for each value of the multiplier's low 16 bits. Only the low 16 bits of both operands reach column
// 15 of the Booth array, so the answer for such a multiplicand is the answer for 0x800000, which this table holds
// (bit b of `words` is the value for a multiplier whose low 16 bits are b), built from significand_product when the
// program starts. A product that satisfies significand_product's precondition loses 0x8000 exactly when the bit is set.
struct BoothShortTable {
    u32 words[2048];
    BoothShortTable();
};
extern P3FES_API const BoothShortTable kBoothShort;
inline bool booth_short_drops(u32 multiplier_low16) {
    return (kBoothShort.words[multiplier_low16 >> 5] >> (multiplier_low16 & 31)) & 1;
}

// EE arithmetic on raw operands. Each operation ORs its exceptions into `raised`.
P3FES_API u32 add(u32 a, u32 b, u8& raised);
P3FES_API u32 sub(u32 a, u32 b, u8& raised);
P3FES_API u32 mul(u32 a, u32 b, u8& raised);
// A zero divisor gives +/-max (sign from both operands), raising kInvalid for 0/0 and kDivZero otherwise.
P3FES_API u32 div(u32 a, u32 b, u8& raised);
// sqrt(|x|); the operand sign drives the invalid flag.
P3FES_API u32 sqrt(u32 x, u8& raised);
// a / sqrt(|b|); a zero b behaves like div's zero divisor, and kInvalid is raised when b is negative.
P3FES_API u32 rsqrt(u32 a, u32 b, u8& raised);
// acc + a * b and acc - a * b with the product truncated to a float first: never fused.
P3FES_API u32 madd(u32 acc, u32 a, u32 b, u8& raised, bool acc_overflow = false);
P3FES_API u32 msub(u32 acc, u32 a, u32 b, u8& raised, bool acc_overflow = false);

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
// MAX and MIN select an input bit pattern, including denormal encodings and signed zeros.
inline s64 total_key(u32 v) {
    const s64 mag = v & 0x7FFF'FFFF;
    return (v >> 31) ? -mag - 1 : mag;
}
inline u32 max(u32 a, u32 b) { return total_key(a) >= total_key(b) ? a : b; }
inline u32 min(u32 a, u32 b) { return total_key(a) <= total_key(b) ? a : b; }

}  // namespace p3fes::cpu::ps2f

namespace p3fes::cpu::fpu {

// EE control register bits and hardware readback (knowledge/fp_semantics.md, F-FCR31-LAYOUT).
namespace fcr31 {
inline constexpr u32 C = 1u << 23;                // condition, set by C.cond.S
inline constexpr u32 I = 1u << 17, D = 1u << 16;  // invalid, divide by zero
inline constexpr u32 O = 1u << 15, U = 1u << 14;  // overflow, underflow
inline constexpr u32 SI = 1u << 6, SD = 1u << 5;  // sticky copies, cleared only by CTC1
inline constexpr u32 SO = 1u << 4, SU = 1u << 3;
inline constexpr u32 kWritable = C | I | D | O | U | SI | SD | SO | SU;
inline constexpr u32 kReadOr = 0x0100'0001;  // CFC1 reports flush-to-zero (bit 24) and round toward zero (bit 0)
inline constexpr u32 kRevision = 0x2E30;     // FCR0
}  // namespace fcr31

// CFC1 decodes the high register-index bit to select revision or status.
inline u32 cfc1(unsigned reg, u32 status) {
    return reg < 16 ? fcr31::kRevision : (status & fcr31::kWritable) | fcr31::kReadOr;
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
P3FES_API u32 add_s(u32 fs, u32 ft, u32& status);
P3FES_API u32 sub_s(u32 fs, u32 ft, u32& status);
P3FES_API u32 mul_s(u32 fs, u32 ft, u32& status);
P3FES_API u32 div_s(u32 fs, u32 ft, u32& status);
P3FES_API u32 sqrt_s(u32 ft, u32& status);
P3FES_API u32 rsqrt_s(u32 fs, u32 ft, u32& status);
P3FES_API u32 madd_s(u32 acc, u32 fs, u32 ft, u32& status, bool acc_overflow = false);  // acc + fs * ft
P3FES_API u32 msub_s(u32 acc, u32 fs, u32 ft, u32& status, bool acc_overflow = false);  // acc - fs * ft
P3FES_API u32 abs_s(u32 fs, u32& status);
P3FES_API u32 neg_s(u32 fs, u32& status);
P3FES_API u32 max_s(u32 fs, u32 ft, u32& status);
P3FES_API u32 min_s(u32 fs, u32 ft, u32& status);
}  // namespace exact

}  // namespace p3fes::cpu::fpu
