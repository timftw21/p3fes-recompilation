#include "cpu/ps2float.h"

#include <bit>

namespace p3fes::cpu::ps2f {

namespace {

using u128 = unsigned __int128;

// A float split into its parts. `man` includes the hidden bit; it is 0 for a zero (exponent field 0, whatever
// the fraction holds), and then `exp` is 0 too.
struct Num {
    bool neg;
    int exp;
    u32 man;
};

Num unpack(u32 v) {
    const int exp = static_cast<int>((v >> 23) & 0xFF);
    return {(v >> 31) != 0, exp, exp == 0 ? 0u : ((v & 0x7F'FFFF) | 0x80'0000)};
}

u32 sign_of(bool neg) { return neg ? kSignBit : 0; }

// Packs a normalised result (man has bit 23 set) with a biased exponent that may be out of range.
u32 finish(bool neg, int exp, u32 man, u8& raised) {
    if (exp >= 255) {
        raised |= kOverflow;
        return sign_of(neg) | kMaxFloat;
    }
    if (exp <= 0) {
        raised |= kUnderflow;
        return sign_of(neg);
    }
    return sign_of(neg) | static_cast<u32>(exp) << 23 | (man & 0x7F'FFFF);
}

int msb(u64 v) { return 63 - std::countl_zero(v); }

// The top 24 bits of v, truncated; v has its most significant bit at index p.
u32 top24(u64 v, int p) { return static_cast<u32>(p >= 23 ? v >> (p - 23) : v << (23 - p)); }

// floor(sqrt(n)).
u64 isqrt(u128 n) {
    u128 root = 0, bit = u128{1} << 126;
    while (bit > n) bit >>= 2;
    while (bit) {
        if (n >= root + bit) {
            n -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
        bit >>= 2;
    }
    return static_cast<u64>(root);
}

// floor(n / d) by binary long division: clang-cl would call a compiler-rt routine for 128-bit division.
u128 divide(u128 n, u64 d) {
    u128 quotient = 0, rest = 0;
    for (int i = 127; i >= 0; --i) {
        rest = (rest << 1) | ((n >> i) & 1);
        quotient <<= 1;
        if (rest >= d) {
            rest -= d;
            quotient |= 1;
        }
    }
    return quotient;
}

}  // namespace

u32 add(u32 a, u32 b, u8& raised) {
    Num x = unpack(a), y = unpack(b);
    if (x.man == 0 && y.man == 0) return sign_of(x.neg && y.neg);
    // Order by magnitude, so x is the larger. A zero has exponent 0 and sorts last.
    if (y.exp > x.exp || (y.exp == x.exp && y.man > x.man)) std::swap(x, y);
    if (y.man == 0) return finish(x.neg, x.exp, x.man, raised);
    // A smaller operand 25 or more binades below the larger one does not take part (F-ADD-ALIGN).
    const int shift = x.exp - y.exp;
    if (shift >= 25) return finish(x.neg, x.exp, x.man, raised);
    // 26 extra bits hold every bit of the shifted operand, so the sum is exact; it is truncated below.
    const u64 larger = static_cast<u64>(x.man) << 26;
    const u64 smaller = (static_cast<u64>(y.man) << 26) >> shift;
    const u64 sum = x.neg == y.neg ? larger + smaller : larger - smaller;
    if (sum == 0) return 0;  // exact cancellation gives +0
    const int p = msb(sum);
    return finish(x.neg, x.exp + p - 49, top24(sum, p), raised);
}

u32 sub(u32 a, u32 b, u8& raised) { return add(a, b ^ kSignBit, raised); }

u32 mul(u32 a, u32 b, u8& raised) {
    const Num x = unpack(a), y = unpack(b);
    const bool neg = x.neg != y.neg;
    if (x.man == 0 || y.man == 0) return sign_of(neg);
    const u64 product = static_cast<u64>(x.man) * y.man;  // 2^46 <= product < 2^48
    int exp = x.exp + y.exp - 127;
    u32 man;
    if (product >> 47) {
        man = static_cast<u32>(product >> 24);
        exp += 1;
    } else {
        man = static_cast<u32>(product >> 23);
    }
    return finish(neg, exp, man, raised);
}

u32 div(u32 a, u32 b, u8& raised) {
    const Num x = unpack(a), y = unpack(b);
    const bool neg = x.neg != y.neg;
    if (y.man == 0) {
        raised |= x.man == 0 ? kInvalid : kDivZero;
        return sign_of(neg) | kMaxFloat;
    }
    if (x.man == 0) return sign_of(neg);
    const u64 q = (static_cast<u64>(x.man) << 30) / y.man;  // 2^29 < q < 2^31
    int exp = x.exp - y.exp + 127;
    u32 man;
    if (q >> 30) {
        man = static_cast<u32>(q >> 7);
    } else {
        man = static_cast<u32>(q >> 6);
        exp -= 1;
    }
    return finish(neg, exp, man, raised);
}

u32 sqrt(u32 v, u8& raised) {
    const Num x = unpack(v);
    if (x.man == 0) return 0;
    if (x.neg) raised |= kInvalid;
    // |v| = man * 2^u with u even, so the root is sqrt(man) * 2^(u/2).
    u64 man = x.man;
    int u = x.exp - 150;
    if (u & 1) {
        man <<= 1;
        u -= 1;
    }
    constexpr int kScale = 20;
    const u64 root = isqrt(u128{man} << (2 * kScale));  // floor(sqrt(man) * 2^kScale)
    const int p = msb(root);
    return finish(false, p + u / 2 - kScale + 127, top24(root, p), raised);
}

u32 rsqrt(u32 a, u32 b, u8& raised) {
    const Num x = unpack(a), y = unpack(b);
    if (y.man == 0) {
        raised |= x.man == 0 ? kInvalid : kDivZero;
        return sign_of(x.neg) | kMaxFloat;
    }
    if (y.neg) raised |= kInvalid;
    if (x.man == 0) return sign_of(x.neg);
    // a / sqrt(mb * 2^u) with u even: floor(ma * 2^kScale / sqrt(mb)) = isqrt(floor(ma^2 * 2^(2 kScale) / mb)).
    u64 mb = y.man;
    int u = y.exp - 150;
    if (u & 1) {
        mb <<= 1;
        u -= 1;
    }
    constexpr int kScale = 30;
    const u128 numerator = (u128{x.man} * x.man) << (2 * kScale);
    const u64 q = isqrt(divide(numerator, mb));
    const int p = msb(q);
    return finish(x.neg, p + (x.exp - 150) - kScale - u / 2 + 127, top24(q, p), raised);
}

// The product is rounded to a float before the add; its own flags are not reported (F-MADD-STAGES).
u32 madd(u32 acc, u32 a, u32 b, u8& raised) {
    u8 product_flags = 0;
    return add(acc, mul(a, b, product_flags), raised);
}

u32 msub(u32 acc, u32 a, u32 b, u8& raised) {
    u8 product_flags = 0;
    return sub(acc, mul(a, b, product_flags), raised);
}

}  // namespace p3fes::cpu::ps2f

namespace p3fes::cpu::fpu::exact {

namespace {

constexpr u32 kCauseOU = fcr31::O | fcr31::U;
constexpr u32 kCauseID = fcr31::I | fcr31::D;

// Clears the cause bits the operation owns, then sets what it raised together with the sticky copies.
void update(u32& status, u32 cleared, u8 raised) {
    status &= ~cleared;
    if (raised & ps2f::kOverflow) status |= fcr31::O | fcr31::SO;
    if (raised & ps2f::kUnderflow) status |= fcr31::U | fcr31::SU;
    if (raised & ps2f::kInvalid) status |= fcr31::I | fcr31::SI;
    if (raised & ps2f::kDivZero) status |= fcr31::D | fcr31::SD;
}

}  // namespace

u32 add_s(u32 fs, u32 ft, u32& status) {
    u8 raised = 0;
    const u32 r = ps2f::add(fs, ft, raised);
    update(status, kCauseOU, raised);
    return r;
}

u32 sub_s(u32 fs, u32 ft, u32& status) {
    u8 raised = 0;
    const u32 r = ps2f::sub(fs, ft, raised);
    update(status, kCauseOU, raised);
    return r;
}

u32 mul_s(u32 fs, u32 ft, u32& status) {
    u8 raised = 0;
    const u32 r = ps2f::mul(fs, ft, raised);
    update(status, kCauseOU, raised);
    return r;
}

u32 div_s(u32 fs, u32 ft, u32& status) {
    u8 raised = 0;
    const u32 r = ps2f::div(fs, ft, raised);
    update(status, kCauseOU | kCauseID, raised);
    return r;
}

u32 sqrt_s(u32 ft, u32& status) {
    u8 raised = 0;
    const u32 r = ps2f::sqrt(ft, raised);
    update(status, kCauseID, raised);
    return r;
}

u32 rsqrt_s(u32 fs, u32 ft, u32& status) {
    u8 raised = 0;
    const u32 r = ps2f::rsqrt(fs, ft, raised);
    update(status, kCauseOU | kCauseID, raised);
    return r;
}

u32 madd_s(u32 acc, u32 fs, u32 ft, u32& status) {
    u8 raised = 0;
    const u32 r = ps2f::madd(acc, fs, ft, raised);
    update(status, kCauseOU, raised);
    return r;
}

u32 msub_s(u32 acc, u32 fs, u32 ft, u32& status) {
    u8 raised = 0;
    const u32 r = ps2f::msub(acc, fs, ft, raised);
    update(status, kCauseOU, raised);
    return r;
}

u32 abs_s(u32 fs, u32& status) {
    update(status, kCauseOU, 0);
    return fs & ~ps2f::kSignBit;
}

u32 neg_s(u32 fs, u32& status) {
    update(status, kCauseOU, 0);
    return fs ^ ps2f::kSignBit;
}

u32 max_s(u32 fs, u32 ft, u32& status) {
    update(status, kCauseOU, 0);
    return ps2f::max(fs, ft);
}

u32 min_s(u32 fs, u32 ft, u32& status) {
    update(status, kCauseOU, 0);
    return ps2f::min(fs, ft);
}

}  // namespace p3fes::cpu::fpu::exact
