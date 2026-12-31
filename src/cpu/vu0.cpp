#include "cpu/vu0.h"

#include <immintrin.h>

#include "cpu/runtime.h"
#include "cpu/vu0_fast.h"

namespace p3fes::cpu::vu0 {

namespace {

// Shared across EE threads. The measured reset delay is in aligned pairs of
// instructions. Model the straight-line, warm-cache case (K-VU-CONTROL).
struct Control {
    u32 enables = 0, breaks = 0;
    u32 clearing = 0, reset_pc = 0, thread = 0;
    s32 budget = 0;
} control;

void reset_flags(Context& c) {
    c.vu_mac = c.vu_status = c.vu_clip = 0;
    c.vu_acc_overflow = 0;
}

// MAC flag bits of lane i (x = 0 ... w = 3): the x lane takes the high bit of each nibble.
constexpr u32 zero_bit(int i) { return 0x8u >> i; }
constexpr u32 sign_bit(int i) { return 0x80u >> i; }
constexpr u32 underflow_bit(int i) { return 0x800u >> i; }
constexpr u32 overflow_bit(int i) { return 0x8000u >> i; }

// The MAC flags of one lane's result. A result that overflowed has only O (and S), one that underflowed has U
// and Z, an exact zero has Z, and S is the sign bit of what was written, a zero's included (F-VU-MAC).
u32 lane_flags(u32 value, u8 raised, int i) {
    u32 flags = (value >> 31) ? sign_bit(i) : 0;
    if (raised & ps2f::kOverflow) flags |= overflow_bit(i);
    else if (raised & ps2f::kUnderflow) flags |= underflow_bit(i) | zero_bit(i);
    else if ((value & 0x7FFF'FFFF) == 0) flags |= zero_bit(i);
    return flags;
}

// The status flag takes the OR of each MAC flag over the lanes in bits 0-3 and ORs them into the sticky bits
// 6-9. The I and D bits (4 and 5) and their sticky copies are not touched.
void update_status(Context& c, u32 mac) {
    const u32 current = ((mac & 0x000F) ? 1u : 0u) | ((mac & 0x00F0) ? 2u : 0u) | ((mac & 0x0F00) ? 4u : 0u) |
                        ((mac & 0xF000) ? 8u : 0u);
    c.vu_mac = mac;
    c.vu_status = (c.vu_status & ~0xFu) | current | (current << 6);
}

// FDIV results: I and D replace the current bits and join the sticky ones.
void set_division_flags(Context& c, u8 raised) {
    const u32 flags = ((raised & ps2f::kInvalid) ? 0x10u : 0u) | ((raised & ps2f::kDivZero) ? 0x20u : 0u);
    c.vu_status = (c.vu_status & ~0x30u) | flags | (flags << 6);
}

// Writes the lanes in `dest`; a null `out` is a destination of VF0.
void write_lanes(u32* out, const u32* result, u8 dest) {
    if (!out) return;
    for (int i = 0; i < 4; ++i)
        if (dest & (kX >> i)) out[i] = result[i];
}

void scalar_fmac(Context* flags, u8& acc_overflow, Fmac op, u32* out, const u32* acc,
                 const u32* s, const u32* t, u8 dest) {
    u32 result[4] = {};
    u32 mac = 0;
    for (int i = 0; i < 4; ++i) {
        if (!(dest & (kX >> i))) continue;
        u8 raised = 0;
        const u8 lane = kX >> i;
        const bool latched = (acc_overflow & lane) != 0;
        switch (op) {
            case Fmac::Add: result[i] = ps2f::add(s[i], t[i], raised); break;
            case Fmac::Sub: result[i] = ps2f::sub(s[i], t[i], raised); break;
            case Fmac::Mul: result[i] = ps2f::mul(s[i], t[i], raised); break;
            case Fmac::Madd: result[i] = ps2f::madd(acc[i], s[i], t[i], raised, latched); break;
            case Fmac::Msub: result[i] = ps2f::msub(acc[i], s[i], t[i], raised, latched); break;
        }
        if (out && out == acc)
            acc_overflow = (acc_overflow & ~lane) | ((raised & ps2f::kOverflow) ? lane : 0);
        if (flags) {
            mac |= lane_flags(result[i], raised, i);
            if (raised & ps2f::kProductUnderflow) flags->vu_status |= 1u << 8;
            if (raised & ps2f::kProductZero) flags->vu_status |= 1u << 6;
            if (raised & ps2f::kProductNegative) flags->vu_status |= 1u << 7;
        }
    }
    write_lanes(out, result, dest);
    if (flags) update_status(*flags, mac);
}
}  // namespace

namespace exact {
void fmac(Context& c, Fmac op, u32* out, const u32* s, const u32* t, u8 dest) {
    scalar_fmac(&c, c.vu_acc_overflow, op, out, c.vu_acc, s, t, dest);
}

void fmac_scalar(Context& c, Fmac op, u32* out, const u32* s, u32 t, u8 dest) {
    const u32 broadcast[4] = {t, t, t, t};
    exact::fmac(c, op, out, s, broadcast, dest);
}

void opmula(Context& c, const u32* s, const u32* t) {
    const u32 a[4] = {s[1], s[2], s[0], 0}, b[4] = {t[2], t[0], t[1], 0};
    exact::fmac(c, Fmac::Mul, c.vu_acc, a, b, kX | kY | kZ);
}

void opmsub(Context& c, u32* out, const u32* s, const u32* t) {
    const u32 a[4] = {s[1], s[2], s[0], 0}, b[4] = {t[2], t[0], t[1], 0};
    exact::fmac(c, Fmac::Msub, out, a, b, kX | kY | kZ);
}

}  // namespace exact

namespace {

// ---- the four lanes at once ----
// A lane's float is widened to a double (a flushed denormal is a signed zero, exponent 255 an ordinary
// exponent), the operation runs in double precision, and the exact result is truncated to a float by dropping its
// low 29 mantissa bits, with the model's saturation and flush on the exponent (fpfast.h explains why that is
// exact).

__m128i flush4(__m128i x) {
    const __m128i exponent = _mm_and_si128(x, _mm_set1_epi32(0x7F80'0000));
    const __m128i zero = _mm_cmpeq_epi32(exponent, _mm_setzero_si128());
    return _mm_blendv_epi8(x, _mm_and_si128(x, _mm_set1_epi32(static_cast<int>(0x8000'0000u))), zero);
}

// Four flushed floats as four doubles.
__m256d widen4(__m128i x) {
    const __m256i w = _mm256_cvtepu32_epi64(x);
    const __m256i sign = _mm256_slli_epi64(_mm256_and_si256(w, _mm256_set1_epi64x(0x8000'0000)), 32);
    const __m256i magnitude = _mm256_and_si256(w, _mm256_set1_epi64x(0x7FFF'FFFF));
    const __m256i zero = _mm256_cmpeq_epi64(magnitude, _mm256_setzero_si256());
    const __m256i d = _mm256_add_epi64(_mm256_slli_epi64(magnitude, 29), _mm256_set1_epi64x(896ll << 52));
    return _mm256_castsi256_pd(_mm256_or_si256(_mm256_andnot_si256(zero, d), sign));
}

struct Packed {
    __m128i bits;      // the four result floats
    __m128i overflow;  // lanes (all ones) whose result saturated
    __m128i underflow; // lanes whose result was flushed
};

// The low 32 bits of each 64-bit lane.
__m128i narrow_lanes(__m256i x) {
    return _mm256_castsi256_si128(_mm256_permutevar8x32_epi32(x, _mm256_setr_epi32(0, 2, 4, 6, 0, 2, 4, 6)));
}

Packed pack4(__m256d d, bool adder = false) {
    const __m256i b = _mm256_castpd_si256(d);
    const __m256i sign = _mm256_and_si256(_mm256_srli_epi64(b, 32), _mm256_set1_epi64x(0x8000'0000));
    const __m256i zero = _mm256_cmpeq_epi64(_mm256_slli_epi64(b, 1), _mm256_setzero_si256());
    const __m256i exponent = _mm256_sub_epi64(_mm256_and_si256(_mm256_srli_epi64(b, 52), _mm256_set1_epi64x(0x7FF)),
                                              _mm256_set1_epi64x(896));
    const __m256i mantissa = _mm256_and_si256(_mm256_srli_epi64(b, 29), _mm256_set1_epi64x(0x7F'FFFF));
    const __m256i overflow = _mm256_andnot_si256(zero, _mm256_cmpgt_epi64(exponent, _mm256_set1_epi64x(255)));
    const __m256i underflow = _mm256_andnot_si256(zero, _mm256_cmpgt_epi64(_mm256_set1_epi64x(1), exponent));
    __m256i result = _mm256_or_si256(sign, _mm256_or_si256(_mm256_slli_epi64(exponent, 23), mantissa));
    result = _mm256_blendv_epi8(result, _mm256_or_si256(sign, _mm256_set1_epi64x(ps2f::kMaxFloat)), overflow);
    result = _mm256_blendv_epi8(result, adder ? _mm256_or_si256(sign, mantissa) : sign, underflow);
    result = _mm256_blendv_epi8(result, sign, zero);
    return {narrow_lanes(result), narrow_lanes(overflow), narrow_lanes(underflow)};
}

// A discarded Booth carry can change the result only immediately above a truncation
// boundary. Evaluate those four-lane groups with the integer multiplier.
Packed mul4(__m128i a, __m128i b) {
    const __m128i low = _mm_and_si128(_mm_mullo_epi32(a, b), _mm_set1_epi32(0x7FFFFF));
    const __m128i candidate = _mm_andnot_si128(_mm_cmpeq_epi32(_mm_and_si128(b, _mm_set1_epi32(0xFFFF)),
                                                              _mm_setzero_si128()),
                                               _mm_cmpgt_epi32(_mm_set1_epi32(0x8000), low));
    if (!_mm_testz_si128(candidate, candidate)) {
        using Words = u32 __attribute__((vector_size(16)));
        const Words x = std::bit_cast<Words>(a), y = std::bit_cast<Words>(b);
        Words bits{}, over{}, under{};
        for (int i = 0; i < 4; ++i) {
            u8 flags = 0;
            bits[i] = ps2f::mul(x[i], y[i], flags);
            over[i] = flags & ps2f::kOverflow ? ~0u : 0;
            under[i] = flags & ps2f::kUnderflow ? ~0u : 0;
        }
        return {std::bit_cast<__m128i>(bits), std::bit_cast<__m128i>(over), std::bit_cast<__m128i>(under)};
    }
    return pack4(_mm256_mul_pd(widen4(a), widen4(b)));
}

Packed add4(__m128i a, __m128i b) {
    const auto exponent = [](__m128i v) { return _mm_and_si128(_mm_srli_epi32(v, 23), _mm_set1_epi32(255)); };
    const auto align = [](__m128i v, __m128i distance) {
        const __m128i lost = _mm_max_epi32(_mm_sub_epi32(distance, _mm_set1_epi32(1)), _mm_setzero_si128());
        const __m128i aligned = _mm_and_si128(v, _mm_sllv_epi32(_mm_set1_epi32(-1), lost));
        const __m128i sign = _mm_and_si128(v, _mm_set1_epi32(INT32_MIN));
        return _mm_blendv_epi8(aligned, sign, _mm_cmpgt_epi32(distance, _mm_set1_epi32(24)));
    };
    const __m128i distance = _mm_sub_epi32(exponent(a), exponent(b));
    const __m256d da = widen4(align(a, _mm_sub_epi32(_mm_setzero_si128(), distance)));
    const __m256d db = widen4(align(b, distance));
    const __m256d sum = _mm256_add_pd(da, db);
    // Cancellation is +0 under every host rounding mode. Two negative zeros retain their sign.
    const __m256d signed_zero = _mm256_and_pd(_mm256_and_pd(da, db), _mm256_set1_pd(-0.0));
    return pack4(_mm256_blendv_pd(sum, signed_zero, _mm256_cmp_pd(sum, _mm256_setzero_pd(), _CMP_EQ_OQ)), true);
}

// Bit i of a movemask is lane i, the x lane; a MAC nibble has x in its high bit.
constexpr u8 kReverse4[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};

int lanes_of(__m128i mask) { return _mm_movemask_ps(_mm_castsi128_ps(mask)); }

// The lanes of `dest` as a bit per lane (bit 0 is x).
int selected_lanes(u8 dest) { return kReverse4[dest & 15]; }

__m128i lane_mask(int lanes) {
    const __m128i bit = _mm_setr_epi32(1, 2, 4, 8);
    return _mm_cmpeq_epi32(_mm_and_si128(_mm_set1_epi32(lanes), bit), bit);
}

// The MAC flags (F-VU-MAC): O for a saturated lane, U and Z for a flushed one, Z for a zero, S from the sign.
u32 mac_flags(const Packed& r, u8 dest) {
    const int selected = selected_lanes(dest);
    const int overflow = lanes_of(r.overflow) & selected;
    const int underflow = lanes_of(r.underflow) & selected;
    const int negative = lanes_of(r.bits) & selected;
    const int zero =
        lanes_of(_mm_cmpeq_epi32(_mm_and_si128(r.bits, _mm_set1_epi32(0x7FFF'FFFF)), _mm_setzero_si128())) & selected;
    return (static_cast<u32>(kReverse4[overflow]) << 12) | (static_cast<u32>(kReverse4[underflow]) << 8) |
           (static_cast<u32>(kReverse4[negative]) << 4) | kReverse4[zero | underflow];
}

// Writes the lanes of `dest`; a null `out` is a destination of VF0.
void store_lanes(u32* out, const Packed& r, u8 dest) {
    if (!out) return;
    const __m128i old = _mm_loadu_si128(reinterpret_cast<const __m128i*>(out));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out), _mm_blendv_epi8(old, r.bits, lane_mask(selected_lanes(dest))));
}

__m128i load4(const u32* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); }

void run_fmac(Context* flags, u8& acc_overflow, Fmac op, u32* out, const u32* acc, __m128i s, __m128i t, u8 dest) {
    if (!flags && !out) return;
    const __m128i a = flush4(s), b = flush4(t), sign = _mm_set1_epi32(INT32_MIN);
    Packed result;
    if (op == Fmac::Add || op == Fmac::Sub) {
        result = add4(a, op == Fmac::Sub ? _mm_xor_si128(b, sign) : b);
    } else {
        result = mul4(a, b);
        if (op != Fmac::Mul) {
            const Packed product = result;
            result = add4(flush4(load4(acc)), op == Fmac::Msub ? _mm_xor_si128(product.bits, sign) : product.bits);
            // Exceptions in either stage have precedence and sticky rules of their own.
            __m128i exceptional = product.overflow;
            if (flags) exceptional = _mm_or_si128(exceptional, _mm_or_si128(product.underflow,
                                                    _mm_or_si128(result.overflow, result.underflow)));
            if ((acc_overflow & dest) || (lanes_of(exceptional) & selected_lanes(dest))) {
                alignas(16) u32 x[4], y[4];
                _mm_store_si128(reinterpret_cast<__m128i*>(x), s);
                _mm_store_si128(reinterpret_cast<__m128i*>(y), t);
                scalar_fmac(flags, acc_overflow, op, out, acc, x, y, dest);
                return;
            }
        }
    }
    if (out && out == acc) acc_overflow = (acc_overflow & ~dest) | (kReverse4[lanes_of(result.overflow)] & dest);
    store_lanes(out, result, dest);
    if (flags) update_status(*flags, mac_flags(result, dest));
}

}  // namespace

// ---- the multiplier's dropped carry, four lanes at once (vu0_fast.h) ----

namespace {

struct Columns4 {
    __m128i sum, carry;
};

// ps2float.cpp's compress on four lanes.
Columns4 compress4(__m128i a, __m128i b, __m128i c) {
    return {_mm_xor_si128(_mm_xor_si128(a, b), c),
            _mm_slli_epi32(_mm_or_si128(_mm_and_si128(a, b), _mm_and_si128(c, _mm_or_si128(a, b))), 1)};
}

// The word `retained` of ps2float.cpp's significand_product for four pairs: eight Booth rows of `a` chosen by the low
// 16 bits of `b`, summed in the same carry-save columns. A row's digit comes from its group of three multiplier bits
// (b[2i+1], b[2i], b[2i-1], as a number with b[2i-1] lowest): the digits in order are 0, +1, +1, +2, -2, -1, -1, 0,
// so the row is `a` shifted left by 32 (nothing), 0 or 1, complemented for the negative digits.
__m128i booth_retained(__m128i a, __m128i b) {
    const __m256i shift_of = _mm256_setr_epi32(32, 0, 0, 1, 1, 0, 0, 32);
    const __m256i negative_of = _mm256_setr_epi32(0, 0, 0, 0, -1, -1, -1, 0);
    const __m128i b2 = _mm_slli_epi32(b, 1);
    __m128i row[8], correction[8];
    const auto build = [&](auto position_constant) {
        constexpr int position = decltype(position_constant)::value;
        const __m128i group = _mm_and_si128(_mm_srli_epi32(b2, position), _mm_set1_epi32(7));
        const __m256i index = _mm256_castsi128_si256(group);
        const __m128i shift = _mm256_castsi256_si128(_mm256_permutevar8x32_epi32(shift_of, index));
        const __m128i negative = _mm256_castsi256_si128(_mm256_permutevar8x32_epi32(negative_of, index));
        row[position / 2] = _mm_slli_epi32(_mm_xor_si128(_mm_sllv_epi32(a, shift), negative), position);
        correction[position / 2] = _mm_and_si128(negative, _mm_set1_epi32(1 << position));
    };
    build(std::integral_constant<int, 0>{});
    build(std::integral_constant<int, 2>{});
    build(std::integral_constant<int, 4>{});
    build(std::integral_constant<int, 6>{});
    build(std::integral_constant<int, 8>{});
    build(std::integral_constant<int, 10>{});
    build(std::integral_constant<int, 12>{});
    build(std::integral_constant<int, 14>{});
    const auto word = [](u32 v) { return _mm_set1_epi32(static_cast<int>(v)); };
    const Columns4 low = compress4(row[1], row[2], row[3]);
    Columns4 high = compress4(_mm_and_si128(row[4], word(~0x7FFu)), _mm_and_si128(row[5], word(~0xFFFu)), row[6]);
    high.carry = _mm_or_si128(high.carry, _mm_or_si128(correction[6], _mm_and_si128(row[5], word(0x800))));
    row[7] = _mm_or_si128(row[7], _mm_add_epi32(correction[5], _mm_and_si128(row[5], word(0x400))));
    const Columns4 left = compress4(row[0], low.sum, low.carry);
    const Columns4 right = compress4(row[7], high.sum, high.carry);
    const Columns4 middle = compress4(left.carry, right.sum, right.carry);
    const Columns4 last = compress4(left.sum, middle.sum, middle.carry);
    return _mm_xor_si128(last.sum, _mm_add_epi32(last.carry, correction[7]));
}

}  // namespace

namespace detail {

__m256i significand_product4(__m128i a, __m128i b) {
    const __m256i product = _mm256_mul_epu32(_mm256_cvtepu32_epi64(a), _mm256_cvtepu32_epi64(b));
    const __m128i low = _mm_mullo_epi32(a, b);  // the product's low 32 bits
    const __m128i no_digits = _mm_cmpeq_epi32(_mm_and_si128(b, _mm_set1_epi32(0xFFFF)), _mm_setzero_si128());
    const __m128i candidate = _mm_andnot_si128(
        no_digits, _mm_cmpgt_epi32(_mm_set1_epi32(0x8000), _mm_and_si128(low, _mm_set1_epi32(0x7F'FFFF))));
    if (_mm_testz_si128(candidate, candidate)) return product;
    // A multiplicand whose low 16 bits are zero takes the carry from a table; the others from the Booth array.
    const __m128i short_a = _mm_cmpeq_epi32(_mm_and_si128(a, _mm_set1_epi32(0xFFFF)), _mm_setzero_si128());
    __m128i drop;
    if (_mm_testz_si128(candidate, _mm_andnot_si128(short_a, candidate))) {
        const __m128i b16 = _mm_and_si128(b, _mm_set1_epi32(0xFFFF));
        const __m128i words = _mm_i32gather_epi32(reinterpret_cast<const int*>(ps2f::kBoothShort.words),
                                                  _mm_srli_epi32(b16, 5), 4);
        const __m128i bit = _mm_and_si128(_mm_srlv_epi32(words, _mm_and_si128(b16, _mm_set1_epi32(31))), _mm_set1_epi32(1));
        drop = _mm_and_si128(candidate, _mm_slli_epi32(bit, 15));
    } else {
        drop = _mm_and_si128(candidate, _mm_and_si128(_mm_xor_si128(low, booth_retained(a, b)), _mm_set1_epi32(0x8000)));
    }
    return _mm256_sub_epi64(product, _mm256_cvtepu32_epi64(drop));
}

// ps2f::mul on four lanes in integer arithmetic: the significands' product with the dropped carry, its normalisation
// and the exponent range.
Lanes mul_exact(__m128i a, __m128i b) {
    const __m128i fraction = _mm_set1_epi32(0x7F'FFFF), hidden = _mm_set1_epi32(0x80'0000);
    const __m128i ea = _mm_and_si128(_mm_srli_epi32(a, 23), _mm_set1_epi32(255));
    const __m128i eb = _mm_and_si128(_mm_srli_epi32(b, 23), _mm_set1_epi32(255));
    const __m128i zero_a = _mm_cmpeq_epi32(ea, _mm_setzero_si128()), zero_b = _mm_cmpeq_epi32(eb, _mm_setzero_si128());
    const __m128i zero = _mm_or_si128(zero_a, zero_b);
    const __m128i ma = _mm_andnot_si128(zero_a, _mm_or_si128(_mm_and_si128(a, fraction), hidden));
    const __m128i mb = _mm_andnot_si128(zero_b, _mm_or_si128(_mm_and_si128(b, fraction), hidden));
    // A zero lane's product is zero (the model never multiplies it); without this its dropped carry would wrap.
    const __m256i product = _mm256_andnot_si256(_mm256_cvtepi32_epi64(zero), significand_product4(ma, mb));
    const __m256i high = _mm256_srli_epi64(product, 47);  // the product has 48 bits: 1 when its top bit is set
    const __m256i man = _mm256_srlv_epi64(product, _mm256_add_epi64(high, _mm256_set1_epi64x(23)));
    const __m256i e = _mm256_add_epi64(
        _mm256_cvtepi32_epi64(_mm_sub_epi32(_mm_add_epi32(ea, eb), _mm_set1_epi32(127))), high);
    const __m256i over = _mm256_cmpgt_epi64(e, _mm256_set1_epi64x(255));
    const __m256i under = _mm256_cmpgt_epi64(_mm256_set1_epi64x(1), e);
    __m256i v = _mm256_or_si256(_mm256_slli_epi64(e, 23), _mm256_and_si256(man, _mm256_set1_epi64x(0x7F'FFFF)));
    v = _mm256_blendv_epi8(v, _mm256_set1_epi64x(0x7FFF'FFFF), over);
    v = _mm256_andnot_si256(under, v);
    const __m128i sign = _mm_and_si128(_mm_xor_si128(a, b), _mm_set1_epi32(INT32_MIN));
    Lanes out;
    out.bits = _mm_or_si128(_mm_andnot_si128(zero, narrow_lanes(v)), sign);
    out.over = static_cast<unsigned>(_mm256_movemask_pd(_mm256_castsi256_pd(over)));
    return out;
}

__m128i fmac_model(u8& acc_overflow, Fmac op, bool writes_acc, __m128i old_out, __m128i acc, __m128i s, __m128i t,
                   u8 dest) {
    alignas(16) u32 out[4], accumulator[4], x[4], y[4];
    _mm_store_si128(reinterpret_cast<__m128i*>(out), old_out);
    _mm_store_si128(reinterpret_cast<__m128i*>(accumulator), acc);
    _mm_store_si128(reinterpret_cast<__m128i*>(x), s);
    _mm_store_si128(reinterpret_cast<__m128i*>(y), t);
    u32* target = writes_acc ? accumulator : out;  // the accumulator forms write the register they read
    scalar_fmac(nullptr, acc_overflow, op, target, accumulator, x, y, dest);
    return _mm_load_si128(reinterpret_cast<const __m128i*>(target));
}

}  // namespace detail
void fmac(u8& acc_overflow, Fmac op, u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE acc, const u32* P3FES_NOESCAPE s,
          const u32* P3FES_NOESCAPE t, u8 dest) {
    run_fmac(nullptr, acc_overflow, op, out, acc, load4(s), load4(t), dest);
}

void fmac_scalar(u8& acc_overflow, Fmac op, u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE acc, const u32* P3FES_NOESCAPE s, u32 t,
                 u8 dest) {
    run_fmac(nullptr, acc_overflow, op, out, acc, load4(s), _mm_set1_epi32(static_cast<int>(t)), dest);
}

void fmac_flags(Context& c, Fmac op, u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE acc,
                const u32* P3FES_NOESCAPE s, const u32* P3FES_NOESCAPE t, u8 dest) {
    run_fmac(&c, c.vu_acc_overflow, op, out, acc, load4(s), load4(t), dest);
}

void fmac_scalar_flags(Context& c, Fmac op, u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE acc,
                       const u32* P3FES_NOESCAPE s, u32 t, u8 dest) {
    run_fmac(&c, c.vu_acc_overflow, op, out, acc, load4(s), _mm_set1_epi32(static_cast<int>(t)), dest);
}

void fmac(Context& c, Fmac op, u32* out, const u32* s, const u32* t, u8 dest) {
    fmac_flags(c, op, out, c.vu_acc, s, t, dest);
}

void fmac_scalar(Context& c, Fmac op, u32* out, const u32* s, u32 t, u8 dest) {
    fmac_scalar_flags(c, op, out, c.vu_acc, s, t, dest);
}

void opmula(u8& acc_overflow, u32* P3FES_NOESCAPE acc, const u32* P3FES_NOESCAPE s, const u32* P3FES_NOESCAPE t) {
    const u32 a[4] = {s[1], s[2], s[0], 0}, b[4] = {t[2], t[0], t[1], 0};
    fmac(acc_overflow, Fmac::Mul, acc, acc, a, b, kX | kY | kZ);
}

void opmsub(u8& acc_overflow, u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE acc, const u32* P3FES_NOESCAPE s,
            const u32* P3FES_NOESCAPE t) {
    const u32 a[4] = {s[1], s[2], s[0], 0}, b[4] = {t[2], t[0], t[1], 0};
    fmac(acc_overflow, Fmac::Msub, out, acc, a, b, kX | kY | kZ);
}

void opmula_flags(Context& c, u32* P3FES_NOESCAPE acc, const u32* P3FES_NOESCAPE s, const u32* P3FES_NOESCAPE t) {
    const u32 a[4] = {s[1], s[2], s[0], 0}, b[4] = {t[2], t[0], t[1], 0};
    fmac_flags(c, Fmac::Mul, acc, acc, a, b, kX | kY | kZ);
}

void opmsub_flags(Context& c, u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE acc, const u32* P3FES_NOESCAPE s,
                  const u32* P3FES_NOESCAPE t) {
    const u32 a[4] = {s[1], s[2], s[0], 0}, b[4] = {t[2], t[0], t[1], 0};
    fmac_flags(c, Fmac::Msub, out, acc, a, b, kX | kY | kZ);
}

void opmula(Context& c, const u32* s, const u32* t) { opmula_flags(c, c.vu_acc, s, t); }

void opmsub(Context& c, u32* out, const u32* s, const u32* t) { opmsub_flags(c, out, c.vu_acc, s, t); }

void vmax(u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE s, const u32* P3FES_NOESCAPE t, u8 dest) {
    u32 result[4];
    for (int i = 0; i < 4; ++i) result[i] = ps2f::max(s[i], t[i]);
    write_lanes(out, result, dest);
}

void vmax_scalar(u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE s, u32 t, u8 dest) {
    const u32 broadcast[4] = {t, t, t, t};
    vmax(out, s, broadcast, dest);
}

void vmini(u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE s, const u32* P3FES_NOESCAPE t, u8 dest) {
    u32 result[4];
    for (int i = 0; i < 4; ++i) result[i] = ps2f::min(s[i], t[i]);
    write_lanes(out, result, dest);
}

void vmini_scalar(u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE s, u32 t, u8 dest) {
    const u32 broadcast[4] = {t, t, t, t};
    vmini(out, s, broadcast, dest);
}

void vabs(u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE s, u8 dest) {
    u32 result[4];
    for (int i = 0; i < 4; ++i) result[i] = s[i] & 0x7FFF'FFFF;
    write_lanes(out, result, dest);
}

void vitof(u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE s, unsigned fraction_bits, u8 dest) {
    u32 result[4];
    for (int i = 0; i < 4; ++i) {
        // The conversion is truncated, then the exponent drops by the number of fraction bits (never to 0).
        const u32 v = ps2f::from_int(s[i]);
        result[i] = (v & 0x7FFF'FFFF) ? v - (fraction_bits << 23) : v;
    }
    write_lanes(out, result, dest);
}

void vftoi(u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE s, unsigned fraction_bits, u8 dest) {
    u32 result[4];
    for (int i = 0; i < 4; ++i) result[i] = ps2f::to_int(s[i], fraction_bits);
    write_lanes(out, result, dest);
}

void vmove(u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE s, u8 dest) {
    const u32 result[4] = {s[0], s[1], s[2], s[3]};
    write_lanes(out, result, dest);
}

void vmr32(u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE s, u8 dest) {
    const u32 result[4] = {s[1], s[2], s[3], s[0]};
    write_lanes(out, result, dest);
}

void vbroadcast(u32* P3FES_NOESCAPE out, u32 value, u8 dest) {
    const u32 result[4] = {value, value, value, value};
    write_lanes(out, result, dest);
}

void vclip(Context& c, const u32* s, u32 t_w) {
    // Compare against |w| on the numeric order of flushed values.
    const u32 w = ps2f::flush(t_w) & 0x7FFF'FFFF;
    u32 bits = 0;
    for (int i = 0; i < 3; ++i) {
        const u32 v = ps2f::flush(s[i]);
        const bool neg = (v >> 31) != 0;
        const u32 mag = v & 0x7FFF'FFFF;
        if (!neg && mag > w) bits |= 1u << (2 * i);  // +x, +y, +z
        if (neg && mag > w) bits |= 2u << (2 * i);   // -x, -y, -z
    }
    c.vu_clip = ((c.vu_clip << 6) | bits) & 0xFF'FFFF;
}

u32 vdiv_value(u32 fs, u32 ft) {
    u8 raised = 0;
    return fastf::div(fs, ft, raised);
}

u32 vdiv_flags(Context& c, u32 fs, u32 ft) {
    u8 raised = 0;
    const u32 q = fastf::div(fs, ft, raised);
    set_division_flags(c, raised);
    return q;
}

u32 vsqrt_value(u32 ft) {
    u8 raised = 0;
    return ps2f::sqrt(ft, raised);
}

u32 vsqrt_flags(Context& c, u32 ft) {
    u8 raised = 0;
    const u32 q = ps2f::sqrt(ft, raised);
    set_division_flags(c, raised & ps2f::kInvalid);
    return q;
}

u32 vrsqrt_value(u32 fs, u32 ft) {
    u8 raised = 0;
    return ps2f::rsqrt(fs, ft, raised);
}

u32 vrsqrt_flags(Context& c, u32 fs, u32 ft) {
    u8 raised = 0;
    const u32 q = ps2f::rsqrt(fs, ft, raised);
    set_division_flags(c, raised);
    return q;
}

void vdiv(Context& c, u32 fs, u32 ft) { c.vu_q = vdiv_flags(c, fs, ft); }
void vsqrt(Context& c, u32 ft) { c.vu_q = vsqrt_flags(c, ft); }
void vrsqrt(Context& c, u32 fs, u32 ft) { c.vu_q = vrsqrt_flags(c, fs, ft); }

void reset_control() { control = {}; }

void reset_units(Context& c, bool include_vu0) {
    // A native reset has completed when the library call returns.
    control.clearing = 0;
    control.enables &= 0xC;
    control.breaks &= 0x8;
    if (include_vu0) {
        reset_control();
        reset_flags(c);
    }
}

u32 cfc2(const Context& c, unsigned reg, u32 pc) {
    switch (reg) {
        case 16: return c.vu_status;
        case 17: return c.vu_mac;
        case 18: return c.vu_clip;
        case 19: return fpu::fcr31::kRevision;
        case 20: return c.vu_r;
        case 21: return c.vu_i;
        case 22: return c.vu_q;
        case 23: return 0;
        case 24: case 28:
            if (control.clearing && (control.thread != c.thread_id || control.budget != c.budget ||
                                     pc <= control.reset_pc || (pc >> 3) - (control.reset_pc >> 3) >= 3))
                control.clearing = 0;
            return control.enables | control.clearing;
        case 25: case 29: return control.breaks;
        case 26: case 30: return 0; // no microprogram advances TPC here
        case 27: case 31: return c.vu_cmsar0;
        default:
            if (reg < 16) return c.vi[reg];
            stop(StopReason::UnsupportedInstruction, pc, 0, reg, "cfc2");
    }
}

void ctc2(Context& c, unsigned reg, u32 value, u32 pc) {
    switch (reg) {
        case 16: c.vu_status = (c.vu_status & 0x3F) | (value & 0xFC0); break;
        case 17: case 19: case 23: break;  // read-only
        case 18: c.vu_clip = value & 0xFF'FFFF; break;
        case 20: c.vu_r = value & 0x7F'FFFF; break;
        case 21: c.vu_i = value; break;
        case 22: c.vu_q = value; break;
        case 27: c.vu_cmsar0 = value & 0xFFFF; break;
        case 25: case 26: case 29: case 30: break;  // VPU_STAT and TPC
        case 24: case 28: {
            require_full_tick(pc);
            // In each byte, bit 0 requests a break, bit 1 resets that unit and
            // bits 2 and 3 are the debug enables. Reset wins over a break.
            const u32 reset = ((value & 2) ? 0xC : 0) | ((value & 0x200) ? 0xC00 : 0);
            if (value & 2) reset_flags(c);
            control.breaks = (control.breaks | ((value & 0x101) << 3)) & ~reset;
            control.enables = value & 0xC0C & ~reset;
            control.clearing = value & reset;
            control.reset_pc = pc;
            control.thread = c.thread_id;
            control.budget = c.budget;
            break;
        }
        default:
            if (reg == 0) break;  // VI0 reads as zero
            if (reg < 16) {
                c.vi[reg] = static_cast<u16>(value);
                break;
            }
            stop(StopReason::UnsupportedInstruction, pc, 0, reg, "ctc2");
    }
}

}  // namespace p3fes::cpu::vu0
