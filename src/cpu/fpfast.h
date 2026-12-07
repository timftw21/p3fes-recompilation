#pragma once
// The float operations generated code calls: the exact model's results (ps2float.h) computed with host double
// arithmetic and bit operations, without touching MXCSR (the runtime and the bindings share the thread, so the
// host's rounding and flush modes stay what they are).
//
// Why doubles give the model's bits:
//  - A float widens to a double exactly. A denormal input is read as a signed zero and exponent 255 as an
//    ordinary exponent by building the double's bits by hand (cvtss2sd would make a NaN or an infinity).
//  - A float product has at most 48 significant bits, so the double product is exact.
//  - A float sum whose operands' exponents differ by at most 24 has at most 49 significant bits, so the double
//    sum is exact; when the exponents differ by 25 or more the model drops the smaller operand (F-ADD-ALIGN), so
//    the result is the larger one.
//  - The exact double result is truncated toward zero to a float by dropping its low 29 mantissa bits, then
//    saturated or flushed on the exponent: that is the model's round-toward-zero, overflow and underflow.
//  - A double quotient is rounded to nearest, so it could land on a float boundary F that the true quotient q is
//    below, and truncating it would give F instead of the float under it. It cannot. Write F = M * 2^k and
//    q = A / B * 2^s with 24-bit integers M, A and B; q is within a factor of two of F, so s - k is 22 or more
//    and B * M - A * 2^(s-k) is a positive integer. Then F - q >= 2^k / B > F * 2^-48, much more than the double's
//    rounding error of at most F * 2^-53, so the double quotient stays below F (`cpu --model` measures it on
//    quotients next to every boundary it generates).
//  - sqrt of a float in double cannot cross a float boundary unless it is exactly on it (the squares of two
//    distinct floats differ by at least 2^(2e) at granularity 2^(2e-4)), so it needs no correction either.
//  - RSQRT keeps the model: nothing reached by the game uses it.

#include <immintrin.h>

#include <bit>

#include "cpu/ps2float.h"

#define P3FES_FAST inline __attribute__((always_inline))

namespace p3fes::cpu::fastf {

// The double with the value of a float; see the header comment.
P3FES_FAST double widen(u32 f) {
    const u64 sign = static_cast<u64>(f & 0x8000'0000u) << 32;
    const u32 magnitude = f & 0x7FFF'FFFFu;
    if ((magnitude >> 23) == 0) return std::bit_cast<double>(sign);
    return std::bit_cast<double>(sign | ((static_cast<u64>(magnitude) << 29) + (u64{896} << 52)));
}

// An exact (or already truncated) double as the model's float: truncate, then saturate or flush.
P3FES_FAST u32 narrow(double d, u8& raised) {
    const u64 bits = std::bit_cast<u64>(d);
    const u32 sign = static_cast<u32>(bits >> 32) & 0x8000'0000u;
    if ((bits << 1) == 0) return sign;
    const s32 exponent = static_cast<s32>((bits >> 52) & 0x7FF) - 896;
    if (exponent >= 255) {
        raised |= ps2f::kOverflow;
        return sign | ps2f::kMaxFloat;
    }
    if (exponent <= 0) {
        raised |= ps2f::kUnderflow;
        return sign;
    }
    return sign | (static_cast<u32>(exponent) << 23) | static_cast<u32>((bits >> 29) & 0x7F'FFFF);
}

P3FES_FAST u32 add(u32 a, u32 b, u8& raised) {
    const u32 ea = (a >> 23) & 0xFF, eb = (b >> 23) & 0xFF;
    if (ea && eb && (ea > eb ? ea - eb : eb - ea) >= 25) return narrow(widen(ea > eb ? a : b), raised);
    return narrow(widen(a) + widen(b), raised);
}

P3FES_FAST u32 sub(u32 a, u32 b, u8& raised) { return add(a, b ^ ps2f::kSignBit, raised); }

P3FES_FAST u32 mul(u32 a, u32 b, u8& raised) { return narrow(widen(a) * widen(b), raised); }

P3FES_FAST u32 madd(u32 acc, u32 a, u32 b, u8& raised) {
    u8 product_flags = 0;
    return add(acc, mul(a, b, product_flags), raised);
}

P3FES_FAST u32 msub(u32 acc, u32 a, u32 b, u8& raised) {
    u8 product_flags = 0;
    return sub(acc, mul(a, b, product_flags), raised);
}

P3FES_FAST u32 div(u32 a, u32 b, u8& raised) {
    const bool negative = ((a ^ b) & ps2f::kSignBit) != 0;
    const u32 sign = negative ? ps2f::kSignBit : 0;
    if (((b >> 23) & 0xFF) == 0) {  // a zero divisor
        raised |= ((a >> 23) & 0xFF) == 0 ? ps2f::kInvalid : ps2f::kDivZero;
        return sign | ps2f::kMaxFloat;
    }
    if (((a >> 23) & 0xFF) == 0) return sign;
    return narrow(widen(a) / widen(b), raised);
}

P3FES_FAST u32 sqrt(u32 x, u8& raised) {
    if (((x >> 23) & 0xFF) == 0) return 0;
    if (x >> 31) raised |= ps2f::kInvalid;
    const double root = _mm_cvtsd_f64(_mm_sqrt_sd(_mm_setzero_pd(), _mm_set_sd(widen(x & 0x7FFF'FFFFu))));
    return narrow(root, raised);
}

}  // namespace p3fes::cpu::fastf

namespace p3fes::cpu::fpu {

namespace detail {
constexpr u32 kCauseOU = fcr31::O | fcr31::U;
constexpr u32 kCauseID = fcr31::I | fcr31::D;

// Clears the cause bits the operation owns, then sets what it raised together with the sticky copies.
P3FES_FAST void update(u32& status, u32 cleared, u8 raised) {
    status &= ~cleared;
    if (raised & ps2f::kOverflow) status |= fcr31::O | fcr31::SO;
    if (raised & ps2f::kUnderflow) status |= fcr31::U | fcr31::SU;
    if (raised & ps2f::kInvalid) status |= fcr31::I | fcr31::SI;
    if (raised & ps2f::kDivZero) status |= fcr31::D | fcr31::SD;
}
}  // namespace detail

// The COP1 operations generated code calls, with the semantics of fpu::exact (ps2float.h).
P3FES_FAST u32 add_s(u32 fs, u32 ft, u32& status) {
    u8 raised = 0;
    const u32 r = fastf::add(fs, ft, raised);
    detail::update(status, detail::kCauseOU, raised);
    return r;
}
P3FES_FAST u32 sub_s(u32 fs, u32 ft, u32& status) {
    u8 raised = 0;
    const u32 r = fastf::sub(fs, ft, raised);
    detail::update(status, detail::kCauseOU, raised);
    return r;
}
P3FES_FAST u32 mul_s(u32 fs, u32 ft, u32& status) {
    u8 raised = 0;
    const u32 r = fastf::mul(fs, ft, raised);
    detail::update(status, detail::kCauseOU, raised);
    return r;
}
P3FES_FAST u32 div_s(u32 fs, u32 ft, u32& status) {
    u8 raised = 0;
    const u32 r = fastf::div(fs, ft, raised);
    detail::update(status, detail::kCauseOU | detail::kCauseID, raised);
    return r;
}
P3FES_FAST u32 sqrt_s(u32 ft, u32& status) {
    u8 raised = 0;
    const u32 r = fastf::sqrt(ft, raised);
    detail::update(status, detail::kCauseID, raised);
    return r;
}
P3FES_FAST u32 rsqrt_s(u32 fs, u32 ft, u32& status) {
    u8 raised = 0;
    const u32 r = ps2f::rsqrt(fs, ft, raised);
    detail::update(status, detail::kCauseOU | detail::kCauseID, raised);
    return r;
}
P3FES_FAST u32 madd_s(u32 acc, u32 fs, u32 ft, u32& status) {
    u8 raised = 0;
    const u32 r = fastf::madd(acc, fs, ft, raised);
    detail::update(status, detail::kCauseOU, raised);
    return r;
}
P3FES_FAST u32 msub_s(u32 acc, u32 fs, u32 ft, u32& status) {
    u8 raised = 0;
    const u32 r = fastf::msub(acc, fs, ft, raised);
    detail::update(status, detail::kCauseOU, raised);
    return r;
}
P3FES_FAST u32 abs_s(u32 fs, u32& status) {
    detail::update(status, detail::kCauseOU, 0);
    return fs & ~ps2f::kSignBit;
}
P3FES_FAST u32 neg_s(u32 fs, u32& status) {
    detail::update(status, detail::kCauseOU, 0);
    return fs ^ ps2f::kSignBit;
}
P3FES_FAST u32 max_s(u32 fs, u32 ft, u32& status) {
    detail::update(status, detail::kCauseOU, 0);
    return ps2f::max(fs, ft);
}
P3FES_FAST u32 min_s(u32 fs, u32 ft, u32& status) {
    detail::update(status, detail::kCauseOU, 0);
    return ps2f::min(fs, ft);
}

// The same operations without FCR31's cause and sticky bits, for code that nothing reads them (flags.h): the value
// is the one above, and the flags the compiler sees are never used.
P3FES_FAST u32 add_v(u32 fs, u32 ft) {
    u8 raised = 0;
    return fastf::add(fs, ft, raised);
}
P3FES_FAST u32 sub_v(u32 fs, u32 ft) {
    u8 raised = 0;
    return fastf::sub(fs, ft, raised);
}
P3FES_FAST u32 mul_v(u32 fs, u32 ft) {
    u8 raised = 0;
    return fastf::mul(fs, ft, raised);
}
P3FES_FAST u32 div_v(u32 fs, u32 ft) {
    u8 raised = 0;
    return fastf::div(fs, ft, raised);
}
P3FES_FAST u32 sqrt_v(u32 ft) {
    u8 raised = 0;
    return fastf::sqrt(ft, raised);
}
P3FES_FAST u32 rsqrt_v(u32 fs, u32 ft) {
    u8 raised = 0;
    return ps2f::rsqrt(fs, ft, raised);
}
P3FES_FAST u32 madd_v(u32 acc, u32 fs, u32 ft) {
    u8 raised = 0;
    return fastf::madd(acc, fs, ft, raised);
}
P3FES_FAST u32 msub_v(u32 acc, u32 fs, u32 ft) {
    u8 raised = 0;
    return fastf::msub(acc, fs, ft, raised);
}
P3FES_FAST u32 abs_v(u32 fs) { return fs & ~ps2f::kSignBit; }
P3FES_FAST u32 neg_v(u32 fs) { return fs ^ ps2f::kSignBit; }
P3FES_FAST u32 max_v(u32 fs, u32 ft) { return ps2f::max(fs, ft); }
P3FES_FAST u32 min_v(u32 fs, u32 ft) { return ps2f::min(fs, ft); }

}  // namespace p3fes::cpu::fpu
