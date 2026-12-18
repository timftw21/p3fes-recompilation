#pragma once
// The VU0 FMAC operations generated code calls when nothing reads the MAC and status flags (vu0.h): the operation,
// the destination mask and whether the result goes to the accumulator are template arguments, so each call site
// compiles to the straight-line vector code it needs and the compiler keeps the register locals in vector registers.
// Every result is the exact model's (ps2float.h, lane by lane); `cpu --model` checks all of them.
//
// Multiplication builds each operand's magnitude as a double with the PS2 exponent bias (the double product of two
// 24-bit significands is exact) and reads the product's exponent and fraction straight out of its bits. The one
// result the double cannot give is the multiplier's dropped Booth carry (F-MUL): lanes where it can change the
// output go to `mul_exact` (vu0.cpp), the same multiplier in integer vector arithmetic. Addition aligns and adds the
// 24-bit significands as integers (one guard bit, F-ADD-ALIGN) and lets the float conversion of the sum find its
// leading bit.

#include <immintrin.h>

#include "cpu/fpfast.h"
#include "cpu/vu0.h"

namespace p3fes::cpu::vu0 {

// Four results and, when asked for, the lanes (bit i of a movemask is lane i, x first) that saturated.
struct Lanes {
    __m128i bits;
    unsigned over;
};

namespace detail {

// The dest mask as r5900.h has it (x = 8) turned around into a movemask's lane order (x = 1), and back.
constexpr unsigned reverse4(unsigned m) {
    return ((m & 1) << 3) | ((m & 2) << 1) | ((m & 4) >> 1) | ((m & 8) >> 3);
}

// The slow paths, out of line (vu0.cpp). `mul_exact` is the multiplier with the dropped carry for lanes where it
// matters, `fmac_model` the lane-by-lane model for accumulate operations with an overflow in play; it returns the
// destination register's new value.
P3FES_API Lanes mul_exact(__m128i a, __m128i b);
// ps2f::significand_product (the 48-bit product with the dropped carry) of four pairs of 32-bit values.
P3FES_API __m256i significand_product4(__m128i a, __m128i b);
P3FES_API __m128i fmac_model(u8& acc_overflow, Fmac op, bool writes_acc, __m128i old_out, __m128i acc, __m128i s, __m128i t,
                   u8 dest);

P3FES_FAST __m128i load4(const u32* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); }
P3FES_FAST void store4(u32* p, __m128i v) { _mm_storeu_si128(reinterpret_cast<__m128i*>(p), v); }

P3FES_FAST __m128i narrow_lanes(__m256i x) {
    return _mm256_castsi256_si128(_mm256_permutevar8x32_epi32(x, _mm256_setr_epi32(0, 2, 4, 6, 0, 2, 4, 6)));
}

// A magnitude (sign bit clear, exponent field not zero) as a double with the PS2 exponent bias.
P3FES_FAST __m256d magnitude_double(__m128i m) {
    return _mm256_castsi256_pd(_mm256_add_epi64(_mm256_slli_epi64(_mm256_cvtepu32_epi64(m), 29),
                                                _mm256_set1_epi64x(896ll << 52)));
}

// a * b. A lane whose operand has exponent field 0 is a signed zero (the model returns before the multiplier).
// Otherwise the double product is exact, its exponent and top 23 fraction bits are the truncated result and the
// range check on the exponent saturates or flushes it. Not for the lanes where the multiplier drops a carry.
template <bool Over>
P3FES_FAST Lanes mul(__m128i a, __m128i b) {
    const __m128i magnitude = _mm_set1_epi32(0x7FFF'FFFF), normal = _mm_set1_epi32(0x0080'0000);
    const __m128i ma = _mm_and_si128(a, magnitude), mb = _mm_and_si128(b, magnitude);
    const __m128i zero = _mm_or_si128(_mm_cmpgt_epi32(normal, ma), _mm_cmpgt_epi32(normal, mb));
    // The multiplier drops a carry only where the product's low 23 bits are below 0x8000 and the multiplier's
    // low 16 bits are not zero (ps2float.cpp). A zero lane never reaches it.
    const __m128i low = _mm_and_si128(_mm_mullo_epi32(a, b), _mm_set1_epi32(0x7F'FFFF));
    const __m128i no_digits = _mm_cmpeq_epi32(_mm_and_si128(b, _mm_set1_epi32(0xFFFF)), _mm_setzero_si128());
    const __m128i candidate =
        _mm_andnot_si128(_mm_or_si128(zero, no_digits), _mm_cmpgt_epi32(_mm_set1_epi32(0x8000), low));
    if (__builtin_expect(!_mm_testz_si128(candidate, candidate), 0)) return mul_exact(a, b);
    const __m256i product = _mm256_castpd_si256(_mm256_mul_pd(magnitude_double(ma), magnitude_double(mb)));
    // The result's exponent and fraction in one number: (exponent << 23) | fraction, before range checks.
    const __m256i r = _mm256_sub_epi64(_mm256_srli_epi64(product, 29), _mm256_set1_epi64x(896ll << 23));
    const __m256i over = _mm256_cmpgt_epi64(r, _mm256_set1_epi64x(0x7FFF'FFFF));
    const __m256i under = _mm256_cmpgt_epi64(_mm256_set1_epi64x(0x80'0000), r);
    __m256i v = _mm256_blendv_epi8(r, _mm256_set1_epi64x(0x7FFF'FFFF), over);
    v = _mm256_andnot_si256(under, v);
    const __m128i sign = _mm_and_si128(_mm_xor_si128(a, b), _mm_set1_epi32(INT32_MIN));
    Lanes out;
    out.bits = _mm_or_si128(_mm_andnot_si128(zero, narrow_lanes(v)), sign);
    out.over = Over ? static_cast<unsigned>(_mm256_movemask_pd(_mm256_castsi256_pd(over))) : 0;
    return out;
}

// a + b: the sum of the two operands' magnitudes or their difference (the larger is the first), the aligned
// smaller one truncated at one guard bit below the larger's 24 bits. An operand whose exponent field is 0 counts as
// zero, whatever its fraction holds. The sum (at most 26 bits) is truncated to 24 bits before its float
// conversion, so the conversion is exact and its exponent and fraction are the result's.
template <bool Over>
P3FES_FAST Lanes add(__m128i a, __m128i b) {
    const __m128i magnitude = _mm_set1_epi32(0x7FFF'FFFF), fraction = _mm_set1_epi32(0x7F'FFFF),
                  hidden = _mm_set1_epi32(0x80'0000), sign_bit = _mm_set1_epi32(INT32_MIN);
    const __m128i ma = _mm_and_si128(a, magnitude), mb = _mm_and_si128(b, magnitude);
    const __m128i big = _mm_max_epu32(ma, mb), small = _mm_min_epu32(ma, mb);
    const __m128i big_exponent = _mm_srli_epi32(big, 23), shift = _mm_sub_epi32(big_exponent, _mm_srli_epi32(small, 23));
    const auto significand = [&](__m128i m) {
        return _mm_and_si128(_mm_or_si128(_mm_and_si128(m, fraction), hidden), _mm_cmpgt_epi32(m, fraction));
    };
    const __m128i larger = _mm_slli_epi32(significand(big), 1);
    const __m128i smaller = _mm_srlv_epi32(_mm_slli_epi32(significand(small), 1), shift);
    const __m128i opposite = _mm_srai_epi32(_mm_xor_si128(a, b), 31);
    const __m128i sum = _mm_add_epi32(larger, _mm_sub_epi32(_mm_xor_si128(smaller, opposite), opposite));
    const __m128i nothing = _mm_cmpeq_epi32(sum, _mm_setzero_si128());
    // 25 and 26 bit sums lose their low one or two bits.
    const __m128i high = _mm_srli_epi32(sum, 24);
    const __m128i f = _mm_castps_si128(
        _mm_cvtepi32_ps(_mm_andnot_si128(_mm_or_si128(high, _mm_srli_epi32(high, 1)), sum)));
    const __m128i e = _mm_add_epi32(_mm_sub_epi32(_mm_srli_epi32(f, 23), _mm_set1_epi32(151)), big_exponent);
    const __m128i sign = _mm_and_si128(_mm_blendv_epi8(a, b, _mm_cmpgt_epi32(mb, ma)), sign_bit);
    const __m128i fr = _mm_and_si128(f, fraction);
    const __m128i under = _mm_cmpgt_epi32(_mm_set1_epi32(1), e), over = _mm_cmpgt_epi32(e, _mm_set1_epi32(255));
    __m128i r = _mm_or_si128(sign, _mm_or_si128(_mm_slli_epi32(e, 23), fr));
    r = _mm_blendv_epi8(r, _mm_or_si128(sign, fr), under);  // an underflowing sum keeps its fraction (F-UNF)
    r = _mm_blendv_epi8(r, _mm_or_si128(sign, _mm_set1_epi32(0x7FFF'FFFF)), over);
    // Two negative zeros stay negative; every other zero sum, a cancellation too, is +0.
    r = _mm_blendv_epi8(r, _mm_and_si128(_mm_and_si128(a, b), sign_bit), nothing);
    Lanes out;
    out.bits = r;
    out.over = Over ? static_cast<unsigned>(_mm_movemask_ps(_mm_castsi128_ps(_mm_andnot_si128(nothing, over)))) : 0;
    return out;
}

// The lanes of `dest` take the new value; the others keep the old one.
template <u8 Dest>
P3FES_FAST void store(u32* out, __m128i bits) {
    if constexpr (Dest == 0xF) {
        store4(out, bits);
    } else if constexpr (Dest != 0) {
        store4(out, _mm_blend_epi32(load4(out), bits, static_cast<int>(reverse4(Dest))));
    }
}

template <Fmac Op, u8 Dest, bool WritesAcc>
P3FES_FAST void fmac(u8& acc_overflow, u32* out, const u32* acc, __m128i s, __m128i t) {
    if constexpr (Dest == 0) return;
    constexpr unsigned kLanes = reverse4(Dest);  // the selected lanes in a movemask's order
    const __m128i sign = _mm_set1_epi32(INT32_MIN);
    Lanes r;
    if constexpr (Op == Fmac::Add) {
        r = add<WritesAcc>(s, t);
    } else if constexpr (Op == Fmac::Sub) {
        r = add<WritesAcc>(s, _mm_xor_si128(t, sign));
    } else if constexpr (Op == Fmac::Mul) {
        r = mul<WritesAcc>(s, t);
    } else {
        const __m128i a = load4(acc);
        const Lanes product = mul<true>(s, t);
        // An overflowing product and a latched accumulator have rules of their own (F-MADD-STAGES).
        if (__builtin_expect(((product.over & kLanes) | (acc_overflow & Dest)) != 0, 0)) {
            store4(out, fmac_model(acc_overflow, Op, WritesAcc, load4(out), a, s, t, Dest));
            return;
        }
        r = add<WritesAcc>(a, Op == Fmac::Msub ? _mm_xor_si128(product.bits, sign) : product.bits);
    }
    store<Dest>(out, r.bits);
    if constexpr (WritesAcc) {
        // The latch follows the destination lanes' overflow; it rarely changes.
        const unsigned over = r.over & kLanes;
        if (__builtin_expect(((acc_overflow & Dest) | over) != 0, 0))
            acc_overflow = static_cast<u8>((acc_overflow & ~Dest) | (reverse4(over) & Dest));
    }
}

}  // namespace detail

// What generated code calls. `out` may be `acc` (then `WritesAcc`: the accumulator's overflow latch follows the
// result) or one of the sources. A destination of VF0 is not called at all.
template <Fmac Op, u8 Dest, bool WritesAcc>
P3FES_FAST void fmac_inline(u8& acc_overflow, u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE acc,
                            const u32* P3FES_NOESCAPE s, const u32* P3FES_NOESCAPE t) {
    detail::fmac<Op, Dest, WritesAcc>(acc_overflow, out, acc, detail::load4(s), detail::load4(t));
}

template <Fmac Op, u8 Dest, bool WritesAcc>
P3FES_FAST void fmac_scalar_inline(u8& acc_overflow, u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE acc,
                                   const u32* P3FES_NOESCAPE s, u32 t) {
    detail::fmac<Op, Dest, WritesAcc>(acc_overflow, out, acc, detail::load4(s),
                                      _mm_set1_epi32(static_cast<int>(t)));
}

}  // namespace p3fes::cpu::vu0
