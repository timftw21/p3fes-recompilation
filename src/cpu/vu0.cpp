#include "cpu/vu0.h"

#include <immintrin.h>

#include "cpu/stop.h"

namespace p3fes::cpu::vu0 {

namespace {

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

}  // namespace

namespace exact {

void fmac(Context& c, Fmac op, u32* out, const u32* s, const u32* t, u8 dest) {
    u32 result[4] = {};
    u32 mac = 0;
    for (int i = 0; i < 4; ++i) {
        if (!(dest & (kX >> i))) continue;
        u8 raised = 0;
        switch (op) {
            case Fmac::Add: result[i] = ps2f::add(s[i], t[i], raised); break;
            case Fmac::Sub: result[i] = ps2f::sub(s[i], t[i], raised); break;
            case Fmac::Mul: result[i] = ps2f::mul(s[i], t[i], raised); break;
            case Fmac::Madd: result[i] = ps2f::madd(c.vu_acc[i], s[i], t[i], raised); break;
            case Fmac::Msub: result[i] = ps2f::msub(c.vu_acc[i], s[i], t[i], raised); break;
        }
        mac |= lane_flags(result[i], raised, i);
    }
    write_lanes(out, result, dest);
    update_status(c, mac);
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

Packed pack4(__m256d d) {
    const __m256i b = _mm256_castpd_si256(d);
    const __m256i sign = _mm256_and_si256(_mm256_srli_epi64(b, 32), _mm256_set1_epi64x(0x8000'0000));
    const __m256i zero = _mm256_cmpeq_epi64(_mm256_slli_epi64(b, 1), _mm256_setzero_si256());
    const __m256i exponent = _mm256_sub_epi64(_mm256_and_si256(_mm256_srli_epi64(b, 52), _mm256_set1_epi64x(0x7FF)),
                                              _mm256_set1_epi64x(896));
    const __m256i mantissa = _mm256_and_si256(_mm256_srli_epi64(b, 29), _mm256_set1_epi64x(0x7F'FFFF));
    const __m256i overflow = _mm256_andnot_si256(zero, _mm256_cmpgt_epi64(exponent, _mm256_set1_epi64x(254)));
    const __m256i underflow = _mm256_andnot_si256(zero, _mm256_cmpgt_epi64(_mm256_set1_epi64x(1), exponent));
    __m256i result = _mm256_or_si256(sign, _mm256_or_si256(_mm256_slli_epi64(exponent, 23), mantissa));
    result = _mm256_blendv_epi8(result, _mm256_or_si256(sign, _mm256_set1_epi64x(0x7F7F'FFFF)), overflow);
    result = _mm256_blendv_epi8(result, sign, _mm256_or_si256(underflow, zero));
    return {narrow_lanes(result), narrow_lanes(overflow), narrow_lanes(underflow)};
}

Packed mul4(__m128i a, __m128i b) { return pack4(_mm256_mul_pd(widen4(a), widen4(b))); }

// a + b on flushed floats, with the model's rule for exponents 25 or more apart (F-ADD-ALIGN).
Packed add4(__m128i a, __m128i b) {
    const __m128i ea = _mm_and_si128(_mm_srli_epi32(a, 23), _mm_set1_epi32(0xFF));
    const __m128i eb = _mm_and_si128(_mm_srli_epi32(b, 23), _mm_set1_epi32(0xFF));
    const __m128i both = _mm_andnot_si128(_mm_or_si128(_mm_cmpeq_epi32(ea, _mm_setzero_si128()),
                                                       _mm_cmpeq_epi32(eb, _mm_setzero_si128())),
                                          _mm_set1_epi32(-1));
    const __m128i far = _mm_and_si128(both, _mm_cmpgt_epi32(_mm_abs_epi32(_mm_sub_epi32(ea, eb)), _mm_set1_epi32(24)));
    const __m256d da = widen4(a), db = widen4(b);
    const __m256d larger =
        _mm256_blendv_pd(db, da, _mm256_castsi256_pd(_mm256_cvtepi32_epi64(_mm_cmpgt_epi32(ea, eb))));
    const __m256d sum = _mm256_add_pd(da, db);
    return pack4(_mm256_blendv_pd(sum, larger, _mm256_castsi256_pd(_mm256_cvtepi32_epi64(far))));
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

// The four results of an FMAC operation. `acc` is read by MADD and MSUB only.
Packed fmac_result(Fmac op, const u32* acc, __m128i s, __m128i t) {
    s = flush4(s);
    t = flush4(t);
    const __m128i sign = _mm_set1_epi32(static_cast<int>(0x8000'0000u));
    switch (op) {
        case Fmac::Add: return add4(s, t);
        case Fmac::Sub: return add4(s, _mm_xor_si128(t, sign));
        case Fmac::Mul: return mul4(s, t);
        case Fmac::Madd: return add4(flush4(_mm_loadu_si128(reinterpret_cast<const __m128i*>(acc))), mul4(s, t).bits);
        case Fmac::Msub:
            return add4(flush4(_mm_loadu_si128(reinterpret_cast<const __m128i*>(acc))),
                        _mm_xor_si128(mul4(s, t).bits, sign));
    }
    return {};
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
           (static_cast<u32>(kReverse4[negative]) << 4) | kReverse4[zero];
}

// Writes the lanes of `dest`; a null `out` is a destination of VF0.
void store_lanes(u32* out, const Packed& r, u8 dest) {
    if (!out) return;
    const __m128i old = _mm_loadu_si128(reinterpret_cast<const __m128i*>(out));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out), _mm_blendv_epi8(old, r.bits, lane_mask(selected_lanes(dest))));
}

__m128i load4(const u32* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); }

void fmac_value_lanes(Fmac op, u32* out, const u32* acc, __m128i s, __m128i t, u8 dest) {
    if (out) store_lanes(out, fmac_result(op, acc, s, t), dest);
}

void fmac_flags_lanes(Context& c, Fmac op, u32* out, const u32* acc, __m128i s, __m128i t, u8 dest) {
    const Packed r = fmac_result(op, acc, s, t);
    const u32 mac = mac_flags(r, dest);
    store_lanes(out, r, dest);
    update_status(c, mac);
}

}  // namespace

void fmac(Fmac op, u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE acc, const u32* P3FES_NOESCAPE s,
          const u32* P3FES_NOESCAPE t, u8 dest) {
    fmac_value_lanes(op, out, acc, load4(s), load4(t), dest);
}

void fmac_scalar(Fmac op, u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE acc, const u32* P3FES_NOESCAPE s, u32 t,
                 u8 dest) {
    fmac_value_lanes(op, out, acc, load4(s), _mm_set1_epi32(static_cast<int>(t)), dest);
}

void fmac_flags(Context& c, Fmac op, u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE acc,
                const u32* P3FES_NOESCAPE s, const u32* P3FES_NOESCAPE t, u8 dest) {
    fmac_flags_lanes(c, op, out, acc, load4(s), load4(t), dest);
}

void fmac_scalar_flags(Context& c, Fmac op, u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE acc,
                       const u32* P3FES_NOESCAPE s, u32 t, u8 dest) {
    fmac_flags_lanes(c, op, out, acc, load4(s), _mm_set1_epi32(static_cast<int>(t)), dest);
}

void fmac(Context& c, Fmac op, u32* out, const u32* s, const u32* t, u8 dest) {
    fmac_flags(c, op, out, c.vu_acc, s, t, dest);
}

void fmac_scalar(Context& c, Fmac op, u32* out, const u32* s, u32 t, u8 dest) {
    fmac_scalar_flags(c, op, out, c.vu_acc, s, t, dest);
}

void opmula(u32* P3FES_NOESCAPE acc, const u32* P3FES_NOESCAPE s, const u32* P3FES_NOESCAPE t) {
    const u32 a[4] = {s[1], s[2], s[0], 0}, b[4] = {t[2], t[0], t[1], 0};
    fmac(Fmac::Mul, acc, acc, a, b, kX | kY | kZ);
}

void opmsub(u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE acc, const u32* P3FES_NOESCAPE s,
            const u32* P3FES_NOESCAPE t) {
    const u32 a[4] = {s[1], s[2], s[0], 0}, b[4] = {t[2], t[0], t[1], 0};
    fmac(Fmac::Msub, out, acc, a, b, kX | kY | kZ);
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
    return ps2f::div(fs, ft, raised);
}

u32 vdiv_flags(Context& c, u32 fs, u32 ft) {
    u8 raised = 0;
    const u32 q = ps2f::div(fs, ft, raised);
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

u32 cfc2(const Context& c, unsigned reg, u32 pc) {
    switch (reg) {
        case 16: return c.vu_status;
        case 17: return c.vu_mac;
        case 18: return c.vu_clip;
        case 20: return c.vu_r;
        case 21: return c.vu_i;
        case 22: return c.vu_q;
        case 27: return c.vu_cmsar0;
        // FBRST (28) and VPU_STAT (29): no microprogram ever runs on VU0 (macro mode only) or on VU1 (replaced by native
        // drawing), so neither unit is busy and there is nothing to break or reset; both read 0. UNVERIFIED
        // (knowledge/kernel_semantics.md K-VU-CONTROL).
        case 28:
        case 29: return 0;
        default:
            if (reg < 16) return c.vi[reg];
            stop(StopReason::UnsupportedInstruction, pc, 0, reg, "cfc2");
    }
}

void ctc2(Context& c, unsigned reg, u32 value, u32 pc) {
    switch (reg) {
        case 16: c.vu_status = value & 0xFFF; break;
        case 17: c.vu_mac = value & 0xFFFF; break;
        case 18: c.vu_clip = value & 0xFF'FFFF; break;
        case 20: c.vu_r = 0x3F80'0000 | (value & 0x7F'FFFF); break;  // a float in [1, 2)
        case 21: c.vu_i = value; break;
        case 22: c.vu_q = value; break;
        case 27: c.vu_cmsar0 = value & 0xFFFF; break;
        case 28: break;  // FBRST: force break and reset of units that never run a microprogram (K-VU-CONTROL)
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
