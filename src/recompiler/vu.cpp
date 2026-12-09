#include "recompiler/vu.h"

namespace p3fes::vu {

namespace {

constexpr std::string_view kUpperText[] = {
#define P3FES_X(name, text) text,
    P3FES_VU_UPPER_OPS(P3FES_X)
#undef P3FES_X
};
constexpr std::string_view kLowerText[] = {
#define P3FES_X(name, text) text,
    P3FES_VU_LOWER_OPS(P3FES_X)
#undef P3FES_X
};
static_assert(std::size(kUpperText) == static_cast<size_t>(Upper::Count));
static_assert(std::size(kLowerText) == static_cast<size_t>(Lower::Count));

using U = Upper;
using L = Lower;
constexpr U UI = U::UInvalid;
constexpr L LI = L::LInvalid;

constexpr Upper kUpper[64] = {
    U::ADDbc,  U::ADDbc,  U::ADDbc,  U::ADDbc,  U::SUBbc,  U::SUBbc,  U::SUBbc,  U::SUBbc,
    U::MADDbc, U::MADDbc, U::MADDbc, U::MADDbc, U::MSUBbc, U::MSUBbc, U::MSUBbc, U::MSUBbc,
    U::MAXbc,  U::MAXbc,  U::MAXbc,  U::MAXbc,  U::MINIbc, U::MINIbc, U::MINIbc, U::MINIbc,
    U::MULbc,  U::MULbc,  U::MULbc,  U::MULbc,  U::MULq,   U::MAXi,   U::MULi,   U::MINIi,
    U::ADDq,   U::MADDq,  U::ADDi,   U::MADDi,  U::SUBq,   U::MSUBq,  U::SUBi,   U::MSUBi,
    U::ADD,    U::MADD,   U::MUL,    U::MAX,    U::SUB,    U::MSUB,   U::OPMSUB, U::MINI,
    UI, UI, UI, UI, UI, UI, UI, UI, UI, UI, UI, UI, UI, UI, UI, UI,  // 0x3c-0x3f: kUpperSpecial
};

constexpr Upper kUpperSpecial[48] = {
    U::ADDAbc,  U::ADDAbc,  U::ADDAbc,  U::ADDAbc,  U::SUBAbc,  U::SUBAbc,  U::SUBAbc,  U::SUBAbc,
    U::MADDAbc, U::MADDAbc, U::MADDAbc, U::MADDAbc, U::MSUBAbc, U::MSUBAbc, U::MSUBAbc, U::MSUBAbc,
    U::ITOF0,   U::ITOF4,   U::ITOF12,  U::ITOF15,  U::FTOI0,   U::FTOI4,   U::FTOI12,  U::FTOI15,
    U::MULAbc,  U::MULAbc,  U::MULAbc,  U::MULAbc,  U::MULAq,   U::ABS,     U::MULAi,   U::CLIP,
    U::ADDAq,   U::MADDAq,  U::ADDAi,   U::MADDAi,  U::SUBAq,   U::MSUBAq,  U::SUBAi,   U::MSUBAi,
    U::ADDA,    U::MADDA,   U::MULA,    UI,         U::SUBA,    U::MSUBA,   U::OPMULA,  U::NOP,
};

constexpr Lower kLowerSpecial[128] = {
    // 0x00-0x2f reserved
    LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI,
    LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI,
    L::MOVE,  L::MR32,  LI,       LI,       L::LQI,    L::SQI,    L::LQD,   L::SQD,     // 0x30
    L::DIV,   L::SQRT,  L::RSQRT, L::WAITQ, L::MTIR,   L::MFIR,   L::ILWR,  L::ISWR,    // 0x38
    L::RNEXT, L::RGET,  L::RINIT, L::RXOR,  LI,        LI,        LI,       LI,         // 0x40
    LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI,                     // 0x48-0x57
    LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI, LI,                                     // 0x58-0x63
    L::MFP,   LI,       LI,       LI,       L::XTOP,   L::XITOP,  LI,       LI,         // 0x64
    LI,       LI,       LI,       LI,                                                   // 0x6c below
};

Lower lower_special(u32 index) {
    switch (index) {
        case 0x6c: return L::XGKICK;
        case 0x70: return L::ESADD;
        case 0x71: return L::ERSADD;
        case 0x72: return L::ELENG;
        case 0x73: return L::ERLENG;
        case 0x74: return L::EATANxy;
        case 0x75: return L::EATANxz;
        case 0x76: return L::ESUM;
        case 0x78: return L::ESQRT;
        case 0x79: return L::ERSQRT;
        case 0x7a: return L::ERCPR;
        case 0x7b: return L::WAITP;
        case 0x7c: return L::ESIN;
        case 0x7d: return L::EATAN;
        case 0x7e: return L::EEXP;
        default: return index < 0x6c ? kLowerSpecial[index] : LI;
    }
}

Lower decode_lower(u32 w) {
    switch (w >> 25) {
        case 0x00: return L::LQ;
        case 0x01: return L::SQ;
        case 0x04: return L::ILW;
        case 0x05: return L::ISW;
        case 0x08: return L::IADDIU;
        case 0x09: return L::ISUBIU;
        case 0x10: return L::FCEQ;
        case 0x11: return L::FCSET;
        case 0x12: return L::FCAND;
        case 0x13: return L::FCOR;
        case 0x14: return L::FSEQ;
        case 0x15: return L::FSSET;
        case 0x16: return L::FSAND;
        case 0x17: return L::FSOR;
        case 0x18: return L::FMEQ;
        case 0x1a: return L::FMAND;
        case 0x1b: return L::FMOR;
        case 0x1c: return L::FCGET;
        case 0x20: return L::B;
        case 0x21: return L::BAL;
        case 0x24: return L::JR;
        case 0x25: return L::JALR;
        case 0x28: return L::IBEQ;
        case 0x29: return L::IBNE;
        case 0x2c: return L::IBLTZ;
        case 0x2d: return L::IBGTZ;
        case 0x2e: return L::IBLEZ;
        case 0x2f: return L::IBGEZ;
        case 0x40: {
            switch (w & 63) {
                case 0x30: return L::IADD;
                case 0x31: return L::ISUB;
                case 0x32: return L::IADDI;
                case 0x34: return L::IAND;
                case 0x35: return L::IOR;
                case 0x3c: case 0x3d: case 0x3e: case 0x3f: return lower_special(((w >> 6) & 31) << 2 | (w & 3));
                default: return LI;
            }
        }
        default: return LI;
    }
}

bool upper_has_bc(Upper op) {
    switch (op) {
        case U::ADDbc: case U::SUBbc: case U::MADDbc: case U::MSUBbc: case U::MAXbc: case U::MINIbc: case U::MULbc:
        case U::ADDAbc: case U::SUBAbc: case U::MADDAbc: case U::MSUBAbc: case U::MULAbc:
            return true;
        default: return false;
    }
}

std::string dest_text(u32 w) {
    std::string s = ".";
    if (w & (1u << 24)) s += 'x';
    if (w & (1u << 23)) s += 'y';
    if (w & (1u << 22)) s += 'z';
    if (w & (1u << 21)) s += 'w';
    return s;
}

s32 sext(u32 v, unsigned bits) {
    const u32 m = 1u << (bits - 1);
    return static_cast<s32>((v ^ m) - m);
}

}  // namespace

Pair decode(u32 lower_word, u32 upper_word) {
    Pair p;
    p.lower_word = lower_word;
    p.upper_word = upper_word;
    p.i = (upper_word >> 31) & 1;
    p.e = (upper_word >> 30) & 1;
    p.m = (upper_word >> 29) & 1;
    p.d = (upper_word >> 28) & 1;
    p.t = (upper_word >> 27) & 1;
    const u32 f = upper_word & 63;
    if (f >= 0x3c) {
        const u32 index = ((upper_word >> 6) & 31) << 2 | (upper_word & 3);
        p.upper = index < std::size(kUpperSpecial) ? kUpperSpecial[index] : UI;
        p.upper_bc = static_cast<u8>(index & 3);
    } else {
        p.upper = kUpper[f];
        p.upper_bc = static_cast<u8>(f & 3);
    }
    p.lower = p.i ? L::LoiImmediate : decode_lower(lower_word);
    return p;
}

std::string upper_mnemonic(const Pair& p) {
    std::string text(kUpperText[static_cast<size_t>(p.upper)]);
    if (upper_has_bc(p.upper)) text += "xyzw"[p.upper_bc];
    return text;
}

std::string_view lower_mnemonic(Lower op) { return kLowerText[static_cast<size_t>(op)]; }

bool lower_is_branch(Lower op) {
    switch (op) {
        case L::B: case L::BAL: case L::JR: case L::JALR: case L::IBEQ: case L::IBNE: case L::IBLTZ: case L::IBGTZ:
        case L::IBLEZ: case L::IBGEZ:
            return true;
        default: return false;
    }
}

s32 branch_offset(const Pair& p) { return sext(p.lower_word & 0x7ff, 11); }

std::string disassemble(const Pair& p, u32 index) {
    const u32 u = p.upper_word;
    const u32 l = p.lower_word;
    std::string flags;
    if (p.i) flags += "[I]";
    if (p.e) flags += "[E]";
    if (p.m) flags += "[M]";
    if (p.d) flags += "[D]";
    if (p.t) flags += "[T]";

    std::string up;
    if (p.upper == U::UInvalid) {
        up = std::format(".word 0x{:08x}", u);
    } else if (p.upper == U::NOP) {
        up = "nop";
    } else {
        const unsigned ft = (u >> 16) & 31, fs = (u >> 11) & 31, fd = (u >> 6) & 31;
        const std::string m = upper_mnemonic(p) + dest_text(u);
        const std::string_view base = kUpperText[static_cast<size_t>(p.upper)];
        const bool acc = base.size() >= 4 && (base.starts_with("adda") || base.starts_with("suba") ||
                                              base.starts_with("madda") || base.starts_with("msuba") ||
                                              base.starts_with("mula") || base == "opmula");
        if (p.upper == U::ABS || (p.upper >= U::ITOF0 && p.upper <= U::FTOI15)) {
            up = std::format("{} vf{}, vf{}", m, ft, fs);
        } else if (p.upper == U::CLIP) {
            up = std::format("clipw.xyz vf{}, vf{}w", fs, ft);
        } else {
            std::string third;
            if (upper_has_bc(p.upper)) third = std::format("vf{}{}", ft, "xyzw"[p.upper_bc]);
            else if (base.ends_with('q')) third = "Q";
            else if (p.upper != U::MINI && base.ends_with('i')) third = "I";
            else third = std::format("vf{}", ft);
            up = std::format("{} {}, vf{}, {}", m, acc ? std::string("ACC") : std::format("vf{}", fd), fs, third);
        }
    }

    std::string lo;
    const unsigned ft = (l >> 16) & 31, fs = (l >> 11) & 31, imm5 = (l >> 6) & 31;
    const unsigned it = ft & 15, is = fs & 15, id = imm5 & 15;
    switch (p.lower) {
        case L::LoiImmediate: {
            const u32 exp = (l >> 23) & 255;
            lo = exp == 255 || (exp == 0 && (l & 0x7fffff)) ? std::format("loi 0x{:08x}", l)
                                                            : std::format("loi {}", std::bit_cast<float>(l));
            break;
        }
        case L::LInvalid: lo = std::format(".word 0x{:08x}", l); break;
        case L::MOVE:
            lo = (l == 0x8000033c) ? std::string("nop") : std::format("move{} vf{}, vf{}", dest_text(l), ft, fs);
            break;
        case L::B: case L::BAL:
            lo = std::format("{} {}0x{:x}", lower_mnemonic(p.lower), p.lower == L::BAL ? std::format("vi{}, ", it) : "",
                             (index + 1 + branch_offset(p)) * 8);
            break;
        case L::IBEQ: case L::IBNE:
            lo = std::format("{} vi{}, vi{}, 0x{:x}", lower_mnemonic(p.lower), it, is,
                             (index + 1 + branch_offset(p)) * 8);
            break;
        case L::IBLTZ: case L::IBGTZ: case L::IBLEZ: case L::IBGEZ:
            lo = std::format("{} vi{}, 0x{:x}", lower_mnemonic(p.lower), is, (index + 1 + branch_offset(p)) * 8);
            break;
        case L::JR: lo = std::format("jr vi{}", is); break;
        case L::JALR: lo = std::format("jalr vi{}, vi{}", it, is); break;
        case L::XGKICK: lo = std::format("xgkick vi{}", is); break;
        case L::XTOP: case L::XITOP: lo = std::format("{} vi{}", lower_mnemonic(p.lower), it); break;
        case L::IADD: case L::ISUB: case L::IAND: case L::IOR:
            lo = std::format("{} vi{}, vi{}, vi{}", lower_mnemonic(p.lower), id, is, it);
            break;
        case L::IADDI: lo = std::format("iaddi vi{}, vi{}, {}", it, is, sext(imm5, 5)); break;
        case L::IADDIU: case L::ISUBIU:
            lo = std::format("{} vi{}, vi{}, 0x{:x}", lower_mnemonic(p.lower), it, is,
                             ((l >> 10) & 0x7800) | (l & 0x7ff));
            break;
        case L::LQ: lo = std::format("lq{} vf{}, {}(vi{})", dest_text(l), ft, sext(l & 0x7ff, 11), is); break;
        case L::SQ: lo = std::format("sq{} vf{}, {}(vi{})", dest_text(l), fs, sext(l & 0x7ff, 11), it); break;
        case L::ILW: case L::ISW:
            lo = std::format("{}{} vi{}, {}(vi{})", lower_mnemonic(p.lower), dest_text(l), it, sext(l & 0x7ff, 11), is);
            break;
        default: lo = std::format("{} (0x{:08x})", lower_mnemonic(p.lower), l); break;
    }
    return std::format("{:<36} {}{}", up, lo, flags.empty() ? "" : " " + flags);
}

}  // namespace p3fes::vu
