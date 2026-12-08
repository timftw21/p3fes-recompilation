#include "cpu/ps2float.h"
#include "cpu/fpfast.h"

#include <bit>

namespace p3fes::cpu::ps2f {

namespace {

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
    if (exp > 255) {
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

// Carry-save form. Each bit column emits its parity and a carry to the next column.
struct Columns {
    u32 sum, carry;
};
Columns compress(u32 a, u32 b, u32 c) {
    return {a ^ b ^ c, ((a & b) | (b & c) | (a & c)) << 1};
}

}  // namespace

// The multiplier drops the carry across column 15 in its radix-four Booth array.
// Only the bottom eight multiplier digits can affect that column. Higher columns
// and the final normalization are identical to an ordinary unsigned product.
u64 significand_product(u32 a, u32 b) {
    const u64 product = static_cast<u64>(a) * b;
    if ((product & 0x7FFFFF) >= 0x8000 || !(b & 0xFFFF)) return product;
    u32 row[8], correction[8];
    for (unsigned i = 0; i < 8; ++i) {
        const unsigned position = 2 * i;
        const unsigned group = ((b << 1) >> position) & 7;
        // Booth digits in order are 0, +1, +1, +2, -2, -1, -1, 0.
        const int digit = static_cast<int>(group & 1) + static_cast<int>((group >> 1) & 1)
                          - static_cast<int>((group >> 2) * 2);
        const u32 magnitude = a * static_cast<u32>(digit < 0 ? -digit : digit);
        row[i] = (digit < 0 ? ~magnitude : magnitude) << position;
        correction[i] = digit < 0 ? 1u << position : 0;
    }
    const Columns low = compress(row[1], row[2], row[3]);
    Columns high = compress(row[4] & ~0x7FFu, row[5] & ~0xFFFu, row[6]);
    high.carry |= correction[6] | (row[5] & 0x800);
    row[7] |= correction[5] + (row[5] & 0x400);
    const Columns left = compress(row[0], low.sum, low.carry);
    const Columns right = compress(row[7], high.sum, high.carry);
    const Columns middle = compress(left.carry, right.sum, right.carry);
    const Columns last = compress(left.sum, middle.sum, middle.carry);
    const u32 retained = last.sum ^ (last.carry + correction[7]);
    return product - ((product ^ retained) & 0x8000);
}

BoothShortTable::BoothShortTable() : words{} {
    // A multiplier with no digits (low 16 bits zero) drops nothing.
    for (u32 b = 1; b < 0x10000; ++b)
        if (significand_product(0x80'0000, b) != static_cast<u64>(0x80'0000) * b) words[b >> 5] |= 1u << (b & 31);
}
const BoothShortTable kBoothShort;

namespace {

// The FDIV unit emits 25 signed radix-two digits. The trial digit sees the high
// remainder columns and the OR of the low columns, before carry propagation.
// This last-digit decision differs from both IEEE rounding and exact truncation.
int advance_remainder(Columns& rem, u32 term, int digit) {
    const u32 addend = digit > 0 ? ~term : digit < 0 ? term : 0;
    const Columns next = compress(rem.sum, rem.carry + (digit > 0), addend);
    const Columns select = digit ? next : rem;
    const s32 estimate = static_cast<s32>(((select.sum & 0xFF000000) + select.carry) |
                                          (select.sum & 0x00FFFFFF));
    rem = {next.sum << 1, next.carry << 1};
    return estimate >= (1 << 23) ? 1 : estimate < -(1 << 24) ? -1 : 0;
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
    const u32 larger = x.man << 1;
    const u32 smaller = (y.man << 1) >> shift;  // one alignment guard bit
    const u32 sum = x.neg == y.neg ? larger + smaller : larger - smaller;
    if (!sum) return 0;
    const int p = msb(sum);
    const u32 man = top24(sum, p);
    const int exp = x.exp + p - 24;
    if (exp <= 0) {
        raised |= kUnderflow;
        return sign_of(x.neg) | (man & 0x7FFFFF);  // readable residue, zero on arithmetic input
    }
    return finish(x.neg, exp, man, raised);
}

u32 sub(u32 a, u32 b, u8& raised) { return add(a, b ^ kSignBit, raised); }

u32 mul(u32 a, u32 b, u8& raised) {
    const Num x = unpack(a), y = unpack(b);
    const bool neg = x.neg != y.neg;
    if (x.man == 0 || y.man == 0) return sign_of(neg);
    const u64 product = significand_product(x.man, y.man);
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
    Columns rem{x.man << 2, 0};
    u32 q = 0;
    int digit = 1;
    for (int i = 0; i < 25; ++i) {
        q = (q << 1) + static_cast<u32>(digit);
        digit = advance_remainder(rem, y.man << 2, digit);
    }
    const bool high = q >= 0x1000000;
    return finish(neg, x.exp - y.exp + 126 + high, high ? q >> 1 : q, raised);
}

u32 sqrt(u32 v, u8& raised) {
    const Num x = unpack(v);
    if (x.neg) raised |= kInvalid;
    if (!x.man) return 0;
    Columns rem{x.man << (x.exp & 1 ? 1 : 2), 0};
    u32 root = 0;
    int digit = 1;
    for (u32 place = 1u << 24; place; place >>= 1) {
        const u32 change = static_cast<u32>(digit) * place;
        const u32 trial = root + change;
        root += change * 2;
        digit = advance_remainder(rem, trial, digit);
    }
    return finish(false, (x.exp + 127) / 2, root >> 2, raised);
}

u32 rsqrt(u32 a, u32 b, u8& raised) {
    const u32 root = sqrt(b, raised);
    return div(a, root, raised);
}

u32 accumulate(u32 acc, bool acc_overflow, u32 product, u8 product_flags, bool subtract, u8& raised) {
    const u32 magnitude = product & ~kSignBit;
    const bool negative_product = (product & kSignBit) != 0;
    if (subtract) product ^= kSignBit;
    if (product_flags & kUnderflow) raised |= kProductUnderflow;
    u32 result;
    if (product_flags & kOverflow || acc_overflow) {
        raised |= kOverflow;
        result = product_flags & kOverflow ? product : acc;
    } else {
        result = add(acc, product, raised);
    }
    if (acc_overflow || (!(product_flags & kOverflow) && (raised & (kOverflow | kUnderflow)))) {
        if (!magnitude) raised |= kProductZero;
        if (negative_product) raised |= kProductNegative;
    }
    return result;
}

u32 madd(u32 acc, u32 a, u32 b, u8& raised, bool acc_overflow) {
    u8 flags = 0;
    const u32 product = mul(a, b, flags);
    return accumulate(acc, acc_overflow, product, flags, false, raised);
}

u32 msub(u32 acc, u32 a, u32 b, u8& raised, bool acc_overflow) {
    u8 flags = 0;
    const u32 product = mul(a, b, flags);
    return accumulate(acc, acc_overflow, product, flags, true, raised);
}

}  // namespace p3fes::cpu::ps2f

namespace p3fes::cpu::fastf {

u32 mul_candidate(u32 a, u32 b, u8& raised) {
    if (a & 0xFFFF) return ps2f::mul(a, b, raised);
    // Both exponents are not zero. The product and its normalisation are ps2f::mul's, with the carry from the table.
    u64 product = static_cast<u64>((a & 0x7F'FFFF) | 0x80'0000) * ((b & 0x7F'FFFF) | 0x80'0000);
    if (ps2f::booth_short_drops(b & 0xFFFF)) product -= 0x8000;
    const u32 high = static_cast<u32>(product >> 47);
    const s32 exponent = static_cast<s32>(((a >> 23) & 0xFF) + ((b >> 23) & 0xFF)) - 127 + static_cast<s32>(high);
    const u32 sign = (a ^ b) & ps2f::kSignBit;
    if (exponent > 255) {
        raised |= ps2f::kOverflow;
        return sign | ps2f::kMaxFloat;
    }
    if (exponent <= 0) {
        raised |= ps2f::kUnderflow;
        return sign;
    }
    return sign | (static_cast<u32>(exponent) << 23) | (static_cast<u32>(product >> (23 + high)) & 0x7F'FFFF);
}

}  // namespace p3fes::cpu::fastf

namespace p3fes::cpu::fpu::exact {

namespace {

constexpr u32 kCauseOU = fcr31::O | fcr31::U;
constexpr u32 kCauseID = fcr31::I | fcr31::D;

// Clears the cause bits the operation owns, then sets what it raised together with the sticky copies.
void update(u32& status, u32 cleared, u8 raised) {
    status &= ~cleared;
    if (raised & ps2f::kProductUnderflow) status |= fcr31::SU;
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
    update(status, kCauseID, raised & (ps2f::kInvalid | ps2f::kDivZero));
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
    update(status, kCauseID, raised & (ps2f::kInvalid | ps2f::kDivZero));
    return r;
}

u32 madd_s(u32 acc, u32 fs, u32 ft, u32& status, bool acc_overflow) {
    u8 raised = 0;
    const u32 r = ps2f::madd(acc, fs, ft, raised, acc_overflow);
    update(status, kCauseOU, raised);
    return r;
}

u32 msub_s(u32 acc, u32 fs, u32 ft, u32& status, bool acc_overflow) {
    u8 raised = 0;
    const u32 r = ps2f::msub(acc, fs, ft, raised, acc_overflow);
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
