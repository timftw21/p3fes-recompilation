#pragma once
// The float operations generated code calls. Keep the significands in integer registers through alignment,
// arithmetic and truncation. DIV, SQRT and RSQRT use the FDIV recurrence in ps2float.cpp.

#include <immintrin.h>

#include "cpu/ps2float.h"

#define P3FES_FAST inline __attribute__((always_inline))

namespace p3fes::cpu::fastf {

// An exact (or already truncated) double as the model's float: truncate, then saturate or flush.
P3FES_FAST u32 narrow(double d, u8& raised) {
    const u64 bits = __builtin_bit_cast(u64, d);
    const u32 sign = static_cast<u32>(bits >> 32) & 0x8000'0000u;
    if ((bits << 1) == 0) return sign;
    const s32 exponent = static_cast<s32>((bits >> 52) & 0x7FF) - 896;
    if (exponent > 255) {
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
    const bool swap = (a << 1) < (b << 1);
    const u32 big = swap ? b : a, smaller = swap ? a : b;
    const u32 e = (big >> 23) & 255, low = (smaller >> 23) & 255;
    if (!low) return e ? big : (a & b & ps2f::kSignBit);
    // Shift with one guard bit. A gap of 25 or more removes the smaller operand entirely.
    const u32 distance = e - low;
    if (distance >= 25) return big;
    const u32 x = ((big & 0x7FFFFF) | 0x800000) << 1;
    const u32 y = (((smaller & 0x7FFFFF) | 0x800000) << 1) >> distance;
    const u32 sum = ((a ^ b) >> 31) ? x - y : x + y;
    if (!sum) return 0;
    // Bit 24 means no exponent change. Shift the leading bit to bit 31, then drop it and truncate.
    const u32 shift = static_cast<u32>(__builtin_clz(sum));
    const s32 exponent = static_cast<s32>(e + 7) - static_cast<s32>(shift);
    const u32 sign = big & ps2f::kSignBit;
    const u32 fraction = ((sum << shift) >> 8) & 0x7FFFFF;
    if (__builtin_expect(exponent <= 0, 0)) {
        raised |= ps2f::kUnderflow;
        return sign | fraction;
    }
    if (__builtin_expect(exponent > 255, 0)) {
        raised |= ps2f::kOverflow;
        return sign | ps2f::kMaxFloat;
    }
    return sign | (static_cast<u32>(exponent) << 23) | fraction;
}

P3FES_FAST u32 sub(u32 a, u32 b, u8& raised) { return add(a, b ^ ps2f::kSignBit, raised); }

P3FES_FAST u32 mul(u32 a, u32 b, u8& raised) {
    const u32 sign = (a ^ b) & ps2f::kSignBit;
    const u32 ea = (a >> 23) & 255, eb = (b >> 23) & 255;
    if (!ea || !eb) return sign;
    u64 product = u64{(a & 0x7FFFFF) | 0x800000} * ((b & 0x7FFFFF) | 0x800000);
    if ((product & 0x7FFFFF) < 0x8000 && (b & 0xFFFF)) {
        // Only a carry out of column 15 can affect the retained bits. Short operands have it tabulated.
        if (a & 0xFFFF) return ps2f::mul(a, b, raised);
        if (ps2f::booth_short_drops(b & 0xFFFF)) product -= 0x8000;
    }
    const u32 high = static_cast<u32>(product >> 47);
    const s32 exponent = static_cast<s32>(ea + eb + high) - 127;
    if (__builtin_expect(exponent <= 0, 0)) {
        raised |= ps2f::kUnderflow;
        return sign;
    }
    if (__builtin_expect(exponent > 255, 0)) {
        raised |= ps2f::kOverflow;
        return sign | ps2f::kMaxFloat;
    }
    return sign | (static_cast<u32>(exponent) << 23) | (static_cast<u32>(product >> (23 + high)) & 0x7FFFFF);
}

template <bool Subtract>
P3FES_FAST u32 accumulate(u32 acc, u32 a, u32 b, u8& raised, bool acc_overflow) {
    u8 flags = 0;
    const u32 product = mul(a, b, flags) ^ (Subtract ? ps2f::kSignBit : 0);
    if (flags & ps2f::kUnderflow) raised |= ps2f::kProductUnderflow;
    if (flags & ps2f::kOverflow || acc_overflow) {
        raised |= ps2f::kOverflow;
        return flags & ps2f::kOverflow ? product : acc;
    }
    return add(acc, product, raised);
}
P3FES_FAST u32 madd(u32 acc, u32 a, u32 b, u8& raised, bool acc_overflow = false) {
    return accumulate<false>(acc, a, b, raised, acc_overflow);
}
P3FES_FAST u32 msub(u32 acc, u32 a, u32 b, u8& raised, bool acc_overflow = false) {
    return accumulate<true>(acc, a, b, raised, acc_overflow);
}

P3FES_API u32 div(u32 a, u32 b, u8& raised);
using ps2f::sqrt;

}  // namespace p3fes::cpu::fastf

namespace p3fes::cpu::fpu {

namespace detail {
constexpr u32 kCauseOU = fcr31::O | fcr31::U;
constexpr u32 kCauseID = fcr31::I | fcr31::D;

// Clears the cause bits the operation owns, then sets what it raised together with the sticky copies.
P3FES_FAST void update(u32& status, u32 cleared, u8 raised) {
    status &= ~cleared;
    if (raised & ps2f::kProductUnderflow) status |= fcr31::SU;
    if (raised & ps2f::kOverflow) status |= fcr31::O | fcr31::SO;
    if (raised & ps2f::kUnderflow) status |= fcr31::U | fcr31::SU;
    if (raised & ps2f::kInvalid) status |= fcr31::I | fcr31::SI;
    if (raised & ps2f::kDivZero) status |= fcr31::D | fcr31::SD;
}
}  // namespace detail

// Let the optimiser choose where to expand the larger scalar operations.
// Accumulator overflow is architectural input to the next multiply-add, even when FCR31 is unread.
template <auto Operation, bool WriteAcc, class... Operands>
inline u32 acc_op(u8& overflow, u32* status, Operands... operands) {
    u8 raised = 0;
    u32 value;
    if constexpr (sizeof...(operands) == 3) value = Operation(operands..., raised, overflow != 0);
    else value = Operation(operands..., raised);
    if constexpr (WriteAcc) overflow = (raised & ps2f::kOverflow) != 0;
    if (status) detail::update(*status, detail::kCauseOU, raised);
    return value;
}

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
    detail::update(status, detail::kCauseID, raised & (ps2f::kInvalid | ps2f::kDivZero));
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
    detail::update(status, detail::kCauseID, raised & (ps2f::kInvalid | ps2f::kDivZero));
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
inline u32 add_v(u32 fs, u32 ft) {
    u8 raised = 0;
    return fastf::add(fs, ft, raised);
}
inline u32 sub_v(u32 fs, u32 ft) {
    u8 raised = 0;
    return fastf::sub(fs, ft, raised);
}
inline u32 mul_v(u32 fs, u32 ft) {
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
