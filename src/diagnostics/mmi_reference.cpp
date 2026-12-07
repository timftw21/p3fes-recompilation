// cpu --mmi (DESIGN.txt section 6): a second implementation of every MMI instruction, written lane by lane from
// the instruction definitions (EE Core Instruction Set Manual, as recalled; knowledge/fp_semantics.md rule
// F-MMI-REST), compared with what the generator emits for the same words. It shares no code with guest.h's
// vector helpers: a quadword is sixteen bytes read and written by lane.

#include <algorithm>
#include <print>
#include <set>

#include "cpu/arena.h"
#include "cpu/fault.h"
#include "cpu/guest.h"
#include "diagnostics/cpu_check.h"
#include "recompiler/r5900.h"

#if P3FES_HAVE_TESTS
#include "tests.h"
#endif

using namespace p3fes::cpu;

namespace p3fes {

#if P3FES_HAVE_TESTS

namespace {

using ee::Op;

struct Q {
    u8 b[16]{};
};

// Lane `i` of `bits` bits (8, 16, 32 or 64), little-endian.
u64 get(const Q& q, int bits, int i) {
    u64 v = 0;
    for (int k = bits / 8 - 1; k >= 0; --k) v = v << 8 | q.b[i * bits / 8 + k];
    return v;
}
void put(Q& q, int bits, int i, u64 v) {
    for (int k = 0; k < bits / 8; ++k) q.b[i * bits / 8 + k] = static_cast<u8>(v >> (8 * k));
}
s64 sget(const Q& q, int bits, int i) {
    const u64 v = get(q, bits, i);
    const u64 sign = u64{1} << (bits - 1);
    return static_cast<s64>((v ^ sign) - sign);
}
u64 mask(int bits) { return bits == 64 ? ~0ull : (u64{1} << bits) - 1; }
s64 clamp_signed(s64 v, int bits) {
    const s64 hi = (s64{1} << (bits - 1)) - 1, lo = -hi - 1;
    return v > hi ? hi : v < lo ? lo : v;
}
u64 sign_extend32(u64 v) { return static_cast<u64>(static_cast<s64>(static_cast<s32>(static_cast<u32>(v)))); }

struct Inputs {
    Q rs, rt, hi, lo, rd;  // rd is the register's old value, for instructions that write only part of it
    u32 sa_field = 0;      // the instruction's sa field
    u32 sa_register = 0;   // the SA register, in bytes
};

struct Result {
    Q rd, hi, lo;
    bool writes_rd = false;
    int rd_bits = 128;  // how much of rd is written: 128, or 64 (the low doubleword only)
};

// Division by zero and INT_MIN / -1: F-INT-DIV.
void divide_signed(s64 a, s64 b, s64& q, s64& r) {
    if (b == 0) { q = a >= 0 ? -1 : 1; r = a; return; }
    if (a == INT32_MIN && b == -1) { q = INT32_MIN; r = 0; return; }
    q = a / b;
    r = a % b;
}

std::optional<Result> reference(Op op, const Inputs& in) {
    Result out;
    out.rd = in.rd;
    out.hi = in.hi;
    out.lo = in.lo;
    const Q &rs = in.rs, &rt = in.rt;
    const auto lanes = [&](int bits, auto&& f) {
        out.writes_rd = true;
        for (int i = 0; i < 128 / bits; ++i) put(out.rd, bits, i, f(i) & mask(bits));
    };
    const auto parallel = [&](int bits, auto&& f) {
        lanes(bits, [&](int i) { return f(get(rs, bits, i), get(rt, bits, i), sget(rs, bits, i), sget(rt, bits, i)); });
    };
    switch (op) {
        case Op::PADDW: parallel(32, [](u64 a, u64 b, s64, s64) { return a + b; }); break;
        case Op::PADDH: parallel(16, [](u64 a, u64 b, s64, s64) { return a + b; }); break;
        case Op::PADDB: parallel(8, [](u64 a, u64 b, s64, s64) { return a + b; }); break;
        case Op::PSUBW: parallel(32, [](u64 a, u64 b, s64, s64) { return a - b; }); break;
        case Op::PSUBH: parallel(16, [](u64 a, u64 b, s64, s64) { return a - b; }); break;
        case Op::PSUBB: parallel(8, [](u64 a, u64 b, s64, s64) { return a - b; }); break;
        case Op::PCGTW: parallel(32, [](u64, u64, s64 a, s64 b) { return a > b ? ~0ull : 0ull; }); break;
        case Op::PCGTH: parallel(16, [](u64, u64, s64 a, s64 b) { return a > b ? ~0ull : 0ull; }); break;
        case Op::PCGTB: parallel(8, [](u64, u64, s64 a, s64 b) { return a > b ? ~0ull : 0ull; }); break;
        case Op::PCEQW: parallel(32, [](u64 a, u64 b, s64, s64) { return a == b ? ~0ull : 0ull; }); break;
        case Op::PCEQH: parallel(16, [](u64 a, u64 b, s64, s64) { return a == b ? ~0ull : 0ull; }); break;
        case Op::PCEQB: parallel(8, [](u64 a, u64 b, s64, s64) { return a == b ? ~0ull : 0ull; }); break;
        case Op::PMAXW: parallel(32, [](u64, u64, s64 a, s64 b) { return static_cast<u64>(a > b ? a : b); }); break;
        case Op::PMAXH: parallel(16, [](u64, u64, s64 a, s64 b) { return static_cast<u64>(a > b ? a : b); }); break;
        case Op::PMINW: parallel(32, [](u64, u64, s64 a, s64 b) { return static_cast<u64>(a < b ? a : b); }); break;
        case Op::PMINH: parallel(16, [](u64, u64, s64 a, s64 b) { return static_cast<u64>(a < b ? a : b); }); break;
        case Op::PADDSW:
            parallel(32, [](u64, u64, s64 a, s64 b) { return static_cast<u64>(clamp_signed(a + b, 32)); });
            break;
        case Op::PADDSH:
            parallel(16, [](u64, u64, s64 a, s64 b) { return static_cast<u64>(clamp_signed(a + b, 16)); });
            break;
        case Op::PADDSB:
            parallel(8, [](u64, u64, s64 a, s64 b) { return static_cast<u64>(clamp_signed(a + b, 8)); });
            break;
        case Op::PSUBSW:
            parallel(32, [](u64, u64, s64 a, s64 b) { return static_cast<u64>(clamp_signed(a - b, 32)); });
            break;
        case Op::PSUBSH:
            parallel(16, [](u64, u64, s64 a, s64 b) { return static_cast<u64>(clamp_signed(a - b, 16)); });
            break;
        case Op::PSUBSB:
            parallel(8, [](u64, u64, s64 a, s64 b) { return static_cast<u64>(clamp_signed(a - b, 8)); });
            break;
        case Op::PADDUW:
            parallel(32, [](u64 a, u64 b, s64, s64) { return std::min<u64>(a + b, 0xFFFF'FFFFull); });
            break;
        case Op::PADDUH: parallel(16, [](u64 a, u64 b, s64, s64) { return std::min<u64>(a + b, 0xFFFFull); }); break;
        case Op::PADDUB: parallel(8, [](u64 a, u64 b, s64, s64) { return std::min<u64>(a + b, 0xFFull); }); break;
        case Op::PSUBUW: case Op::PSUBUH: case Op::PSUBUB: {
            const int bits = op == Op::PSUBUW ? 32 : op == Op::PSUBUH ? 16 : 8;
            parallel(bits, [](u64 a, u64 b, s64, s64) { return a > b ? a - b : 0ull; });
            break;
        }
        case Op::PABSW:
            lanes(32, [&](int i) {
                const s64 v = sget(rt, 32, i);
                return static_cast<u64>(v == INT32_MIN ? INT32_MAX : v < 0 ? -v : v);
            });
            break;
        case Op::PABSH:
            lanes(16, [&](int i) {
                const s64 v = sget(rt, 16, i);
                return static_cast<u64>(v == -32768 ? 32767 : v < 0 ? -v : v);
            });
            break;
        case Op::PADSBH:
            lanes(16, [&](int i) { return i < 4 ? get(rs, 16, i) - get(rt, 16, i) : get(rs, 16, i) + get(rt, 16, i); });
            break;
        case Op::PEXTLW: lanes(32, [&](int i) { return i % 2 == 0 ? get(rt, 32, i / 2) : get(rs, 32, i / 2); }); break;
        case Op::PEXTUW:
            lanes(32, [&](int i) { return i % 2 == 0 ? get(rt, 32, 2 + i / 2) : get(rs, 32, 2 + i / 2); });
            break;
        case Op::PEXTLH: lanes(16, [&](int i) { return i % 2 == 0 ? get(rt, 16, i / 2) : get(rs, 16, i / 2); }); break;
        case Op::PEXTUH:
            lanes(16, [&](int i) { return i % 2 == 0 ? get(rt, 16, 4 + i / 2) : get(rs, 16, 4 + i / 2); });
            break;
        case Op::PEXTLB: lanes(8, [&](int i) { return i % 2 == 0 ? get(rt, 8, i / 2) : get(rs, 8, i / 2); }); break;
        case Op::PEXTUB:
            lanes(8, [&](int i) { return i % 2 == 0 ? get(rt, 8, 8 + i / 2) : get(rs, 8, 8 + i / 2); });
            break;
        case Op::PPACW: lanes(32, [&](int i) { return i < 2 ? get(rt, 32, 2 * i) : get(rs, 32, 2 * (i - 2)); }); break;
        case Op::PPACH: lanes(16, [&](int i) { return i < 4 ? get(rt, 16, 2 * i) : get(rs, 16, 2 * (i - 4)); }); break;
        case Op::PPACB: lanes(8, [&](int i) { return i < 8 ? get(rt, 8, 2 * i) : get(rs, 8, 2 * (i - 8)); }); break;
        case Op::PINTH:
            lanes(16, [&](int i) { return i % 2 == 0 ? get(rt, 16, i / 2) : get(rs, 16, 4 + i / 2); });
            break;
        case Op::PINTEH: lanes(16, [&](int i) { return i % 2 == 0 ? get(rt, 16, i) : get(rs, 16, i - 1); }); break;
        case Op::PCPYLD: lanes(64, [&](int i) { return i == 0 ? get(rt, 64, 0) : get(rs, 64, 0); }); break;
        case Op::PCPYUD: lanes(64, [&](int i) { return i == 0 ? get(rs, 64, 1) : get(rt, 64, 1); }); break;
        case Op::PEXEH:
            lanes(16, [&](int i) {
                static constexpr int from[4] = {2, 1, 0, 3};
                return get(rt, 16, i / 4 * 4 + from[i % 4]);
            });
            break;
        case Op::PREVH: lanes(16, [&](int i) { return get(rt, 16, i / 4 * 4 + 3 - i % 4); }); break;
        case Op::PEXCH:
            lanes(16, [&](int i) {
                static constexpr int from[4] = {0, 2, 1, 3};
                return get(rt, 16, i / 4 * 4 + from[i % 4]);
            });
            break;
        case Op::PEXEW:
            lanes(32, [&](int i) {
                static constexpr int from[4] = {2, 1, 0, 3};
                return get(rt, 32, from[i]);
            });
            break;
        case Op::PEXCW:
            lanes(32, [&](int i) {
                static constexpr int from[4] = {0, 2, 1, 3};
                return get(rt, 32, from[i]);
            });
            break;
        case Op::PROT3W:
            lanes(32, [&](int i) {
                static constexpr int from[4] = {1, 2, 0, 3};
                return get(rt, 32, from[i]);
            });
            break;
        case Op::PCPYH: lanes(16, [&](int i) { return get(rt, 16, i < 4 ? 0 : 4); }); break;
        case Op::PAND: lanes(8, [&](int i) { return get(rs, 8, i) & get(rt, 8, i); }); break;
        case Op::POR: lanes(8, [&](int i) { return get(rs, 8, i) | get(rt, 8, i); }); break;
        case Op::PXOR: lanes(8, [&](int i) { return get(rs, 8, i) ^ get(rt, 8, i); }); break;
        case Op::PNOR: lanes(8, [&](int i) { return ~(get(rs, 8, i) | get(rt, 8, i)); }); break;
        case Op::PSLLH: lanes(16, [&](int i) { return get(rt, 16, i) << (in.sa_field & 15); }); break;
        case Op::PSRLH: lanes(16, [&](int i) { return get(rt, 16, i) >> (in.sa_field & 15); }); break;
        case Op::PSRAH:
            lanes(16, [&](int i) { return static_cast<u64>(sget(rt, 16, i) >> (in.sa_field & 15)); });
            break;
        case Op::PSLLW: lanes(32, [&](int i) { return get(rt, 32, i) << (in.sa_field & 31); }); break;
        case Op::PSRLW: lanes(32, [&](int i) { return get(rt, 32, i) >> (in.sa_field & 31); }); break;
        case Op::PSRAW:
            lanes(32, [&](int i) { return static_cast<u64>(sget(rt, 32, i) >> (in.sa_field & 31)); });
            break;
        case Op::PSLLVW:
            lanes(64, [&](int i) { return sign_extend32(get(rt, 32, 2 * i) << (get(rs, 32, 2 * i) & 31)); });
            break;
        case Op::PSRLVW:
            lanes(64, [&](int i) { return sign_extend32(get(rt, 32, 2 * i) >> (get(rs, 32, 2 * i) & 31)); });
            break;
        case Op::PSRAVW:
            lanes(64, [&](int i) {
                return sign_extend32(static_cast<u64>(sget(rt, 32, 2 * i) >> (get(rs, 32, 2 * i) & 31)));
            });
            break;
        case Op::PEXT5:
            lanes(32, [&](int i) {
                const u64 x = get(rt, 32, i);
                return (x & 0x1F) << 3 | (x >> 5 & 0x1F) << 11 | (x >> 10 & 0x1F) << 19 | (x >> 15 & 1) << 31;
            });
            break;
        case Op::PPAC5:
            lanes(32, [&](int i) {
                const u64 x = get(rt, 32, i);
                return (x >> 3 & 0x1F) | (x >> 11 & 0x1F) << 5 | (x >> 19 & 0x1F) << 10 | (x >> 31 & 1) << 15;
            });
            break;
        case Op::QFSRV: {
            out.writes_rd = true;
            const u32 shift = (in.sa_register & 15) * 8;
            Q result;
            for (u32 j = 0; j < 128; ++j) {
                const u32 k = shift + j;
                const Q& src = k < 128 ? rt : rs;
                const u32 bit = (src.b[(k % 128) / 8] >> (k % 8)) & 1;
                result.b[j / 8] |= static_cast<u8>(bit << (j % 8));
            }
            out.rd = result;
            break;
        }
        case Op::PLZCW:
            out.writes_rd = true;
            out.rd_bits = 64;
            for (int i = 0; i < 2; ++i) {
                const u64 x = get(rs, 32, i);
                const u64 sign = x >> 31;
                u64 n = 0;
                for (int bit = 30; bit >= 0 && ((x >> bit) & 1) == sign; --bit) ++n;
                put(out.rd, 32, i, n);
            }
            break;
        case Op::PMFHI: out.writes_rd = true; out.rd = in.hi; break;
        case Op::PMFLO: out.writes_rd = true; out.rd = in.lo; break;
        case Op::PMTHI: out.hi = rs; break;
        case Op::PMTLO: out.lo = rs; break;
        case Op::PMFHL_LW: case Op::PMFHL_UW: {
            const int base = op == Op::PMFHL_LW ? 0 : 1;
            out.writes_rd = true;
            for (int k = 0; k < 2; ++k) {
                put(out.rd, 32, 2 * k, get(in.lo, 32, 2 * k + base));
                put(out.rd, 32, 2 * k + 1, get(in.hi, 32, 2 * k + base));
            }
            break;
        }
        case Op::PMFHL_SLW:
            out.writes_rd = true;
            for (int k = 0; k < 2; ++k) {
                const s64 v = static_cast<s64>(get(in.hi, 32, 2 * k) << 32 | get(in.lo, 32, 2 * k));
                put(out.rd, 64, k, static_cast<u64>(v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : v));
            }
            break;
        case Op::PMFHL_LH:
            out.writes_rd = true;
            for (int g = 0; g < 2; ++g) {
                put(out.rd, 16, 4 * g, get(in.lo, 16, 4 * g));
                put(out.rd, 16, 4 * g + 1, get(in.lo, 16, 4 * g + 2));
                put(out.rd, 16, 4 * g + 2, get(in.hi, 16, 4 * g));
                put(out.rd, 16, 4 * g + 3, get(in.hi, 16, 4 * g + 2));
            }
            break;
        case Op::PMFHL_SH:
            out.writes_rd = true;
            for (int g = 0; g < 2; ++g) {
                const s64 words[4] = {sget(in.lo, 32, 2 * g), sget(in.lo, 32, 2 * g + 1), sget(in.hi, 32, 2 * g),
                                      sget(in.hi, 32, 2 * g + 1)};
                for (int k = 0; k < 4; ++k) put(out.rd, 16, 4 * g + k, static_cast<u64>(clamp_signed(words[k], 16)));
            }
            break;
        case Op::PMTHL_LW:
            put(out.lo, 32, 0, get(rs, 32, 0));
            put(out.hi, 32, 0, get(rs, 32, 1));
            put(out.lo, 32, 2, get(rs, 32, 2));
            put(out.hi, 32, 2, get(rs, 32, 3));
            break;
        case Op::PMULTW: case Op::PMULTUW: case Op::PMADDW: case Op::PMADDUW: case Op::PMSUBW: {
            const bool is_signed = op == Op::PMULTW || op == Op::PMADDW || op == Op::PMSUBW;
            out.writes_rd = true;
            for (int k = 0; k < 2; ++k) {
                const u64 acc = get(in.hi, 32, 2 * k) << 32 | get(in.lo, 32, 2 * k);
                const u64 product = is_signed ? static_cast<u64>(sget(rs, 32, 2 * k) * sget(rt, 32, 2 * k))
                                              : get(rs, 32, 2 * k) * get(rt, 32, 2 * k);
                const u64 r = (op == Op::PMULTW || op == Op::PMULTUW) ? product
                              : op == Op::PMSUBW                      ? acc - product
                                                                      : acc + product;
                put(out.rd, 64, k, r);
                put(out.lo, 64, k, sign_extend32(r));
                put(out.hi, 64, k, sign_extend32(r >> 32));
            }
            break;
        }
        case Op::PMULTH: case Op::PMADDH: case Op::PMSUBH: {
            out.writes_rd = true;
            // The products go to the words LO0, LO1, HI0, HI1, LO2, LO3, HI2, HI3.
            for (int i = 0; i < 8; ++i) {
                const u64 product = static_cast<u64>(sget(rs, 16, i) * sget(rt, 16, i));
                Q& target = (i % 4 < 2) ? out.lo : out.hi;
                const int word = (i / 4) * 2 + i % 2;
                const u64 old = get(target, 32, word);
                put(target, 32, word, op == Op::PMULTH ? product : op == Op::PMADDH ? old + product : old - product);
            }
            put(out.rd, 32, 0, get(out.lo, 32, 0));
            put(out.rd, 32, 1, get(out.hi, 32, 0));
            put(out.rd, 32, 2, get(out.lo, 32, 2));
            put(out.rd, 32, 3, get(out.hi, 32, 2));
            break;
        }
        case Op::PHMADH: case Op::PHMSBH: {
            out.writes_rd = true;
            for (int g = 0; g < 2; ++g) {
                u64 p[4];
                for (int j = 0; j < 4; ++j) p[j] = static_cast<u64>(sget(rs, 16, 4 * g + j) * sget(rt, 16, 4 * g + j));
                put(out.lo, 32, 2 * g + 1, op == Op::PHMADH ? p[1] : ~p[1]);
                put(out.hi, 32, 2 * g + 1, op == Op::PHMADH ? p[3] : ~p[3]);
                put(out.lo, 32, 2 * g, op == Op::PHMADH ? p[1] + p[0] : p[1] - p[0]);
                put(out.hi, 32, 2 * g, op == Op::PHMADH ? p[3] + p[2] : p[3] - p[2]);
            }
            put(out.rd, 32, 0, get(out.lo, 32, 0));
            put(out.rd, 32, 1, get(out.hi, 32, 0));
            put(out.rd, 32, 2, get(out.lo, 32, 2));
            put(out.rd, 32, 3, get(out.hi, 32, 2));
            break;
        }
        case Op::PDIVW: case Op::PDIVUW:
            for (int k = 0; k < 2; ++k) {
                s64 q, r;
                if (op == Op::PDIVW) {
                    divide_signed(sget(rs, 32, 2 * k), sget(rt, 32, 2 * k), q, r);
                } else {
                    const u64 a = get(rs, 32, 2 * k), b = get(rt, 32, 2 * k);
                    q = b == 0 ? -1 : static_cast<s64>(a / b);
                    r = b == 0 ? static_cast<s64>(a) : static_cast<s64>(a % b);
                }
                put(out.lo, 64, k, sign_extend32(static_cast<u64>(q)));
                put(out.hi, 64, k, sign_extend32(static_cast<u64>(r)));
            }
            break;
        case Op::PDIVBW:
            for (int i = 0; i < 4; ++i) {
                s64 q, r;
                divide_signed(sget(rs, 32, i), sget(rt, 16, 0), q, r);
                put(out.lo, 32, i, static_cast<u64>(q));
                put(out.hi, 32, i, static_cast<u64>(r));
            }
            break;
        // The MMI-space integer instructions: pipeline 0 uses the low doubleword of HI and LO, pipeline 1 the high.
        case Op::MULT: case Op::MULTU: case Op::MADD: case Op::MADDU: case Op::MULT1: case Op::MULTU1: case Op::MADD1:
        case Op::MADDU1: {
            const int pipe = (op == Op::MULT1 || op == Op::MULTU1 || op == Op::MADD1 || op == Op::MADDU1) ? 1 : 0;
            const bool is_signed = op == Op::MULT || op == Op::MADD || op == Op::MULT1 || op == Op::MADD1;
            const bool accumulate = op == Op::MADD || op == Op::MADDU || op == Op::MADD1 || op == Op::MADDU1;
            const u64 acc = get(in.hi, 32, 2 * pipe) << 32 | get(in.lo, 32, 2 * pipe);
            const u64 product =
                is_signed ? static_cast<u64>(sget(rs, 32, 0) * sget(rt, 32, 0)) : get(rs, 32, 0) * get(rt, 32, 0);
            const u64 r = accumulate ? acc + product : product;
            put(out.lo, 64, pipe, sign_extend32(r));
            put(out.hi, 64, pipe, sign_extend32(r >> 32));
            out.writes_rd = true;  // rd = LO when rd is not $zero; the check sets what to compare
            out.rd_bits = 64;
            put(out.rd, 64, 0, sign_extend32(r));
            break;
        }
        case Op::DIV1: case Op::DIVU1: {
            s64 q, r;
            if (op == Op::DIV1) {
                divide_signed(sget(rs, 32, 0), sget(rt, 32, 0), q, r);
            } else {
                const u64 a = get(rs, 32, 0), b = get(rt, 32, 0);
                q = b == 0 ? -1 : static_cast<s64>(a / b);
                r = b == 0 ? static_cast<s64>(a) : static_cast<s64>(a % b);
            }
            put(out.lo, 64, 1, sign_extend32(static_cast<u64>(q)));
            put(out.hi, 64, 1, sign_extend32(static_cast<u64>(r)));
            break;
        }
        case Op::MFHI1: out.writes_rd = true; out.rd_bits = 64; put(out.rd, 64, 0, get(in.hi, 64, 1)); break;
        case Op::MFLO1: out.writes_rd = true; out.rd_bits = 64; put(out.rd, 64, 0, get(in.lo, 64, 1)); break;
        case Op::MTHI1: put(out.hi, 64, 1, get(rs, 64, 0)); break;
        case Op::MTLO1: put(out.lo, 64, 1, get(rs, 64, 0)); break;
        default: return std::nullopt;
    }
    return out;
}

Q random_quad(Rng& rng, u32 style) {
    // Edge lanes (zero, one, the extremes) mixed with random bytes, so saturation and signs are exercised.
    static constexpr u32 kEdge[] = {0, 1, 0x7FFF'FFFF, 0x8000'0000, 0xFFFF'FFFF, 0x7FFF, 0x8000, 0xFFFF, 0x0001'0001,
                                    0x8000'8000, 0x7F7F'7F7F, 0x8080'8080, 0xFF00'FF00, 0x00FF'00FF};
    Q q;
    for (int w = 0; w < 4; ++w) {
        u32 v = static_cast<u32>(rng.next());
        if (style % 3 == 0 || rng.below(3) == 0) v = kEdge[rng.below(14)];
        put(q, 32, w, v);
    }
    return q;
}

Q quad_of(const Gpr& g) {
    Q q;
    put(q, 64, 0, g.lo);
    put(q, 64, 1, g.hi);
    return q;
}
void store(Gpr& g, const Q& q) {
    g.lo = get(q, 64, 0);
    g.hi = get(q, 64, 1);
}
std::string text(const Q& q) {
    return std::format("{:016x}_{:016x}", get(q, 64, 1), get(q, 64, 0));
}

}  // namespace

#endif

u64 run_mmi_checks(const CpuOptions& options, JsonWriter& out) {
#if !P3FES_HAVE_TESTS
    (void)options;
    (void)out;
    fail("the CPU tests are not built: run p3fes-tool recompile --stage tests, then build again");
#else
    cpu::Arena arena;
    Findings findings;
    u64 forms = 0, cases = 0;
    std::set<std::string> covered, uncovered;
    for (u64 i = 0; i < guest_tests::kFormCount; ++i) {
        const guest_tests::FormTest& test = guest_tests::kForms[i];
        const ee::Insn in = ee::decode(test.word);
        Inputs probe;
        if (!reference(in.op, probe)) {
            if (ee::op_class(in.op) == ee::Class::Mmi) uncovered.insert(std::string(ee::op_name(in.op)));
            continue;
        }
        ++forms;
        covered.insert(std::string(ee::op_name(in.op)));
        Rng rng(options.seed * 6700417 + i);
        for (u32 n = 0; n < std::max(options.cases, 20u); ++n) {
            Inputs x;
            x.rs = random_quad(rng, n);
            x.rt = random_quad(rng, n + 1);
            x.hi = random_quad(rng, n + 2);
            x.lo = random_quad(rng, n + 3);
            x.rd = random_quad(rng, n + 4);
            x.sa_field = in.sa;
            x.sa_register = rng.below(16);
            Context c;
            context_reset(c);
            for (unsigned r = 1; r < 32; ++r) {
                c.gpr[r].lo = rng.next();
                c.gpr[r].hi = rng.next();
            }
            // Distinct source registers keep their values when rd aliases one of them.
            if (in.rs) store(c.gpr[in.rs], x.rs);
            if (in.rt && in.rt != in.rs) store(c.gpr[in.rt], x.rt);
            else if (in.rt) x.rt = x.rs;
            if (in.rd && in.rd != in.rs && in.rd != in.rt) store(c.gpr[in.rd], x.rd);
            else if (in.rd) x.rd = in.rd == in.rs ? x.rs : x.rt;
            if (!in.rs) x.rs = Q{};
            if (!in.rt) x.rt = Q{};
            store(c.hi, x.hi);
            store(c.lo, x.lo);
            c.sa = x.sa_register;
            // Which source register an instruction really reads: rs for most, rt for the single-source forms.
            const auto want = reference(in.op, x);
            if (!want) continue;
            const Gpr old_rd = c.gpr[in.rd];
            try {
                run_guest(c, test.function);
            } catch (const GuestStop& s) {
                findings.add({test.name, "", std::format("stopped: {}", stop_reason_name(s.reason)), "ran"});
                continue;
            }
            ++cases;
            const auto describe = [&] {
                return std::format("rs={} rt={} hi={} lo={} sa={}", text(x.rs), text(x.rt), text(x.hi), text(x.lo),
                                   x.sa_register);
            };
            std::string diff;
            if (want->writes_rd && in.rd) {
                Q expect = quad_of(old_rd);
                for (int k = 0; k < want->rd_bits / 8; ++k) expect.b[k] = want->rd.b[k];
                if (text(expect) != text(quad_of(c.gpr[in.rd])))
                    diff = std::format("rd: translated {} reference {}", text(quad_of(c.gpr[in.rd])), text(expect));
            }
            if (diff.empty() && text(want->hi) != text(quad_of(c.hi)))
                diff = std::format("HI: translated {} reference {}", text(quad_of(c.hi)), text(want->hi));
            if (diff.empty() && text(want->lo) != text(quad_of(c.lo)))
                diff = std::format("LO: translated {} reference {}", text(quad_of(c.lo)), text(want->lo));
            if (!diff.empty()) findings.add({test.name, describe(), diff, "the scalar reference"});
        }
    }
    // Every MMI instruction the game reaches needs a reference; one without is a failure of the check.
    for (const std::string& name : uncovered)
        findings.add({name, "", "no scalar reference for this MMI instruction", ""});
    out.field("forms_with_a_reference", forms).field("cases", cases);
    out.key("covered").begin_array();
    for (const std::string& name : covered) out.value(name);
    out.end_array();
    out.key("mmi_without_a_reference").begin_array();
    for (const std::string& name : uncovered) out.value(name);
    out.end_array();
    out.field(
        "reference",
        "scalar per-lane definitions in src/diagnostics/mmi_reference.cpp, compared with the generated code's output");
    out.field("mismatches", findings.count());
    findings.write(out, "first_mismatches");
    return findings.count();
#endif
}

}  // namespace p3fes
