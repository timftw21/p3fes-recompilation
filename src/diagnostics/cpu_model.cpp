// cpu --model (DESIGN.txt sections 2 and 6): the float functions generated code calls against the exact integer
// model (src/cpu/ps2float.cpp), with the rules each check depends on and the unverified rules the game's reached
// code can trigger.

#include <immintrin.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <print>
#include <set>

#include "cpu/arena.h"
#include "cpu/fault.h"
#include "cpu/guest.h"
#include "diagnostics/cpu_check.h"
#include "recompiler/ee_analysis.h"
#include "recompiler/recompile.h"
#include "recompiler/r5900.h"

#if P3FES_HAVE_TESTS
#include "tests.h"
#endif

using namespace p3fes::cpu;

namespace p3fes {

namespace {

using ee::Op;

// ---- the rules ----

// knowledge/fp_semantics.md: each rule's status. Only the ones the documentation does not settle are UNVERIFIED.
const std::map<std::string, std::string>& rule_status() {
    static const std::map<std::string, std::string> status = {
        {"F-FMT", "documented"},
        {"F-FLUSH-IN", "documented and hardware examples"},
        {"F-EXP255", "documented"},
        {"F-EXP255-OPERANDS", "hardware examples"},
        {"F-RZ", "documented"},
        {"F-RZ-EXACT", "hardware exceptions to exact truncation"},
        {"F-ADD-ALIGN", "one guard bit, hardware examples"},
        {"F-MUL", "hardware examples; UNVERIFIED for all mantissas"},
        {"F-DIV", "hardware examples; UNVERIFIED for all last digits"},
        {"F-SQRT", "hardware examples; UNVERIFIED for all last digits"},
        {"F-OVF", "documented and hardware examples"},
        {"F-UNF", "hardware examples"},
        {"F-ZERO-SIGN", "hardware examples"},
        {"F-DIV-ZERO", "hardware examples"},
        {"F-MADD-STAGES", "VU manual and hardware examples"},
        {"F-CVTWS", "documented and hardware examples"},
        {"F-CVTSW", "documented and hardware examples"},
        {"F-CMP", "hardware examples"},
        {"F-MAXMIN", "hardware examples"},
        {"F-FCR31-LAYOUT", "alias writes measured on SCPH-30001, UNVERIFIED across revisions"},
        {"F-FCR31-CAUSE", "documented and hardware examples"},
        {"F-VU-MAC", "documented"},
        {"F-VU-MAC-MASK", "documented"},
        {"F-VU-STATUS", "documented"},
        {"F-VU-NOFLAGS", "documented"},
        {"F-VU-FDIV", "documented; UNVERIFIED for exceptional VU results without a capture"},
        {"F-VU-OPM", "documented"},
        {"F-VU-CLIP", "documented"},
        {"F-VU-CTRL", "hardware examples including aliases; UNVERIFIED for stalls and TPC after reset"},
    };
    return status;
}

bool is_unverified(const std::string& rule) { return rule_status().at(rule).find("UNVERIFIED") != std::string::npos; }

using Rules = std::vector<std::string>;

// The rules an instruction form depends on (knowledge/fp_semantics.md).
Rules rules_for(Op op) {
    const Rules arithmetic = {"F-FLUSH-IN", "F-EXP255-OPERANDS", "F-RZ", "F-RZ-EXACT", "F-OVF", "F-UNF", "F-ZERO-SIGN"};
    const auto with = [&](Rules extra) {
        Rules r = arithmetic;
        r.insert(r.end(), extra.begin(), extra.end());
        return r;
    };
    switch (op) {
        case Op::ADD_S: case Op::SUB_S: case Op::ADDA_S: case Op::SUBA_S:
            return with({"F-ADD-ALIGN", "F-FCR31-LAYOUT", "F-FCR31-CAUSE"});
        case Op::MUL_S: case Op::MULA_S: return with({"F-MUL", "F-FCR31-LAYOUT", "F-FCR31-CAUSE"});
        case Op::MADD_S: case Op::MSUB_S: case Op::MADDA_S: case Op::MSUBA_S:
            return with({"F-MUL", "F-ADD-ALIGN", "F-MADD-STAGES", "F-FCR31-LAYOUT", "F-FCR31-CAUSE"});
        case Op::DIV_S: return with({"F-DIV", "F-DIV-ZERO", "F-FCR31-LAYOUT", "F-FCR31-CAUSE"});
        case Op::SQRT_S: case Op::RSQRT_S: return with({"F-SQRT", "F-DIV-ZERO", "F-FCR31-LAYOUT", "F-FCR31-CAUSE"});
        case Op::ABS_S: case Op::NEG_S: return {"F-FMT", "F-FCR31-LAYOUT", "F-FCR31-CAUSE"};
        case Op::MOV_S: return {"F-FMT"};
        case Op::MAX_S: case Op::MIN_S: return {"F-FMT", "F-MAXMIN", "F-FCR31-CAUSE"};
        case Op::C_F_S:
        case Op::C_EQ_S:
        case Op::C_LT_S:
        case Op::C_LE_S: return {"F-FLUSH-IN", "F-CMP", "F-FCR31-LAYOUT"};
        case Op::CVT_W_S: return {"F-FLUSH-IN", "F-EXP255-OPERANDS", "F-CVTWS"};
        case Op::CVT_S_W: return {"F-CVTSW"};
        case Op::CFC1: case Op::CTC1: case Op::MFC1: case Op::MTC1: return {"F-FCR31-LAYOUT"};
        case Op::VMAX: case Op::VMAXbc: case Op::VMAXi: case Op::VMINI: case Op::VMINIbc: case Op::VMINIi:
            return {"F-FMT", "F-MAXMIN", "F-VU-NOFLAGS"};
        case Op::VABS: return {"F-VU-NOFLAGS"};
        case Op::VITOF0: case Op::VITOF4: case Op::VITOF12: case Op::VITOF15: return {"F-CVTSW", "F-VU-NOFLAGS"};
        case Op::VFTOI0: case Op::VFTOI4: case Op::VFTOI12: case Op::VFTOI15:
            return {"F-FLUSH-IN", "F-EXP255-OPERANDS", "F-CVTWS", "F-VU-NOFLAGS"};
        case Op::VCLIPw: return {"F-FLUSH-IN", "F-VU-CLIP"};
        case Op::VDIV: return {"F-FLUSH-IN", "F-DIV", "F-DIV-ZERO", "F-VU-FDIV", "F-RZ-EXACT"};
        case Op::VSQRT: case Op::VRSQRT: return {"F-FLUSH-IN", "F-SQRT", "F-DIV-ZERO", "F-VU-FDIV", "F-RZ-EXACT"};
        case Op::VOPMULA: case Op::VOPMSUB:
            return with({"F-MUL", "F-ADD-ALIGN", "F-VU-OPM", "F-VU-MAC", "F-VU-MAC-MASK", "F-VU-STATUS"});
        case Op::CFC2: case Op::CTC2: return {"F-VU-CTRL"};
        case Op::QMFC2: case Op::QMTC2: case Op::VMOVE: case Op::VMR32: case Op::VNOP: case Op::VWAITQ: return {};
        default: break;
    }
    if (ee::op_class(op) != ee::Class::Vu0Macro) return {};
    const std::string name(ee::op_name(op));
    Rules r = with({"F-VU-MAC", "F-VU-MAC-MASK", "F-VU-STATUS"});
    if (name.starts_with("vadd") || name.starts_with("vsub")) r.push_back("F-ADD-ALIGN");
    if (name.starts_with("vmul")) r.push_back("F-MUL");
    if (name.starts_with("vmadd") || name.starts_with("vmsub")) {
        r.push_back("F-MUL");
        r.push_back("F-ADD-ALIGN");
        r.push_back("F-MADD-STAGES");
    }
    return r;
}

// ---- float inputs ----

class FloatSource {
public:
    explicit FloatSource(u64 seed) : rng_(seed) {}
    Rng& rng() { return rng_; }

    u32 edge() {
        static constexpr u32 kEdge[] = {
            0x0000'0000, 0x8000'0000, 0x0000'0001, 0x8000'0001, 0x007F'FFFF, 0x807F'FFFF, 0x0080'0000, 0x8080'0000,
            0x0080'0001, 0x3F80'0000, 0xBF80'0000, 0x3F80'0001, 0x3F7F'FFFF, 0x4000'0000, 0x3F00'0000, 0x7F7F'FFFF,
            0xFF7F'FFFF, 0x7F80'0000, 0xFF80'0000, 0x7F80'0001, 0x7FFF'FFFF, 0xFFFF'FFFF, 0x7F00'0000, 0x7E80'0000,
            0x00FF'FFFF, 0x0100'0000, 0x4B00'0000, 0x4B7F'FFFF, 0x4EFF'FFFF, 0x4F00'0000, 0xCF00'0000, 0x3380'0000,
            0x3300'0000, 0x32FF'FFFF, 0x7F7F'FFFE, 0x4040'0000, 0x40C0'0000, 0x3FC0'0000, 0x4F80'0000, 0xCF80'0000,
            0x0000'0000, 0x7F00'0001};
        return kEdge[rng_.below(std::size(kEdge))];
    }
    u32 normal(u32 low, u32 high) {
        return (static_cast<u32>(rng_.next()) & 0x8000'0000u) | ((low + rng_.below(high - low + 1)) << 23) |
               (static_cast<u32>(rng_.next()) & 0x7F'FFFF);
    }
    // A value with few significant bits (a power of two, a short fraction): a multiplicand whose low bits are zero,
    // which is where the multiplier's dropped carry shows (F-MUL), and the hardware example 129.5.
    u32 short_value() {
        if (rng_.below(8) == 0) return rng_.below(2) ? 0x4301'8000u : 0x4301'7FFFu;
        const unsigned kept = static_cast<unsigned>(rng_.below(9));  // fraction bits kept
        const u32 fraction = kept == 0 ? 0u : (static_cast<u32>(rng_.next()) & ((1u << kept) - 1)) << (23 - kept);
        return (static_cast<u32>(rng_.next()) & 0x8000'0000u) | ((100 + static_cast<u32>(rng_.below(54))) << 23) | fraction;
    }
    u32 any() {
        switch (rng_.below(8)) {
            case 0: case 1: return edge();
            case 2: return static_cast<u32>(rng_.next());
            case 3: return normal(100, 154);
            case 4: return edge() ^ rng_.below(4);  // a neighbour of an edge value
            case 5: return short_value();
            case 6: return (static_cast<u32>(rng_.next()) & 0x807F'FFFFu) | (static_cast<u32>(rng_.below(2)) << 23);  // zero or one exponent, any fraction
            default: return normal(1, 254);
        }
    }
    // A partner b for a product where the multiplier's dropped carry can matter: b's low 16 bits are not zero and
    // the low 23 bits of the product of the two words are below 0x8000 (the bits 16 to 22 of b are chosen for it).
    u32 candidate_partner(u32 a) {
        const u32 head = (static_cast<u32>(rng_.next()) & 0x8000'0000u) | (static_cast<u32>(rng_.below(254) + 1) << 23);
        u32 low = static_cast<u32>(rng_.next()) & 0xFFFF;
        if (low == 0) low = 1;
        const u32 start = static_cast<u32>(rng_.below(128));
        for (u32 i = 0; i < 128; ++i) {
            const u32 b = head | (((start + i) & 127) << 16) | low;
            if (((a * b) & 0x7F'FFFF) < 0x8000) return b;
        }
        return head | low;
    }
    // Operands whose product is 2^47 or just above it, so that the multiplier's dropped carry takes its top bit: the exponent
    // changes too. Random operands never give one (9,160 pairs of significands do).
    void top_bit_pair(u32& a, u32& b) {
        for (u32 x = 0x80'0001u + rng_.below(0x7F'FFFF);; x = x == 0xFF'FFFFu ? 0x80'0001u : x + 1) {
            const u32 y = static_cast<u32>(((u64{1} << 47) + x - 1) / x);
            if (ps2f::significand_product(x, y) >> 47) continue;
            a = (normal(100, 154) & 0xFF80'0000u) | (x & 0x7F'FFFF);
            b = (normal(100, 154) & 0xFF80'0000u) | (y & 0x7F'FFFF);
            return;
        }
    }
    // A partner for a sum: exponents 0 to 28 apart (the model drops the smaller operand from 25), equal or
    // opposite sign, or a near cancellation.
    u32 partner(u32 a) {
        const u32 sign = static_cast<u32>(rng_.next()) & 0x8000'0000u;
        switch (rng_.below(4)) {
            case 0: return a ^ 0x8000'0000u ^ rng_.below(5);
            case 1: {
                const s32 exponent = static_cast<s32>((a >> 23) & 0xFF) + static_cast<s32>(rng_.below(57)) - 28;
                const u32 e = static_cast<u32>(std::clamp(exponent, 0, 255));
                const u32 mantissa =
                    rng_.below(3) == 0 ? (rng_.below(2) ? 0u : 0x7F'FFFFu) : static_cast<u32>(rng_.next()) & 0x7F'FFFF;
                return sign | e << 23 | mantissa;
            }
            case 2: return any();
            default: return (a & 0x8000'0000u ? 0u : 0x8000'0000u) | (a & 0x7FFF'FFFFu) | 0;
        }
    }
    // A partner for a product: the exponents sum near the overflow or the underflow limit, or anywhere.
    u32 product_partner(u32 a) {
        const s32 ea = static_cast<s32>((a >> 23) & 0xFF);
        switch (rng_.below(7)) {
            case 0:
                return normal(static_cast<u32>(std::clamp(381 - ea + static_cast<s32>(rng_.below(5)) - 2, 1, 255)),
                              255); // overflow
            case 1:
                return normal(1, static_cast<u32>(std::clamp(127 - ea + static_cast<s32>(rng_.below(5)) - 2 + 127, 1,
                                                             255))); // underflow
            case 2: case 3: return candidate_partner(a);
            case 4: return short_value();
            default: return any();
        }
    }

private:
    Rng rng_;
};

// ---- comparing fast with exact ----

struct CheckRow {
    std::string name;
    Rules rules;
    u64 cases = 0, mismatches = 0;
    std::string reference = "the exact model";  // what the results are compared with
};

std::string f(u32 v) { return std::format("0x{:08x}", v); }

void randomize_vu(Context& c, FloatSource& src) {
    context_reset(c);
    for (unsigned r = 1; r < 32; ++r)
        for (unsigned l = 0; l < 4; ++l) c.vf[r][l] = src.any();
    for (unsigned l = 0; l < 4; ++l) {
        c.vu_acc[l] = src.any();
        if (src.rng().below(8) == 0) {
            c.vu_acc[l] |= ps2f::kMaxFloat;
            c.vu_acc_overflow |= vu0::kX >> l;
        }
    }
    c.vu_q = src.any();
    c.vu_i = src.any();
    c.vu_mac = static_cast<u32>(src.rng().next()) & 0xFFFF;
    c.vu_status = static_cast<u32>(src.rng().next()) & 0xFFF;
    c.vu_clip = static_cast<u32>(src.rng().next()) & 0xFF'FFFF;
    for (unsigned r = 1; r < 16; ++r) c.vi[r] = static_cast<u16>(src.rng().next());
}

// The two contexts' VU0 and integer state. `flags` is whether the MAC, status and clip flags are compared: code
// generated without exact flags leaves the ones nothing reads alone (flags.h).
std::string vu_difference(const Context& a, const Context& b, bool flags = true) {
    for (unsigned r = 0; r < 32; ++r)
        for (unsigned l = 0; l < 4; ++l)
            if (a.vf[r][l] != b.vf[r][l])
                return std::format("vf{}.{}: {} vs {}", r, "xyzw"[l], f(a.vf[r][l]), f(b.vf[r][l]));
    for (unsigned l = 0; l < 4; ++l)
        if (a.vu_acc[l] != b.vu_acc[l])
            return std::format("ACC.{}: {} vs {}", "xyzw"[l], f(a.vu_acc[l]), f(b.vu_acc[l]));
    if (a.vu_acc_overflow != b.vu_acc_overflow) return "VU accumulator overflow latch differs";
    if (a.vu_q != b.vu_q) return std::format("Q: {} vs {}", f(a.vu_q), f(b.vu_q));
    if (flags && a.vu_mac != b.vu_mac) return std::format("MAC: 0x{:04x} vs 0x{:04x}", a.vu_mac, b.vu_mac);
    if (flags && a.vu_status != b.vu_status)
        return std::format("status: 0x{:03x} vs 0x{:03x}", a.vu_status, b.vu_status);
    if (flags && a.vu_clip != b.vu_clip) return std::format("clip: 0x{:06x} vs 0x{:06x}", a.vu_clip, b.vu_clip);
    for (unsigned r = 0; r < 16; ++r)
        if (a.vi[r] != b.vi[r]) return std::format("vi{}: {} vs {}", r, a.vi[r], b.vi[r]);
    for (unsigned r = 0; r < 32; ++r)
        if (a.gpr[r].lo != b.gpr[r].lo || a.gpr[r].hi != b.gpr[r].hi)
            return std::format("${}: {:016x}_{:016x} vs {:016x}_{:016x}", ee::gpr_name(r), a.gpr[r].hi, a.gpr[r].lo, b.gpr[r].hi,
                               b.gpr[r].lo);
    return {};
}

// MAX and MIN compare the words as signed integers; between two negative ones that order is the wrong way round.
u32 max_reference(u32 a, u32 b) {
    const s32 x = static_cast<s32>(a), y = static_cast<s32>(b);
    return static_cast<u32>(x < 0 && y < 0 ? std::min(x, y) : std::max(x, y));
}
u32 min_reference(u32 a, u32 b) {
    const s32 x = static_cast<s32>(a), y = static_cast<s32>(b);
    return static_cast<u32>(x < 0 && y < 0 ? std::max(x, y) : std::min(x, y));
}

// The value of a float word as a double (exact); exponent field 0 is a zero.
double numeric(u32 v) {
    return (v >> 23 & 0xFF) == 0 ? 0.0
                                 : std::bit_cast<double>((static_cast<u64>(v & 0x8000'0000u) << 32) |
                                                         (static_cast<u64>(v & 0x7FFF'FFFFu) << 29) + (896ull << 52));
}

// ---- the scalar functions ----

struct ScalarOp {
    const char* name;
    Rules rules;
    int arity;  // 1, 2 or 3 operands
    u32 (*fast)(u32, u32, u32, u32&);
    u32 (*exact)(u32, u32, u32, u32&);
    int generator;  // 0 sums, 1 products, 2 quotients, 3 any
};

u32 gen_operand(FloatSource& src, int generator, u32 a) {
    switch (generator) {
        case 0: return src.partner(a);
        case 1: return src.product_partner(a);
        default: return src.any();
    }
}

#define P3FES_SCALAR(name, rules, arity, generator, fast_call, exact_call)                                \
    ScalarOp {                                                                                            \
        name, rules, arity,                                                                               \
            [](u32 a, u32 b, u32 c, u32& st) -> u32 { (void)a, (void)b, (void)c; return fast_call; },     \
            [](u32 a, u32 b, u32 c, u32& st) -> u32 { (void)a, (void)b, (void)c; return exact_call; }, generator \
    }

// The quotient of two floats chosen to land on or next to a float boundary: the operands a = trunc(q * y) and
// its neighbours.
u32 boundary_dividend(FloatSource& src, u32 y) {
    const u32 q = src.normal(110, 140);
    u8 flags = 0;
    u32 a = ps2f::mul(q, y, flags);
    a += static_cast<u32>(src.rng().below(5)) - 2;
    return a;
}

// The inline forms generated code calls (vu0_fast.h) reached from run-time operands: one function for each operation,
// destination mask and accumulator write. `t` is read as one broadcast value when `broadcast` is set.
using InlineFmac = void (*)(u8&, u32*, const u32*, const u32*, const u32*, bool);

template <vu0::Fmac Op, bool WritesAcc, unsigned Dest>
void inline_fmac(u8& latch, u32* out, const u32* acc, const u32* s, const u32* t, bool broadcast) {
    if (broadcast) vu0::fmac_scalar_inline<Op, static_cast<u8>(Dest), WritesAcc>(latch, out, acc, s, t[0]);
    else vu0::fmac_inline<Op, static_cast<u8>(Dest), WritesAcc>(latch, out, acc, s, t);
}

template <vu0::Fmac Op, bool WritesAcc, unsigned... Dest>
constexpr std::array<InlineFmac, 16> inline_row(std::integer_sequence<unsigned, Dest...>) {
    return {&inline_fmac<Op, WritesAcc, Dest>...};
}

template <vu0::Fmac Op>
constexpr std::array<std::array<InlineFmac, 16>, 2> inline_pair() {
    return {inline_row<Op, false>(std::make_integer_sequence<unsigned, 16>{}),
            inline_row<Op, true>(std::make_integer_sequence<unsigned, 16>{})};
}

InlineFmac inline_fmac_for(vu0::Fmac op, bool writes_acc, unsigned dest) {
    static const std::array<std::array<std::array<InlineFmac, 16>, 2>, 5> table = {
        inline_pair<vu0::Fmac::Add>(), inline_pair<vu0::Fmac::Sub>(), inline_pair<vu0::Fmac::Mul>(),
        inline_pair<vu0::Fmac::Madd>(), inline_pair<vu0::Fmac::Msub>()};
    return table[static_cast<size_t>(op)][writes_acc ? 1 : 0][dest];
}

}  // namespace

u64 run_model_checks(const Paths& paths, const CpuOptions& options, JsonWriter& out) {
    FloatSource src(options.seed * 1000003);
    const u32 rounds = std::max(options.cases, 1u) * 2000;
    Findings findings;
    std::vector<CheckRow> rows;
    u64 division_cases = 0, division_differs = 0;
    std::map<std::string, u64> lane_coverage;  // how often the four-lane checks reached each case worth mutating

    // ---- the COP1 functions generated code calls, against the exact model ----
    const std::vector<ScalarOp> scalar_ops = {
        P3FES_SCALAR("add.s, adda.s", rules_for(Op::ADD_S), 2, 0, fpu::add_s(a, b, st), fpu::exact::add_s(a, b, st)),
        P3FES_SCALAR("sub.s, suba.s", rules_for(Op::SUB_S), 2, 0, fpu::sub_s(a, b, st), fpu::exact::sub_s(a, b, st)),
        P3FES_SCALAR("mul.s, mula.s", rules_for(Op::MUL_S), 2, 1, fpu::mul_s(a, b, st), fpu::exact::mul_s(a, b, st)),
        P3FES_SCALAR("div.s", rules_for(Op::DIV_S), 2, 3, fpu::div_s(a, b, st), fpu::exact::div_s(a, b, st)),
        P3FES_SCALAR("sqrt.s", rules_for(Op::SQRT_S), 1, 3, fpu::sqrt_s(b, st), fpu::exact::sqrt_s(b, st)),
        P3FES_SCALAR("rsqrt.s", rules_for(Op::RSQRT_S), 2, 3, fpu::rsqrt_s(a, b, st), fpu::exact::rsqrt_s(a, b, st)),
        P3FES_SCALAR("madd.s, madda.s", rules_for(Op::MADD_S), 3, 1, fpu::madd_s(c, a, b, st),
                     fpu::exact::madd_s(c, a, b, st)),
        P3FES_SCALAR("msub.s, msuba.s", rules_for(Op::MSUB_S), 3, 1, fpu::msub_s(c, a, b, st),
                     fpu::exact::msub_s(c, a, b, st)),
        P3FES_SCALAR("abs.s", rules_for(Op::ABS_S), 1, 3, fpu::abs_s(a, st), fpu::exact::abs_s(a, st)),
        P3FES_SCALAR("neg.s", rules_for(Op::NEG_S), 1, 3, fpu::neg_s(a, st), fpu::exact::neg_s(a, st)),
        P3FES_SCALAR("max.s", rules_for(Op::MAX_S), 2, 3, fpu::max_s(a, b, st),
                     (st &= ~(fpu::fcr31::O | fpu::fcr31::U), max_reference(a, b))),
        P3FES_SCALAR("min.s", rules_for(Op::MIN_S), 2, 3, fpu::min_s(a, b, st),
                     (st &= ~(fpu::fcr31::O | fpu::fcr31::U), min_reference(a, b))),
    };
    for (const ScalarOp& op : scalar_ops) {
        CheckRow row{op.name, op.rules};
        const bool is_division = std::string_view(op.name) == "div.s";
        const bool is_root = std::string_view(op.name) == "sqrt.s", is_root_division = std::string_view(op.name) == "rsqrt.s";
        // Generated code calls the model's own functions for these: the host's result is what can show a wrong value.
        if (is_division || is_root) row.reference = "the same function; the host's quotient or root within one representable value";
        if (is_root_division) row.reference = "the same function; the host's result within three representable values";
        if (std::string_view(op.name) == "max.s" || std::string_view(op.name) == "min.s") row.reference = "signed integer order";
        for (u32 i = 0; i < rounds; ++i) {
            u32 a = src.any(), b = gen_operand(src, op.generator, a), c = src.any();
            if (is_division && i % 4 == 0) {
                b = src.normal(100, 154);
                a = boundary_dividend(src, b);
            }
            if (is_division && i % 16 == 1) a = b;  // exact quotients
            if (is_division && i % 16 == 5) {
                a = src.normal(100, 154);
                b = (static_cast<u32>(src.rng().below(2)) << 31) | (static_cast<u32>(100 + src.rng().below(54)) << 23);
            }
            if (op.generator == 1 && i % 64 == 7) src.top_bit_pair(a, b);
            if (op.arity == 3 && i % 3 == 0) {  // the accumulator close to the product
                u8 flags = 0;
                c = src.partner(ps2f::mul(a, b, flags));
            }
            const u32 status0 = static_cast<u32>(src.rng().next()) & fpu::fcr31::kWritable;
            u32 fast_status = status0, exact_status = status0;
            const u32 fast = op.fast(a, b, c, fast_status);
            const u32 exact = op.exact(a, b, c, exact_status);
            ++row.cases;
            if ((is_division || is_root || is_root_division) && (is_root || ((a >> 23) & 0xFF) != 0) && ((b >> 23) & 0xFF) != 0) {
                // The host's result provides an independent scale and sign check for FDIV's last digit. RSQRT adds the
                // divider's to the root's, whose relative error can be two steps of the quotient.
                const double root = is_division ? 0 : std::sqrt(numeric(b & 0x7FFF'FFFFu));
                const double q = is_division ? numeric(a) / numeric(b) : is_root ? root : numeric(a) / root;
                const int tolerance = is_root_division ? 3 : 1;
                u8 flags = 0;
                const u32 truncated = fastf::narrow(q, flags);
                if (!flags && (truncated & 0x7FFFFFFF) > 0x00800000 && (truncated & 0x7FFFFFFF) < 0x7FFFFFFF) {
                    if (is_division) ++division_cases, division_differs += truncated != fast;
                    if ((truncated ^ fast) >> 31 || std::abs(s64{fast} - truncated) > tolerance) {
                        ++row.mismatches;
                        findings.add({op.name, std::format("a={} b={}", f(a), f(b)), f(fast),
                                      std::format("within {} representable values of {}", tolerance, f(truncated))});
                    }
                }
            }
            if (fast != exact || fast_status != exact_status) {
                ++row.mismatches;
                findings.add({op.name, std::format("a={} b={} c={} fcr31={}", f(a), f(b), f(c), f(status0)),
                              std::format("{} fcr31 {}", f(fast), f(fast_status)),
                              std::format("{} fcr31 {}", f(exact), f(exact_status))});
            }
        }
        rows.push_back(std::move(row));
    }

    // CVT and the comparisons are the model's own inline functions, so the check is against a double reference.
    {
        CheckRow to_int{"cvt.w.s, vftoi0/4/12/15 (to_int)", rules_for(Op::CVT_W_S)};
        CheckRow from_int{"cvt.s.w, vitof (from_int)", rules_for(Op::CVT_S_W)};
        CheckRow compare{"c.eq.s, c.lt.s, c.le.s", rules_for(Op::C_LT_S)};
        CheckRow clip{"vclipw", rules_for(Op::VCLIPw)};
        to_int.reference = from_int.reference = compare.reference = clip.reference = "host double arithmetic";
        for (u32 i = 0; i < rounds; ++i) {
            const u32 a = src.any(), b = src.any();
            for (const unsigned bits : {0u, 4u, 12u, 15u}) {
                // Reference: the value as a double (exact), scaled, truncated and clamped.
                const u32 flushed = ps2f::flush(a);
                const double value =
                    std::ldexp(
                        static_cast<double>(((flushed & 0x7F'FFFF) | ((flushed >> 23 & 0xFF) ? 0x80'0000u : 0u))),
                        static_cast<int>((flushed >> 23 & 0xFF)) - 150 + static_cast<int>(bits)) *
                    (flushed >> 31 ? -1.0 : 1.0);
                const double clamped =
                    (flushed >> 23 & 0xFF) == 0 ? 0.0 : std::clamp(std::trunc(value), -2147483648.0, 2147483647.0);
                const u32 want = static_cast<u32>(static_cast<s32>(clamped));
                ++to_int.cases;
                if (ps2f::to_int(a, bits) != want) {
                    ++to_int.mismatches;
                    findings.add({to_int.name, std::format("a={} fraction_bits={}", f(a), bits),
                                  f(ps2f::to_int(a, bits)), f(want)});
                }
            }
            {
                const s32 w = static_cast<s32>(a);
                const double d = static_cast<double>(w);  // exact
                const u64 bits = std::bit_cast<u64>(d);
                const u32 want = w == 0 ? 0u
                                        : static_cast<u32>(bits >> 32 & 0x8000'0000u) |
                                              static_cast<u32>(((bits >> 52 & 0x7FF) - 896) << 23) |
                                              static_cast<u32>(bits >> 29 & 0x7F'FFFF);
                ++from_int.cases;
                if (ps2f::from_int(a) != want) {
                    ++from_int.mismatches;
                    findings.add({from_int.name, std::format("w={}", f(a)), f(ps2f::from_int(a)), f(want)});
                }
            }
            {
                const double x = numeric(a), y = numeric(b);
                ++compare.cases;
                if (ps2f::equal(a, b) != (x == y) || ps2f::less(a, b) != (x < y) ||
                    ps2f::less_equal(a, b) != (x <= y)) {
                    ++compare.mismatches;
                    findings.add({compare.name, std::format("a={} b={}", f(a), f(b)), "model", "double comparison"});
                }
            }
            {
                // x, y and z against +|w| and -|w|: +x is bit 0, -x bit 1, +y bit 2, ...; older results move up six bits.
                Context c;
                context_reset(c);
                const u32 before = static_cast<u32>(src.rng().next()) & 0xFF'FFFF;
                const u32 v[4] = {a, src.partner(b), src.any(), 0};
                c.vu_clip = before;
                vu0::vclip(c, v, b);
                const double limit = std::abs(numeric(b));
                u32 want = before << 6 & 0xFF'FFFF;
                for (unsigned l = 0; l < 3; ++l)
                    want |= (numeric(v[l]) > limit ? 1u << 2 * l : 0) | (numeric(v[l]) < -limit ? 2u << 2 * l : 0);
                ++clip.cases;
                if (c.vu_clip != want) {
                    ++clip.mismatches;
                    findings.add({clip.name, std::format("x={} y={} z={} w={} clip={}", f(v[0]), f(v[1]), f(v[2]), f(b), f(before)),
                                  f(c.vu_clip), f(want)});
                }
            }
        }
        rows.push_back(std::move(to_int));
        rows.push_back(std::move(from_int));
        rows.push_back(std::move(compare));
        rows.push_back(std::move(clip));
    }

    // ---- VU0: the AVX2 FMAC against the lane-by-lane model ----
    const std::vector<std::pair<vu0::Fmac, const char*>> fmac_kinds = {
        {vu0::Fmac::Add, "vadd*"}, {vu0::Fmac::Sub, "vsub*"}, {vu0::Fmac::Mul, "vmul*, vopmula"},
        {vu0::Fmac::Madd, "vmadd*"}, {vu0::Fmac::Msub, "vmsub*, vopmsub"}};
    for (const auto& [op, name] : fmac_kinds) {
        CheckRow row{name, op == vu0::Fmac::Madd || op == vu0::Fmac::Msub ? rules_for(Op::VMADD)
                           : op == vu0::Fmac::Mul                         ? rules_for(Op::VMUL)
                                                                          : rules_for(Op::VADD)};
        for (u32 i = 0; i < rounds / 4; ++i) {
            Context fast_c, exact_c;
            randomize_vu(fast_c, src);
            u32 s[4], t[4];
            for (unsigned l = 0; l < 4; ++l) {
                s[l] = src.any();
                t[l] = op == vu0::Fmac::Mul ? src.product_partner(s[l]) : src.partner(s[l]);
            }
            if (i % 3 == 0)  // the accumulator close to the product (to s for a sum) for the cancellation cases
                for (unsigned l = 0; l < 4; ++l) {
                    u8 raised = 0;
                    const bool product = op == vu0::Fmac::Madd || op == vu0::Fmac::Msub;
                    if (!(fast_c.vu_acc_overflow & (vu0::kX >> l)))
                        fast_c.vu_acc[l] = src.partner(product ? ps2f::mul(s[l], t[l], raised) : s[l]);
                }
            exact_c = fast_c;
            Context value_c = fast_c;   // the same operation through the form without flags
            Context inline_c = fast_c;  // and through the inline form generated code calls
            const u8 dest = static_cast<u8>(src.rng().below(16));
            const bool to_acc = src.rng().below(4) == 0;
            const bool scalar = src.rng().below(3) == 0;
            const u32 target = 1 + src.rng().below(31);
            u32* fast_out = to_acc ? fast_c.vu_acc : fast_c.vf[target];
            u32* exact_out = to_acc ? exact_c.vu_acc : exact_c.vf[target];
            u32* value_out = to_acc ? value_c.vu_acc : value_c.vf[target];
            u32* inline_out = to_acc ? inline_c.vu_acc : inline_c.vf[target];
            // Some operations read the register they write.
            const bool alias_s = !to_acc && i % 5 == 0;
            const u32* fast_s = s;
            const u32* exact_s = s;
            const u32* value_s = s;
            const u32* inline_s = s;
            if (alias_s) {
                for (unsigned l = 0; l < 4; ++l) fast_out[l] = exact_out[l] = value_out[l] = inline_out[l] = s[l];
                fast_s = fast_out, exact_s = exact_out, value_s = value_out, inline_s = inline_out;
            }
            if (scalar) {
                vu0::fmac_scalar(fast_c, op, fast_out, fast_s, t[0], dest);
                vu0::exact::fmac_scalar(exact_c, op, exact_out, exact_s, t[0], dest);
                vu0::fmac_scalar(value_c.vu_acc_overflow, op, value_out, value_c.vu_acc, value_s, t[0], dest);
            } else {
                vu0::fmac(fast_c, op, fast_out, fast_s, t, dest);
                vu0::exact::fmac(exact_c, op, exact_out, exact_s, t, dest);
                vu0::fmac(value_c.vu_acc_overflow, op, value_out, value_c.vu_acc, value_s, t, dest);
            }
            inline_fmac_for(op, to_acc, dest)(inline_c.vu_acc_overflow, inline_out, inline_c.vu_acc, inline_s, t, scalar);
            ++row.cases;
            std::string diff = vu_difference(fast_c, exact_c);
            if (diff.empty()) diff = vu_difference(value_c, exact_c, false);  // the values without the flags
            if (diff.empty()) {
                diff = vu_difference(inline_c, exact_c, false);
                if (!diff.empty()) diff = "inline form: " + diff;
            }
            if (!diff.empty()) {
                ++row.mismatches;
                findings.add({name,
                              std::format("s={} {} {} {} t={} {} {} {} dest={} scalar={} acc={}", f(s[0]), f(s[1]),
                                          f(s[2]), f(s[3]), f(t[0]), f(t[1]), f(t[2]), f(t[3]), dest, scalar, to_acc),
                              diff, "the exact model"});
            }
        }
        rows.push_back(std::move(row));
    }

    // ---- the four-lane multiplier and adder generated code calls (vu0_fast.h), lane by lane ----
    {
        CheckRow mul_row{"four-lane multiply: the double path and the exact path for the dropped carry",
                         rules_for(Op::VMUL)};
        CheckRow exact_row{"four-lane exact multiply (the dropped-carry path on any lanes)", rules_for(Op::VMUL)};
        CheckRow add_row{"four-lane add and subtract", rules_for(Op::VADD)};
        const auto lanes_of = [](const vu0::Lanes& r, u32 (&bits)[4]) {
            _mm_storeu_si128(reinterpret_cast<__m128i*>(bits), r.bits);
        };
        for (u32 i = 0; i < rounds / 4; ++i) {
            u32 a[4], b[4];
            for (unsigned l = 0; l < 4; ++l) {
                a[l] = src.any();
                b[l] = src.product_partner(a[l]);
                if ((i + l) % 16 == 0) src.top_bit_pair(a[l], b[l]);
            }
            const __m128i va = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a));
            const __m128i vb = _mm_loadu_si128(reinterpret_cast<const __m128i*>(b));
            u32 want[4], got[4];
            unsigned want_over = 0;
            for (unsigned l = 0; l < 4; ++l) {
                u8 raised = 0;
                want[l] = ps2f::mul(a[l], b[l], raised);
                want_over |= (raised & ps2f::kOverflow) ? 1u << l : 0;
                const bool zero_exponent = !(a[l] & 0x7F80'0000) || !(b[l] & 0x7F80'0000);
                lane_coverage["mul: a zero exponent operand"] += zero_exponent;
                if (!zero_exponent) {
                    const u64 plain = static_cast<u64>((a[l] & 0x7F'FFFF) | 0x80'0000) * ((b[l] & 0x7F'FFFF) | 0x80'0000);
                    const u64 modelled = ps2f::significand_product((a[l] & 0x7F'FFFF) | 0x80'0000, (b[l] & 0x7F'FFFF) | 0x80'0000);
                    lane_coverage["mul: the multiplier's precondition holds (low 16 bits, low 23 bits of the product)"] +=
                        (b[l] & 0xFFFF) && ((a[l] * b[l]) & 0x7F'FFFF) < 0x8000;
                    lane_coverage["mul: the dropped carry changes the product"] += modelled != plain;
                    lane_coverage["mul: the corrected product loses its top bit (exponent or fraction differ)"] +=
                        modelled != plain && (modelled >> 47) != (plain >> 47);
                    lane_coverage["mul: product's top bit set"] += (plain >> 47) != 0;
                    lane_coverage["mul: overflow"] += (raised & ps2f::kOverflow) != 0;
                    lane_coverage["mul: underflow"] += (raised & ps2f::kUnderflow) != 0;
                }
            }
            const auto compare = [&](CheckRow& row, const char* name, const vu0::Lanes& r, bool over) {
                lanes_of(r, got);
                ++row.cases;
                for (unsigned l = 0; l < 4; ++l)
                    if (got[l] != want[l] || (over && r.over != want_over)) {
                        ++row.mismatches;
                        findings.add({name, std::format("a={} b={}", f(a[l]), f(b[l])), f(got[l]), f(want[l])});
                        return;
                    }
            };
            compare(mul_row, "four-lane multiply", vu0::detail::mul<true>(va, vb), true);
            compare(exact_row, "four-lane exact multiply", vu0::detail::mul_exact(va, vb), true);
            for (unsigned l = 0; l < 4; ++l) b[l] = src.partner(a[l]);
            const __m128i vp = _mm_loadu_si128(reinterpret_cast<const __m128i*>(b));
            for (const bool subtract : {false, true}) {
                want_over = 0;
                for (unsigned l = 0; l < 4; ++l) {
                    u8 raised = 0;
                    want[l] = subtract ? ps2f::sub(a[l], b[l], raised) : ps2f::add(a[l], b[l], raised);
                    want_over |= (raised & ps2f::kOverflow) ? 1u << l : 0;
                    const u32 bb = subtract ? b[l] ^ 0x8000'0000u : b[l];
                    const int ea = (a[l] >> 23) & 0xFF, eb = (bb >> 23) & 0xFF;
                    const bool opposite = ((a[l] ^ bb) >> 31) != 0;
                    lane_coverage["add: exponents differ by 25 or more (the smaller drops out)"] +=
                        ea && eb && std::abs(ea - eb) >= 25;
                    lane_coverage["add: exponents differ by 1 to 24"] += ea && eb && std::abs(ea - eb) >= 1 && std::abs(ea - eb) <= 24;
                    lane_coverage["add: equal exponents"] += ea && eb && ea == eb;
                    lane_coverage["add: opposite signs, nonzero result"] += opposite && ea && eb && (want[l] & 0x7FFF'FFFF) != 0;
                    lane_coverage["add: exact cancellation"] += ea && eb && opposite && (want[l] & 0x7FFF'FFFF) == 0 && (a[l] & 0x7FFF'FFFF) == (bb & 0x7FFF'FFFF);
                    lane_coverage["add: both operands zero"] += (ea == 0 && eb == 0);
                    lane_coverage["add: one operand zero (exponent field 0, any fraction)"] += (ea == 0) != (eb == 0);
                    lane_coverage["add: overflow"] += (raised & ps2f::kOverflow) != 0;
                    lane_coverage["add: underflow (a readable fraction below the minimum exponent)"] += (raised & ps2f::kUnderflow) != 0;
                    lane_coverage["add: same signs with a carry out of the larger (25 or 26 bit sum)"] +=
                        !opposite && ea && eb && ea - eb <= 1 && eb - ea <= 1;
                }
                compare(add_row, subtract ? "four-lane subtract" : "four-lane add",
                        vu0::detail::add<true>(va, subtract ? _mm_xor_si128(vp, _mm_set1_epi32(INT32_MIN)) : vp), true);
            }
        }
        for (const auto& [name, count] : lane_coverage)
            if (!count) {
                ++(name.starts_with("mul") ? mul_row : add_row).mismatches;
                findings.add({"four-lane coverage", name, "no case reached it", "at least one"});
            }
        rows.push_back(std::move(mul_row));
        rows.push_back(std::move(exact_row));
        rows.push_back(std::move(add_row));
    }

    // ---- the Booth correction on four lanes against significand_product ----
    // Every value of the multiplier's low 16 bits (the only bits whose digits reach column 15) against all powers of
    // two and a set of random multiplicands, with the multiplier's other bits chosen so that the product's low 23
    // bits are below 0x8000 (a candidate for the dropped carry) and at random.
    {
        CheckRow booth{"Booth correction, four lanes: every low 16 bits of the multiplier against significand_product",
                       {"F-MUL"}};
        static std::array<std::array<u8, 128>, 128> solve{};  // solve[a mod 128][v]: bits 16 to 22 of b that clear the product's
        for (unsigned am = 0; am < 128; ++am)
            for (unsigned v = 0; v < 128; ++v) {
                solve[am][v] = 0xFF;
                for (unsigned h = 0; h < 128; ++h)
                    if (((v + am * h) & 127) == 0) {
                        solve[am][v] = static_cast<u8>(h);
                        break;
                    }
            }
        std::vector<u32> multiplicands;
        for (unsigned k = 0; k < 32; ++k) multiplicands.push_back(1u << k);
        for (unsigned k = 0; k < 24; ++k) multiplicands.push_back(0x80'0000u | (1u << k));
        multiplicands.push_back(0xFF'FFFFu);
        multiplicands.push_back(0xFFFF'FFFFu);
        for (u32 n = 0; n < std::max(options.cases, 20u) * 4; ++n)
            multiplicands.push_back(n % 4 == 0 ? 0x80'0000u | (static_cast<u32>(src.rng().next()) & 0x7F'FFFFu)
                                    : n % 4 == 1 ? (static_cast<u32>(src.rng().next()) & 0xFF'FFFFu)
                                    : n % 4 == 2 ? (n % 8 == 2 ? 0x80'0000u | ((static_cast<u32>(src.rng().next()) & 0x7Fu) << 16)
                                                               : 0x80'0000u | ((static_cast<u32>(src.rng().next()) & 0xFFu) << 8))
                                                 : static_cast<u32>(src.rng().next()));
        for (const u32 a : multiplicands) {
            for (u32 base = 0; base < 65536; base += 4) {
                u32 candidates[4], any[4];
                for (u32 l = 0; l < 4; ++l) {
                    const u32 low = base + l, rest = static_cast<u32>(src.rng().next());
                    const u32 product = a * low;
                    const u32 h = solve[a & 127][(product >> 16) & 127];
                    candidates[l] = low | ((((product & 0xFFFF) < 0x8000 && h != 0xFF) ? h : (rest & 127)) << 16) |
                                    (rest & 0xFF80'0000u);
                    any[l] = low | (rest & 0xFFFF'0000u);
                }
                for (u32* variant : {candidates, any}) {
                    const __m128i vb = _mm_loadu_si128(reinterpret_cast<const __m128i*>(variant));
                    u64 got[4];
                    _mm256_storeu_si256(reinterpret_cast<__m256i*>(got),
                                        vu0::detail::significand_product4(_mm_set1_epi32(static_cast<int>(a)), vb));
                    for (unsigned l = 0; l < 4; ++l) {
                        const u64 want = ps2f::significand_product(a, variant[l]);
                        ++booth.cases;
                        if (got[l] != want) {
                            ++booth.mismatches;
                            findings.add({booth.name, std::format("a={} b={}", f(a), f(variant[l])),
                                          std::format("{:#x}", got[l]), std::format("{:#x}", want)});
                        }
                    }
                }
            }
        }
        rows.push_back(std::move(booth));
    }

    // ---- the model against the host's SSE unit in round-toward-zero mode ----
    CheckRow host{"host SSE normal results: exact aligned sums and one-ULP product, quotient and root bounds",
                  {"F-RZ", "F-FLUSH-IN", "F-UNF"}};
    host.reference = "the host";
    {
        const unsigned old_csr = _mm_getcsr();
        _mm_setcsr((old_csr & ~0x6000u) | 0x6000u | 0x8000u | 0x0040u);
        const auto finite = [](float x) { return std::isfinite(x) && ((std::bit_cast<u32>(x) >> 23) & 0xFF) != 0xFF; };
        for (u32 i = 0; i < rounds; ++i) {
            const u32 a = src.normal(1, 254) ^ (i % 5 == 0 ? static_cast<u32>(src.rng().below(3)) : 0),
                      b = src.partner(a);
            if (((a >> 23) & 0xFF) == 0xFF || ((b >> 23) & 0xFF) == 0xFF) continue;
            const auto host_op = [&](const char* name, float h, u32 model, u32 x, u32 y, int tolerance) {
                const u32 reference = std::bit_cast<u32>(h);
                const u32 exponent = (reference >> 23) & 0xFF;
                if (!finite(h) || exponent == 0 || (reference & 0x7FFFFFFF) == 0x7F7FFFFF) return;
                ++host.cases;
                if (((reference ^ model) >> 31) || std::abs(s64{reference} - model) > tolerance) {
                    ++host.mismatches;
                    findings.add({name, std::format("a={} b={}", f(x), f(y)), f(model), f(std::bit_cast<u32>(h))});
                }
            };
            const float fa = std::bit_cast<float>(a), fb = std::bit_cast<float>(b);
            u8 flags = 0;
            host_op("mul", fa * fb, ps2f::mul(a, b, flags), a, b, 1);
            const int ea = static_cast<int>((a >> 23) & 0xFF), eb = static_cast<int>((b >> 23) & 0xFF);
            if (ea != 0 && eb != 0 && std::abs(ea - eb) <= 1) {  // the entire smaller operand fits in the alignment guard
                host_op("add", fa + fb, ps2f::add(a, b, flags), a, b, 0);
                host_op("sub", fa - fb, ps2f::sub(a, b, flags), a, b, 0);
            }
            if (eb != 0) host_op("div", fa / fb, ps2f::div(a, b, flags), a, b, 1);
            host_op("sqrt", std::sqrt(std::bit_cast<float>(a & 0x7FFF'FFFFu)), ps2f::sqrt(a & 0x7FFF'FFFFu, flags),
                    a & 0x7FFF'FFFFu, 0, 1);
        }
        _mm_setcsr(old_csr);
    }
    rows.push_back(std::move(host));

    // ---- the generated forms: the code emit_insn wrote for each reached FPU and VU0 word against the model ----
#if P3FES_HAVE_TESTS
    cpu::Arena arena;
    {
        CheckRow forms{"generated FPU and VU0 forms against the model", {}};
        forms.reference = "the exact model; for C.cond, CVT, VDIV, VSQRT, VRSQRT, VCLIP and the control registers the function "
                          "generated code calls, so only their operands and destinations are checked here";
        for (u64 index = 0; index < guest_tests::kFormCount; ++index) {
            const guest_tests::FormTest& test = guest_tests::kForms[index];
            const ee::Insn in = ee::decode(test.word);
            const ee::Class cls = ee::op_class(in.op);
            if (cls != ee::Class::Fpu && cls != ee::Class::Vu0Macro) continue;
            // The register fields as the architecture defines them, read straight from the word.
            const u32 fs = test.word >> 11 & 31, ft = test.word >> 16 & 31, fd = test.word >> 6 & 31;
            const u32 dest = test.word >> 21 & 15, fsf = test.word >> 21 & 3, ftf = test.word >> 23 & 3;
            for (u32 n = 0; n < std::max(options.cases, 20u); ++n) {
                Context actual;
                randomize_vu(actual, src);
                for (unsigned r = 0; r < 32; ++r) actual.fpr[r] = src.any();
                actual.fpu_acc = src.any();
                actual.fpu_acc_overflow = src.rng().below(8) == 0;
                if (actual.fpu_acc_overflow) actual.fpu_acc |= ps2f::kMaxFloat;
                actual.fcr31 = static_cast<u32>(src.rng().next()) & fpu::fcr31::kWritable;
                for (unsigned r = 1; r < 32; ++r) actual.gpr[r] = {src.rng().next(), src.rng().next()};
                if (n % 3 == 0) {  // operands near each other so cancellation and alignment are exercised
                    actual.fpr[ft] = src.partner(actual.fpr[fs]);
                    for (unsigned l = 0; l < 4; ++l) actual.vf[ft][l] = src.partner(actual.vf[fs][l]);
                }
                if (fs == 0 || ft == 0) {  // VF0 reads (0, 0, 0, 1): keep the invariant the generator relies on
                    for (unsigned l = 0; l < 4; ++l) actual.vf[0][l] = l == 3 ? 0x3F80'0000u : 0u;
                }
                Context expected = actual;
                bool known = true;
                std::optional<StopReason> expected_stop;
                const u32 rt = ft, rd = fs;
                u32 st = expected.fcr31;
                const auto fpu_binary = [&](u32 (*op)(u32, u32, u32&)) {
                    expected.fpr[fd] = op(expected.fpr[fs], expected.fpr[ft], st);
                };
                switch (in.op) {
                    case Op::ADD_S: fpu_binary(fpu::exact::add_s); break;
                    case Op::SUB_S: fpu_binary(fpu::exact::sub_s); break;
                    case Op::MUL_S: fpu_binary(fpu::exact::mul_s); break;
                    case Op::DIV_S: fpu_binary(fpu::exact::div_s); break;
                    case Op::MAX_S: fpu_binary(fpu::exact::max_s); break;
                    case Op::MIN_S: fpu_binary(fpu::exact::min_s); break;
                    case Op::RSQRT_S: fpu_binary(fpu::exact::rsqrt_s); break;
                    case Op::SQRT_S:
                        expected.fpr[fd] = fpu::exact::sqrt_s(expected.fpr[ft], st);
                        break; // the R5900 reads ft
                    case Op::ABS_S: expected.fpr[fd] = fpu::exact::abs_s(expected.fpr[fs], st); break;
                    case Op::NEG_S: expected.fpr[fd] = fpu::exact::neg_s(expected.fpr[fs], st); break;
                    case Op::MOV_S: expected.fpr[fd] = expected.fpr[fs]; break;
                    case Op::ADDA_S:
                        expected.fpu_acc = fpu::exact::add_s(expected.fpr[fs], expected.fpr[ft], st);
                        break;
                    case Op::SUBA_S:
                        expected.fpu_acc = fpu::exact::sub_s(expected.fpr[fs], expected.fpr[ft], st);
                        break;
                    case Op::MULA_S:
                        expected.fpu_acc = fpu::exact::mul_s(expected.fpr[fs], expected.fpr[ft], st);
                        break;
                    case Op::MADD_S:
                        expected.fpr[fd] = fpu::exact::madd_s(expected.fpu_acc, expected.fpr[fs], expected.fpr[ft], st, expected.fpu_acc_overflow);
                        break;
                    case Op::MSUB_S:
                        expected.fpr[fd] = fpu::exact::msub_s(expected.fpu_acc, expected.fpr[fs], expected.fpr[ft], st, expected.fpu_acc_overflow);
                        break;
                    case Op::MADDA_S:
                        expected.fpu_acc = fpu::exact::madd_s(expected.fpu_acc, expected.fpr[fs], expected.fpr[ft], st, expected.fpu_acc_overflow);
                        break;
                    case Op::MSUBA_S:
                        expected.fpu_acc = fpu::exact::msub_s(expected.fpu_acc, expected.fpr[fs], expected.fpr[ft], st, expected.fpu_acc_overflow);
                        break;
                    case Op::CVT_W_S: expected.fpr[fd] = ps2f::to_int(expected.fpr[fs], 0); break;
                    case Op::CVT_S_W: expected.fpr[fd] = ps2f::from_int(expected.fpr[fs]); break;
                    case Op::C_F_S: st = fpu::with_condition(st, false); break;
                    case Op::C_EQ_S:
                        st = fpu::with_condition(st, ps2f::equal(expected.fpr[fs], expected.fpr[ft]));
                        break;
                    case Op::C_LT_S:
                        st = fpu::with_condition(st, ps2f::less(expected.fpr[fs], expected.fpr[ft]));
                        break;
                    case Op::C_LE_S:
                        st = fpu::with_condition(st, ps2f::less_equal(expected.fpr[fs], expected.fpr[ft]));
                        break;
                    case Op::MFC1:
                        if (rt)
                            expected.gpr[rt].lo =
                                static_cast<u64>(static_cast<s64>(static_cast<s32>(expected.fpr[rd])));
                        break;
                    case Op::MTC1: expected.fpr[rd] = static_cast<u32>(expected.gpr[rt].lo); break;
                    case Op::CFC1:
                        if (rt)
                            expected.gpr[rt].lo =
                                static_cast<u64>(static_cast<s64>(static_cast<s32>(fpu::cfc1(rd, st))));
                        break;
                    case Op::CTC1: if (rd == 31) st = fpu::ctc1_status(static_cast<u32>(expected.gpr[rt].lo)); break;
                    case Op::QMFC2:
                        if (rt) {
                            expected.gpr[rt].lo =
                                static_cast<u64>(expected.vf[rd][0]) | static_cast<u64>(expected.vf[rd][1]) << 32;
                            expected.gpr[rt].hi =
                                static_cast<u64>(expected.vf[rd][2]) | static_cast<u64>(expected.vf[rd][3]) << 32;
                        }
                        break;
                    case Op::QMTC2:
                        if (rd) {
                            expected.vf[rd][0] = static_cast<u32>(expected.gpr[rt].lo);
                            expected.vf[rd][1] = static_cast<u32>(expected.gpr[rt].lo >> 32);
                            expected.vf[rd][2] = static_cast<u32>(expected.gpr[rt].hi);
                            expected.vf[rd][3] = static_cast<u32>(expected.gpr[rt].hi >> 32);
                        }
                        break;
                    // A control register the runtime does not implement stops (F-VU-CTRL): the reference stops too.
                    case Op::CFC2:
                        try {
                            const u32 value = vu0::cfc2(expected, rd, 0);
                            if (rt) expected.gpr[rt].lo = static_cast<u64>(static_cast<s64>(static_cast<s32>(value)));
                        } catch (const GuestStop& s) {
                            expected_stop = s.reason;
                        }
                        break;
                    case Op::CTC2:
                        try {
                            vu0::ctc2(expected, rd, static_cast<u32>(expected.gpr[rt].lo), 0);
                        } catch (const GuestStop& s) {
                            expected_stop = s.reason;
                        }
                        break;
                    default: known = false; break;
                }
                if (in.op == Op::ADDA_S || in.op == Op::SUBA_S || in.op == Op::MULA_S ||
                    in.op == Op::MADDA_S || in.op == Op::MSUBA_S)
                    expected.fpu_acc_overflow = (st & fpu::fcr31::O) != 0;
                expected.fcr31 = st;
                if (!known && cls == ee::Class::Vu0Macro) {
                    // VU0 arithmetic, read from the mnemonic's text rather than the Op: vmaddax is "madd",
                    // accumulator, x.
                    std::string m = ee::mnemonic(in);
                    known = true;
                    m.erase(0, 1);  // the leading v
                    static constexpr std::string_view bases[] = {"opmula", "opmsub", "madd", "msub", "mini",
                                                                 "mul",    "add",    "sub",  "max"};
                    std::string_view base;
                    for (const auto b : bases) if (m.starts_with(b)) { base = b; break; }
                    if (!base.empty()) {
                        std::string rest = m.substr(base.size());
                        const bool acc = !rest.empty() && rest[0] == 'a' && base != "opmula" && base != "opmsub";
                        if (acc) rest.erase(0, 1);
                        const char suffix = rest.empty() ? '\0' : rest[0];
                        u32 t[4];
                        if (base == "opmula" || base == "opmsub") {
                            for (unsigned l = 0; l < 4; ++l) t[l] = expected.vf[ft][l];
                        } else if (suffix == 'i') {
                            for (unsigned l = 0; l < 4; ++l) t[l] = expected.vu_i;
                        } else if (suffix == 'q') {
                            for (unsigned l = 0; l < 4; ++l) t[l] = expected.vu_q;
                        } else if (suffix >= 'w' && suffix <= 'z') {
                            const unsigned lane = suffix == 'x' ? 0 : suffix == 'y' ? 1 : suffix == 'z' ? 2 : 3;
                            for (unsigned l = 0; l < 4; ++l) t[l] = expected.vf[ft][lane];
                        } else {
                            for (unsigned l = 0; l < 4; ++l) t[l] = expected.vf[ft][l];
                        }
                        u32 s[4];
                        for (unsigned l = 0; l < 4; ++l) s[l] = expected.vf[fs][l];
                        u32* out_vec = acc ? expected.vu_acc : fd ? expected.vf[fd] : nullptr;
                        if (base == "opmula") vu0::exact::opmula(expected, s, t);
                        else if (base == "opmsub") vu0::exact::opmsub(expected, fd ? expected.vf[fd] : nullptr, s, t);
                        else if (base == "max" || base == "mini") {
                            for (unsigned l = 0; l < 4; ++l)
                                if (dest & (8 >> l) && out_vec)
                                    out_vec[l] = base == "max" ? max_reference(s[l], t[l]) : min_reference(s[l], t[l]);
                        } else {
                            const vu0::Fmac kind = base == "add"    ? vu0::Fmac::Add
                                                   : base == "sub"  ? vu0::Fmac::Sub
                                                   : base == "mul"  ? vu0::Fmac::Mul
                                                   : base == "madd" ? vu0::Fmac::Madd
                                                                    : vu0::Fmac::Msub;
                            vu0::exact::fmac(expected, kind, out_vec, s, t, static_cast<u8>(dest));
                        }
                    } else {
                        known = true;
                        const auto write_ft = [&](auto&& lane) {
                            if (ft)
                                for (unsigned l = 0; l < 4; ++l)
                                    if (dest & (8 >> l)) expected.vf[ft][l] = lane(l);
                        };
                        switch (in.op) {
                            case Op::VMOVE: write_ft([&](unsigned l) { return expected.vf[fs][l]; }); break;
                            case Op::VMR32: write_ft([&](unsigned l) { return actual.vf[fs][(l + 1) & 3]; }); break;
                            case Op::VABS:
                                write_ft([&](unsigned l) { return expected.vf[fs][l] & 0x7FFF'FFFFu; });
                                break;
                            case Op::VITOF0: case Op::VITOF4: case Op::VITOF12: case Op::VITOF15: {
                                const unsigned bits = in.op == Op::VITOF0    ? 0
                                                      : in.op == Op::VITOF4  ? 4
                                                      : in.op == Op::VITOF12 ? 12
                                                                             : 15;
                                write_ft([&](unsigned l) {
                                    const u32 v = ps2f::from_int(expected.vf[fs][l]);
                                    return (v & 0x7FFF'FFFFu) ? v - (bits << 23) : v;
                                });
                                break;
                            }
                            case Op::VFTOI0: case Op::VFTOI4: case Op::VFTOI12: case Op::VFTOI15: {
                                const unsigned bits = in.op == Op::VFTOI0    ? 0
                                                      : in.op == Op::VFTOI4  ? 4
                                                      : in.op == Op::VFTOI12 ? 12
                                                                             : 15;
                                write_ft([&](unsigned l) { return ps2f::to_int(expected.vf[fs][l], bits); });
                                break;
                            }
                            case Op::VCLIPw: vu0::vclip(expected, expected.vf[fs], expected.vf[ft][3]); break;
                            case Op::VDIV: vu0::vdiv(expected, expected.vf[fs][fsf], expected.vf[ft][ftf]); break;
                            case Op::VSQRT: vu0::vsqrt(expected, expected.vf[ft][ftf]); break;
                            case Op::VRSQRT: vu0::vrsqrt(expected, expected.vf[fs][fsf], expected.vf[ft][ftf]); break;
                            case Op::VNOP: case Op::VWAITQ: break;
                            case Op::VIADD:
                                if (fd) expected.vi[fd] = static_cast<u16>(expected.vi[fs] + expected.vi[ft]);
                                break;
                            case Op::VISUB:
                                if (fd) expected.vi[fd] = static_cast<u16>(expected.vi[fs] - expected.vi[ft]);
                                break;
                            case Op::VIAND: if (fd) expected.vi[fd] = expected.vi[fs] & expected.vi[ft]; break;
                            case Op::VIOR: if (fd) expected.vi[fd] = expected.vi[fs] | expected.vi[ft]; break;
                            case Op::VIADDI:
                                if (ft) expected.vi[ft] = static_cast<u16>(expected.vi[fs] + in.imm);
                                break;
                            case Op::VMTIR: if (ft) expected.vi[ft] = static_cast<u16>(expected.vf[fs][fsf]); break;
                            case Op::VMFIR:
                                write_ft([&](unsigned) {
                                    return static_cast<u32>(static_cast<s32>(static_cast<s16>(expected.vi[fs])));
                                });
                                break;
                            default: known = false; break;
                        }
                    }
                }
                if (!known) {
                    findings.add({test.name, "", "no reference for this form", ""});
                    ++forms.mismatches;
                    break;
                }
                std::optional<StopReason> actual_stop;
                try {
                    run_guest(actual, test.function);
                } catch (const GuestStop& s) {
                    actual_stop = s.reason;
                }
                ++forms.cases;
                if (expected_stop || actual_stop) {
                    if (expected_stop != actual_stop) {
                        ++forms.mismatches;
                        findings.add(
                            {test.name, std::format("word 0x{:08x}", test.word),
                             actual_stop ? std::format("stopped: {}", stop_reason_name(*actual_stop)) : "ran",
                             expected_stop ? std::format("stopped: {}", stop_reason_name(*expected_stop)) : "ran"});
                    }
                    continue;
                }
                std::string diff = vu_difference(actual, expected, guest_tests::kExactFlags);
                if (diff.empty())
                    for (unsigned r = 0; r < 32 && diff.empty(); ++r)
                        if (actual.fpr[r] != expected.fpr[r])
                            diff = std::format("$f{}: {} vs {}", r, f(actual.fpr[r]), f(expected.fpr[r]));
                if (diff.empty() && actual.fpu_acc_overflow != expected.fpu_acc_overflow) diff = "FPU accumulator overflow latch differs";
                if (diff.empty() && actual.fpu_acc != expected.fpu_acc)
                    diff = std::format("FPU ACC: {} vs {}", f(actual.fpu_acc), f(expected.fpu_acc));
                // Without exact flags only the condition bit is kept: nothing reads the cause and sticky bits.
                const u32 fcr_mask = guest_tests::kExactFlags ? ~0u : fpu::fcr31::C;
                if (diff.empty() && ((actual.fcr31 ^ expected.fcr31) & fcr_mask) != 0)
                    diff = std::format("FCR31: {} vs {}", f(actual.fcr31), f(expected.fcr31));
                if (!diff.empty()) {
                    ++forms.mismatches;
                    findings.add({test.name, std::format("word 0x{:08x}", test.word), diff,
                                  "the model with the word's fields read independently"});
                }
            }
        }
        rows.push_back(std::move(forms));
    }
#endif

    // ---- the report ----
    const EeImage image = load_executable(paths);
    const ee::Analysis analysis(image);
    std::map<std::string, std::pair<u32, Rules>> reached;  // form -> sites, rules
    for (u32 a = analysis.code_start(); a < analysis.code_end(); a += 4) {
        if (!analysis.is_code(a)) continue;
        const ee::Insn in = ee::decode(image.word(a));
        const ee::Class cls = ee::op_class(in.op);
        if (cls != ee::Class::Fpu && cls != ee::Class::Vu0Macro) continue;
        auto& entry = reached[ee::mnemonic(in)];
        ++entry.first;
        entry.second = rules_for(in.op);
    }
    std::map<std::string, std::set<std::string>> triggered;  // UNVERIFIED rule -> forms
    u64 total_sites = 0;
    for (const auto& [form, info] : reached) {
        total_sites += info.first;
        for (const std::string& rule : info.second)
            if (is_unverified(rule)) triggered[rule].insert(form);
    }

    out.key("checks").begin_array();
    u64 total_cases = 0, total_mismatches = 0;
    for (const CheckRow& row : rows) {
        total_cases += row.cases;
        total_mismatches += row.mismatches;
        out.begin_object().field("check", row.name).field("cases", row.cases).field("mismatches", row.mismatches);
        out.field("reference", row.reference);
        out.key("rules").begin_array();
        for (const std::string& r : row.rules) out.value(r);
        out.end_array().end_object();
    }
    out.end_array();
    out.field("cases", total_cases);
    out.key("lane_coverage").begin_object();
    for (const auto& [name, count] : lane_coverage) out.field(name, count);
    out.end_object();
    out.key("division_rounding").begin_object();
    out.field("in_range_quotients", division_cases).field("differ_from_truncation", division_differs);
    out.end_object();
    out.key("rule_status").begin_object();
    for (const auto& [rule, status] : rule_status()) out.field(rule, status);
    out.end_object();
    out.key("reached_forms").begin_object();
    out.field("sites", total_sites).field("forms", reached.size());
    out.end_object();
    out.key("unverified_rules_the_games_code_can_trigger").begin_object();
    for (const auto& [rule, forms] : triggered) {
        u64 sites = 0;
        for (const std::string& form : forms) sites += reached.at(form).first;
        out.key(rule).begin_object().field("status", rule_status().at(rule)).field("reached_sites", sites);
        out.key("forms").begin_array();
        for (const std::string& form : forms) out.value(form);
        out.end_array().end_object();
    }
    out.end_object();
    out.field("mismatches", total_mismatches);
    findings.write(out, "first_mismatches");
    return findings.count();
}

}  // namespace p3fes
