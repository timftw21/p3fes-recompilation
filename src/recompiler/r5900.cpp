#include "recompiler/r5900.h"

namespace p3fes::ee {

namespace {

struct OpInfo {
    std::string_view text;
    Class cls;
};

constexpr OpInfo kOps[] = {
#define P3FES_X(name, text, cls) {text, Class::cls},
    P3FES_EE_OPS(P3FES_X)
#undef P3FES_X
};
static_assert(std::size(kOps) == static_cast<size_t>(Op::Count));

constexpr Op I = Op::Invalid;

constexpr Op kSpecial[64] = {
    Op::SLL,  I,         Op::SRL,  Op::SRA,  Op::SLLV,    I,       Op::SRLV,   Op::SRAV,
    Op::JR,   Op::JALR,  Op::MOVZ, Op::MOVN, Op::SYSCALL, Op::BREAK, I,        Op::SYNC,
    Op::MFHI, Op::MTHI,  Op::MFLO, Op::MTLO, Op::DSLLV,   I,       Op::DSRLV,  Op::DSRAV,
    Op::MULT, Op::MULTU, Op::DIV,  Op::DIVU, I,           I,       I,          I,
    Op::ADD,  Op::ADDU,  Op::SUB,  Op::SUBU, Op::AND,     Op::OR,  Op::XOR,    Op::NOR,
    Op::MFSA, Op::MTSA,  Op::SLT,  Op::SLTU, Op::DADD,    Op::DADDU, Op::DSUB, Op::DSUBU,
    Op::TGE,  Op::TGEU,  Op::TLT,  Op::TLTU, Op::TEQ,     I,       Op::TNE,    I,
    Op::DSLL, I,         Op::DSRL, Op::DSRA, Op::DSLL32,  I,       Op::DSRL32, Op::DSRA32,
};

constexpr Op kRegimm[32] = {
    Op::BLTZ,   Op::BGEZ,   Op::BLTZL,   Op::BGEZL,   I,         I,         I, I,
    Op::TGEI,   Op::TGEIU,  Op::TLTI,    Op::TLTIU,   Op::TEQI,  I,         Op::TNEI, I,
    Op::BLTZAL, Op::BGEZAL, Op::BLTZALL, Op::BGEZALL, I,         I,         I, I,
    Op::MTSAB,  Op::MTSAH,  I,           I,           I,         I,         I, I,
};

constexpr Op kPrimary[64] = {
    I,          I,           Op::J,      Op::JAL,   Op::BEQ,   Op::BNE,   Op::BLEZ,  Op::BGTZ,
    Op::ADDI,   Op::ADDIU,   Op::SLTI,   Op::SLTIU, Op::ANDI,  Op::ORI,   Op::XORI,  Op::LUI,
    I,          I,           I,          I,         Op::BEQL,  Op::BNEL,  Op::BLEZL, Op::BGTZL,
    Op::DADDI,  Op::DADDIU,  Op::LDL,    Op::LDR,   I,         I,         Op::LQ,    Op::SQ,
    Op::LB,     Op::LH,      Op::LWL,    Op::LW,    Op::LBU,   Op::LHU,   Op::LWR,   Op::LWU,
    Op::SB,     Op::SH,      Op::SWL,    Op::SW,    Op::SDL,   Op::SDR,   Op::SWR,   Op::CACHE,
    I,          Op::LWC1,    I,          Op::PREF,  I,         I,         Op::LQC2,  Op::LD,
    I,          Op::SWC1,    I,          I,         I,         I,         Op::SQC2,  Op::SD,
};

constexpr Op kMmi[64] = {
    Op::MADD,  Op::MADDU,  I,        I,         Op::PLZCW, I,         I,         I,
    I,         I,          I,        I,         I,         I,         I,         I,  // 0x08 MMI0, 0x09 MMI2
    Op::MFHI1, Op::MTHI1,  Op::MFLO1, Op::MTLO1, I,        I,         I,         I,
    Op::MULT1, Op::MULTU1, Op::DIV1, Op::DIVU1, I,         I,         I,         I,
    Op::MADD1, Op::MADDU1, I,        I,         I,         I,         I,         I,
    I,         I,          I,        I,         I,         I,         I,         I,  // 0x28 MMI1, 0x29 MMI3
    I,         I,          I,        I,         Op::PSLLH, I,         Op::PSRLH, Op::PSRAH,  // 0x30 PMFHL, 0x31 PMTHL
    I,         I,          I,        I,         Op::PSLLW, I,         Op::PSRLW, Op::PSRAW,
};

constexpr Op kMmi0[32] = {
    Op::PADDW,  Op::PSUBW,  Op::PCGTW,  Op::PMAXW, Op::PADDH,  Op::PSUBH,  Op::PCGTH,  Op::PMAXH,
    Op::PADDB,  Op::PSUBB,  Op::PCGTB,  I,         I,          I,          I,          I,
    Op::PADDSW, Op::PSUBSW, Op::PEXTLW, Op::PPACW, Op::PADDSH, Op::PSUBSH, Op::PEXTLH, Op::PPACH,
    Op::PADDSB, Op::PSUBSB, Op::PEXTLB, Op::PPACB, I,          I,          Op::PEXT5,  Op::PPAC5,
};

constexpr Op kMmi1[32] = {
    I,          Op::PABSW,  Op::PCEQW,  Op::PMINW, Op::PADSBH, Op::PABSH,  Op::PCEQH,  Op::PMINH,
    I,          I,          Op::PCEQB,  I,         I,          I,          I,          I,
    Op::PADDUW, Op::PSUBUW, Op::PEXTUW, I,         Op::PADDUH, Op::PSUBUH, Op::PEXTUH, I,
    Op::PADDUB, Op::PSUBUB, Op::PEXTUB, Op::QFSRV, I,          I,          I,          I,
};

constexpr Op kMmi2[32] = {
    Op::PMADDW, I,          Op::PSLLVW, Op::PSRLVW, Op::PMSUBW, I,          I,          I,
    Op::PMFHI,  Op::PMFLO,  Op::PINTH,  I,          Op::PMULTW, Op::PDIVW,  Op::PCPYLD, I,
    Op::PMADDH, Op::PHMADH, Op::PAND,   Op::PXOR,   Op::PMSUBH, Op::PHMSBH, I,          I,
    I,          I,          Op::PEXEH,  Op::PREVH,  Op::PMULTH, Op::PDIVBW, Op::PEXEW,  Op::PROT3W,
};

constexpr Op kMmi3[32] = {
    Op::PMADDUW, I,         I,          Op::PSRAVW, I,          I,          I,          I,
    Op::PMTHI,   Op::PMTLO, Op::PINTEH, I,          Op::PMULTUW, Op::PDIVUW, Op::PCPYUD, I,
    I,           I,         Op::POR,    Op::PNOR,   I,          I,          I,          I,
    I,           I,         Op::PEXCH,  Op::PCPYH,  I,          I,          Op::PEXCW,  I,
};

constexpr Op kFpuS[64] = {
    Op::ADD_S,  Op::SUB_S,  Op::MUL_S,  Op::DIV_S, Op::SQRT_S, Op::ABS_S,  Op::MOV_S,   Op::NEG_S,
    I,          I,          I,          I,         I,          I,          I,           I,
    I,          I,          I,          I,         I,          I,          Op::RSQRT_S, I,
    Op::ADDA_S, Op::SUBA_S, Op::MULA_S, I,         Op::MADD_S, Op::MSUB_S, Op::MADDA_S, Op::MSUBA_S,
    I,          I,          I,          I,         Op::CVT_W_S, I,         I,           I,
    Op::MAX_S,  Op::MIN_S,  I,          I,         I,          I,          I,           I,
    Op::C_F_S,  I,          Op::C_EQ_S, I,         Op::C_LT_S, I,          Op::C_LE_S,  I,
    I,          I,          I,          I,         I,          I,          I,           I,
};

// VU0 macro, special1 (function field below 0x3c).
constexpr Op kVuSpecial1[64] = {
    Op::VADDbc,  Op::VADDbc,  Op::VADDbc,  Op::VADDbc,  Op::VSUBbc,  Op::VSUBbc,  Op::VSUBbc,  Op::VSUBbc,
    Op::VMADDbc, Op::VMADDbc, Op::VMADDbc, Op::VMADDbc, Op::VMSUBbc, Op::VMSUBbc, Op::VMSUBbc, Op::VMSUBbc,
    Op::VMAXbc,  Op::VMAXbc,  Op::VMAXbc,  Op::VMAXbc,  Op::VMINIbc, Op::VMINIbc, Op::VMINIbc, Op::VMINIbc,
    Op::VMULbc,  Op::VMULbc,  Op::VMULbc,  Op::VMULbc,  Op::VMULq,   Op::VMAXi,   Op::VMULi,   Op::VMINIi,
    Op::VADDq,   Op::VMADDq,  Op::VADDi,   Op::VMADDi,  Op::VSUBq,   Op::VMSUBq,  Op::VSUBi,   Op::VMSUBi,
    Op::VADD,    Op::VMADD,   Op::VMUL,    Op::VMAX,    Op::VSUB,    Op::VMSUB,   Op::VOPMSUB, Op::VMINI,
    Op::VIADD,   Op::VISUB,   Op::VIADDI,  I,           Op::VIAND,   Op::VIOR,    I,           I,
    Op::VCALLMS, Op::VCALLMSR, I,          I,           I,           I,           I,           I,
};

// VU0 macro, special2 (function field 0x3c-0x3f), indexed by (bits 10-6) << 2 | bits 1-0.
constexpr Op kVuSpecial2[128] = {
    Op::VADDAbc,  Op::VADDAbc,  Op::VADDAbc,  Op::VADDAbc,  Op::VSUBAbc,  Op::VSUBAbc,  Op::VSUBAbc,  Op::VSUBAbc,
    Op::VMADDAbc, Op::VMADDAbc, Op::VMADDAbc, Op::VMADDAbc, Op::VMSUBAbc, Op::VMSUBAbc, Op::VMSUBAbc, Op::VMSUBAbc,
    Op::VITOF0,   Op::VITOF4,   Op::VITOF12,  Op::VITOF15,  Op::VFTOI0,   Op::VFTOI4,   Op::VFTOI12,  Op::VFTOI15,
    Op::VMULAbc,  Op::VMULAbc,  Op::VMULAbc,  Op::VMULAbc,  Op::VMULAq,   Op::VABS,     Op::VMULAi,   Op::VCLIPw,
    Op::VADDAq,   Op::VMADDAq,  Op::VADDAi,   Op::VMADDAi,  Op::VSUBAq,   Op::VMSUBAq,  Op::VSUBAi,   Op::VMSUBAi,
    Op::VADDA,    Op::VMADDA,   Op::VMULA,    I,            Op::VSUBA,    Op::VMSUBA,   Op::VOPMULA,  Op::VNOP,
    Op::VMOVE,    Op::VMR32,    I,            I,            Op::VLQI,     Op::VSQI,     Op::VLQD,     Op::VSQD,
    Op::VDIV,     Op::VSQRT,    Op::VRSQRT,   Op::VWAITQ,   Op::VMTIR,    Op::VMFIR,    Op::VILWR,    Op::VISWR,
    Op::VRNEXT,   Op::VRGET,    Op::VRINIT,   Op::VRXOR,
    // The rest are reserved (Op::Invalid is 0).
};
static_assert(Op::Invalid == Op{});

bool vu_has_bc(Op op) {
    switch (op) {
        case Op::VADDbc: case Op::VSUBbc: case Op::VMADDbc: case Op::VMSUBbc: case Op::VMAXbc: case Op::VMINIbc:
        case Op::VMULbc: case Op::VADDAbc: case Op::VSUBAbc: case Op::VMADDAbc: case Op::VMSUBAbc: case Op::VMULAbc:
            return true;
        default: return false;
    }
}

Insn decode_cop2(Insn in) {
    const u32 w = in.word;
    if (!(in.rs & 0x10)) {
        switch (in.rs) {
            case 0x01: in.op = Op::QMFC2; break;
            case 0x02: in.op = Op::CFC2; break;
            case 0x05: in.op = Op::QMTC2; break;
            case 0x06: in.op = Op::CTC2; break;
            case 0x08: {
                constexpr Op bc[4] = {Op::BC2F, Op::BC2T, Op::BC2FL, Op::BC2TL};
                if (in.rt < 4) in.op = bc[in.rt];
                return in;
            }
            default: return in;
        }
        in.interlock = (w & 1) != 0;
        // Bits 10-1 are zero in every transfer.
        if (w & 0x7fe) in.op = Op::Invalid;
        return in;
    }
    in.dest = static_cast<u8>((w >> 21) & 15);
    const u32 funct = w & 63;
    if (funct < 0x3c) {
        in.op = kVuSpecial1[funct];
        in.bc = static_cast<u8>(funct & 3);
    } else {
        const u32 index = ((w >> 6) & 31) << 2 | (w & 3);
        in.op = kVuSpecial2[index];
        in.bc = static_cast<u8>(index & 3);
    }
    if (in.op == Op::VIADDI) {
        const s32 imm5 = static_cast<s32>((w >> 6) & 31);
        in.imm = imm5 >= 16 ? imm5 - 32 : imm5;
    } else if (in.op == Op::VCALLMS) {
        in.uimm = (w >> 6) & 0x7fff;  // instruction index in VU0 micro memory
    }
    return in;
}

}  // namespace

Insn decode(u32 word) {
    Insn in;
    in.word = word;
    in.rs = static_cast<u8>((word >> 21) & 31);
    in.rt = static_cast<u8>((word >> 16) & 31);
    in.rd = static_cast<u8>((word >> 11) & 31);
    in.sa = static_cast<u8>((word >> 6) & 31);
    in.imm = static_cast<s16>(word & 0xffff);
    in.uimm = word & 0xffff;
    in.target26 = word & 0x03ffffff;
    const u32 opcode = word >> 26;
    const u32 funct = word & 63;

    switch (opcode) {
        case 0x00:
            in.op = kSpecial[funct];
            if (in.op == Op::SYNC) {
                if ((word & 0x03fff800) != 0 || (in.sa != 0 && in.sa != 0x10)) in.op = Op::Invalid;
                else if (in.sa == 0x10) in.op = Op::SYNC_P;
            } else if ((in.op == Op::JR || in.op == Op::JALR) && in.rt != 0) {
                in.op = Op::Invalid;
            } else if (in.op == Op::JR && in.rd != 0) {
                in.op = Op::Invalid;
            }
            return in;
        case 0x01: in.op = kRegimm[in.rt]; return in;
        case 0x10:  // COP0
            switch (in.rs) {
                case 0x00: in.op = Op::MFC0; return in;
                case 0x04: in.op = Op::MTC0; return in;
                case 0x08: {
                    constexpr Op bc[4] = {Op::BC0F, Op::BC0T, Op::BC0FL, Op::BC0TL};
                    if (in.rt < 4) in.op = bc[in.rt];
                    return in;
                }
                case 0x10:
                    switch (funct) {
                        case 0x01: in.op = Op::TLBR; break;
                        case 0x02: in.op = Op::TLBWI; break;
                        case 0x06: in.op = Op::TLBWR; break;
                        case 0x08: in.op = Op::TLBP; break;
                        case 0x18: in.op = Op::ERET; break;
                        case 0x38: in.op = Op::EI; break;
                        case 0x39: in.op = Op::DI; break;
                        default: break;
                    }
                    return in;
                default: return in;
            }
        case 0x11:  // COP1
            switch (in.rs) {
                case 0x00: in.op = Op::MFC1; return in;
                case 0x02: in.op = Op::CFC1; return in;
                case 0x04: in.op = Op::MTC1; return in;
                case 0x06: in.op = Op::CTC1; return in;
                case 0x08: {
                    constexpr Op bc[4] = {Op::BC1F, Op::BC1T, Op::BC1FL, Op::BC1TL};
                    if (in.rt < 4) in.op = bc[in.rt];
                    return in;
                }
                case 0x10: in.op = kFpuS[funct]; return in;
                case 0x14: in.op = funct == 0x20 ? Op::CVT_S_W : Op::Invalid; return in;
                default: return in;
            }
        case 0x12: return decode_cop2(in);
        case 0x1c:  // MMI
            switch (funct) {
                case 0x08: in.op = kMmi0[in.sa]; return in;
                case 0x09: in.op = kMmi2[in.sa]; return in;
                case 0x28: in.op = kMmi1[in.sa]; return in;
                case 0x29: in.op = kMmi3[in.sa]; return in;
                case 0x30: {
                    constexpr Op fmt[8] = {
                        Op::PMFHL_LW, Op::PMFHL_UW, Op::PMFHL_SLW, Op::PMFHL_LH, Op::PMFHL_SH, I, I, I};
                    in.op = in.sa < 8 ? fmt[in.sa] : Op::Invalid;
                    return in;
                }
                case 0x31: in.op = in.sa == 0 ? Op::PMTHL_LW : Op::Invalid; return in;
                default: in.op = kMmi[funct]; return in;
            }
        default: in.op = kPrimary[opcode]; return in;
    }
}

std::string_view op_name(Op op) { return kOps[static_cast<size_t>(op)].text; }

int gpr_dest(const Insn& in) {
    switch (in.op) {
        case Op::ADDI: case Op::ADDIU: case Op::SLTI: case Op::SLTIU: case Op::ANDI: case Op::ORI: case Op::XORI:
        case Op::LUI: case Op::DADDI: case Op::DADDIU: case Op::LB: case Op::LBU: case Op::LH: case Op::LHU:
        case Op::LW: case Op::LWU: case Op::LWL: case Op::LWR: case Op::LD: case Op::LDL: case Op::LDR: case Op::LQ:
        case Op::MFC0: case Op::MFC1: case Op::CFC1: case Op::QMFC2: case Op::CFC2:
            return in.rt;
        case Op::JAL: case Op::BLTZAL: case Op::BGEZAL: case Op::BLTZALL: case Op::BGEZALL: return 31;
        case Op::JALR: return in.rd;
        case Op::MTHI: case Op::MTLO: case Op::MTHI1: case Op::MTLO1: case Op::MTSA: case Op::MTSAB: case Op::MTSAH:
        case Op::DIV: case Op::DIVU: case Op::DIV1: case Op::DIVU1: case Op::PDIVW: case Op::PDIVUW: case Op::PDIVBW:
        case Op::PMTHI: case Op::PMTLO: case Op::PMTHL_LW: return -1;
        default: break;
    }
    switch (op_class(in.op)) {
        case Class::Integer: case Class::MulDiv: case Class::Mmi: return in.rd;
        default: return -1;
    }
}
Class op_class(Op op) { return kOps[static_cast<size_t>(op)].cls; }

std::string_view class_name(Class c) {
    switch (c) {
        case Class::Invalid: return "invalid";
        case Class::Integer: return "integer";
        case Class::MulDiv: return "muldiv";
        case Class::Branch: return "branch";
        case Class::Jump: return "jump";
        case Class::Load: return "load";
        case Class::Store: return "store";
        case Class::Mmi: return "mmi";
        case Class::Fpu: return "fpu";
        case Class::Vu0Macro: return "vu0_macro";
        case Class::Cop0: return "cop0";
        case Class::System: return "system";
        case Class::Trap: return "trap";
    }
    return "?";
}

std::string mnemonic(const Insn& insn) {
    std::string text(op_name(insn.op));
    if (vu_has_bc(insn.op)) text += "xyzw"[insn.bc];
    if (insn.interlock) text += ".i";
    return text;
}

bool is_conditional_branch(Op op) { return op_class(op) == Class::Branch; }

bool has_delay_slot(Op op) {
    const Class c = op_class(op);
    return c == Class::Branch || c == Class::Jump;
}

bool is_likely(Op op) {
    switch (op) {
        case Op::BEQL: case Op::BNEL: case Op::BLEZL: case Op::BGTZL: case Op::BLTZL: case Op::BGEZL:
        case Op::BLTZALL: case Op::BGEZALL: case Op::BC0FL: case Op::BC0TL: case Op::BC1FL: case Op::BC1TL:
        case Op::BC2FL: case Op::BC2TL:
            return true;
        default: return false;
    }
}

bool is_link(Op op) {
    switch (op) {
        case Op::JAL: case Op::JALR: case Op::BLTZAL: case Op::BGEZAL: case Op::BLTZALL: case Op::BGEZALL: return true;
        default: return false;
    }
}

u32 branch_target(const Insn& insn, u32 pc) { return pc + 4 + static_cast<u32>(insn.imm * 4); }
u32 jump_target(const Insn& insn, u32 pc) { return ((pc + 4) & 0xf0000000u) | (insn.target26 << 2); }

unsigned access_size(Op op) {
    switch (op) {
        case Op::LB: case Op::LBU: case Op::SB: return 1;
        case Op::LH: case Op::LHU: case Op::SH: return 2;
        case Op::LW: case Op::LWU: case Op::LWL: case Op::LWR: case Op::SW: case Op::SWL: case Op::SWR:
        case Op::LWC1: case Op::SWC1:
            return 4;
        case Op::LD: case Op::LDL: case Op::LDR: case Op::SD: case Op::SDL: case Op::SDR: return 8;
        case Op::LQ: case Op::SQ: case Op::LQC2: case Op::SQC2: return 16;
        default: return 0;
    }
}

std::string_view gpr_name(unsigned r) {
    static constexpr std::string_view names[32] = {
        "zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
        "s0",   "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"};
    return names[r & 31];
}

namespace {

std::string dest_suffix(u8 dest) {
    std::string s = ".";
    if (dest & 8) s += 'x';
    if (dest & 4) s += 'y';
    if (dest & 2) s += 'z';
    if (dest & 1) s += 'w';
    return s;
}

std::string hex_imm(s32 v) { return v < 0 ? std::format("-0x{:x}", -static_cast<s64>(v)) : std::format("0x{:x}", v); }

}  // namespace

std::string disassemble(const Insn& in, u32 pc) {
    const std::string m = mnemonic(in);
    const auto R = [](unsigned r) { return gpr_name(r); };
    const auto mem = [&](unsigned reg_text_is_fpr) -> std::string {
        (void)reg_text_is_fpr;
        return std::format("{}({})", hex_imm(in.imm), R(in.rs));
    };
    if (in.op == Op::Invalid) return std::format(".word 0x{:08x}", in.word);
    if (in.word == 0) return "nop";
    switch (in.op) {
        case Op::SLL: case Op::SRL: case Op::SRA: case Op::DSLL: case Op::DSRL: case Op::DSRA:
        case Op::DSLL32: case Op::DSRL32: case Op::DSRA32: case Op::PSLLH: case Op::PSRLH: case Op::PSRAH:
        case Op::PSLLW: case Op::PSRLW: case Op::PSRAW:
            return std::format("{} {}, {}, {}", m, R(in.rd), R(in.rt), in.sa);
        case Op::SLLV: case Op::SRLV: case Op::SRAV: case Op::DSLLV: case Op::DSRLV: case Op::DSRAV:
            return std::format("{} {}, {}, {}", m, R(in.rd), R(in.rt), R(in.rs));
        case Op::JR: return std::format("jr {}", R(in.rs));
        case Op::JALR:
            return in.rd == 31 ? std::format("jalr {}", R(in.rs)) : std::format("jalr {}, {}", R(in.rd), R(in.rs));
        case Op::SYSCALL: case Op::BREAK: {
            const u32 code = (in.word >> 6) & 0xfffff;
            return code ? std::format("{} 0x{:x}", m, code) : m;
        }
        case Op::SYNC: case Op::SYNC_P: case Op::ERET: case Op::EI: case Op::DI: case Op::TLBR: case Op::TLBWI:
        case Op::TLBWR: case Op::TLBP: case Op::VNOP: case Op::VWAITQ:
            return m;
        case Op::MFHI: case Op::MFLO: case Op::MFSA: case Op::MFHI1: case Op::MFLO1: case Op::PMFHI: case Op::PMFLO:
        case Op::PMFHL_LW: case Op::PMFHL_UW: case Op::PMFHL_SLW: case Op::PMFHL_LH: case Op::PMFHL_SH:
            return std::format("{} {}", m, R(in.rd));
        case Op::MTHI: case Op::MTLO: case Op::MTSA: case Op::MTHI1: case Op::MTLO1: case Op::PMTHI: case Op::PMTLO:
        case Op::PMTHL_LW:
            return std::format("{} {}", m, R(in.rs));
        case Op::MULT: case Op::MULTU: case Op::MULT1: case Op::MULTU1: case Op::MADD: case Op::MADDU:
        case Op::MADD1: case Op::MADDU1:
            return in.rd ? std::format("{} {}, {}, {}", m, R(in.rd), R(in.rs), R(in.rt))
                         : std::format("{} {}, {}", m, R(in.rs), R(in.rt));
        case Op::DIV: case Op::DIVU: case Op::DIV1: case Op::DIVU1: case Op::TGE: case Op::TGEU: case Op::TLT:
        case Op::TLTU: case Op::TEQ: case Op::TNE: case Op::PDIVW: case Op::PDIVUW: case Op::PDIVBW:
            return std::format("{} {}, {}", m, R(in.rs), R(in.rt));
        case Op::PLZCW: return std::format("{} {}, {}", m, R(in.rd), R(in.rs));
        case Op::PABSW: case Op::PABSH: case Op::PEXEH: case Op::PREVH: case Op::PEXEW: case Op::PROT3W:
        case Op::PEXCH: case Op::PCPYH: case Op::PEXCW: case Op::PEXT5: case Op::PPAC5:
            return std::format("{} {}, {}", m, R(in.rd), R(in.rt));
        case Op::BLTZ: case Op::BGEZ: case Op::BLTZL: case Op::BGEZL: case Op::BLTZAL: case Op::BGEZAL:
        case Op::BLTZALL: case Op::BGEZALL: case Op::BLEZ: case Op::BGTZ: case Op::BLEZL: case Op::BGTZL:
            return std::format("{} {}, 0x{:08x}", m, R(in.rs), branch_target(in, pc));
        case Op::BEQ: case Op::BNE: case Op::BEQL: case Op::BNEL:
            if (in.op == Op::BEQ && in.rs == 0 && in.rt == 0) return std::format("b 0x{:08x}", branch_target(in, pc));
            return std::format("{} {}, {}, 0x{:08x}", m, R(in.rs), R(in.rt), branch_target(in, pc));
        case Op::BC0F: case Op::BC0T: case Op::BC0FL: case Op::BC0TL: case Op::BC1F: case Op::BC1T: case Op::BC1FL:
        case Op::BC1TL: case Op::BC2F: case Op::BC2T: case Op::BC2FL: case Op::BC2TL:
            return std::format("{} 0x{:08x}", m, branch_target(in, pc));
        case Op::TGEI: case Op::TGEIU: case Op::TLTI: case Op::TLTIU: case Op::TEQI: case Op::TNEI:
        case Op::MTSAB: case Op::MTSAH:
            return std::format("{} {}, {}", m, R(in.rs), hex_imm(in.imm));
        case Op::J: case Op::JAL: return std::format("{} 0x{:08x}", m, jump_target(in, pc));
        case Op::LUI: return std::format("lui {}, 0x{:x}", R(in.rt), in.uimm);
        case Op::ANDI: case Op::ORI: case Op::XORI:
            return std::format("{} {}, {}, 0x{:x}", m, R(in.rt), R(in.rs), in.uimm);
        case Op::ADDI: case Op::ADDIU: case Op::SLTI: case Op::SLTIU: case Op::DADDI: case Op::DADDIU:
            if (in.op == Op::ADDIU && in.rs == 0) return std::format("li {}, {}", R(in.rt), hex_imm(in.imm));
            return std::format("{} {}, {}, {}", m, R(in.rt), R(in.rs), hex_imm(in.imm));
        case Op::LWC1: case Op::SWC1: return std::format("{} $f{}, {}", m, in.rt, mem(1));
        case Op::LQC2: case Op::SQC2: return std::format("{} $vf{}, {}", m, in.rt, mem(1));
        case Op::CACHE: return std::format("cache 0x{:x}, {}", in.rt, mem(0));
        case Op::PREF: return std::format("pref 0x{:x}, {}", in.rt, mem(0));
        case Op::MFC0: case Op::MTC0: return std::format("{} {}, ${}", m, R(in.rt), in.rd);
        case Op::MFC1: case Op::MTC1: return std::format("{} {}, $f{}", m, R(in.rt), in.rd);
        case Op::CFC1: case Op::CTC1: return std::format("{} {}, $fcr{}", m, R(in.rt), in.rd);
        case Op::QMFC2: case Op::QMTC2: return std::format("{} {}, $vf{}", m, R(in.rt), in.rd);
        case Op::CFC2: case Op::CTC2: return std::format("{} {}, $vi{}", m, R(in.rt), in.rd);
        case Op::SQRT_S:  // the R5900's square root reads ft (bits 20-16), not fs
            return std::format("{} $f{}, $f{}", m, in.sa, in.rt);
        case Op::ABS_S: case Op::MOV_S: case Op::NEG_S: case Op::CVT_W_S: case Op::CVT_S_W:
            return std::format("{} $f{}, $f{}", m, in.sa, in.rd);
        case Op::RSQRT_S: case Op::ADD_S: case Op::SUB_S: case Op::MUL_S: case Op::DIV_S: case Op::MADD_S:
        case Op::MSUB_S: case Op::MAX_S: case Op::MIN_S:
            return std::format("{} $f{}, $f{}, $f{}", m, in.sa, in.rd, in.rt);
        case Op::ADDA_S: case Op::SUBA_S: case Op::MULA_S: case Op::MADDA_S: case Op::MSUBA_S: case Op::C_F_S:
        case Op::C_EQ_S: case Op::C_LT_S: case Op::C_LE_S:
            return std::format("{} $f{}, $f{}", m, in.rd, in.rt);
        case Op::VIADD: case Op::VISUB: case Op::VIAND: case Op::VIOR:
            return std::format("{} $vi{}, $vi{}, $vi{}", m, in.sa & 15, in.rd & 15, in.rt & 15);
        case Op::VIADDI: return std::format("{} $vi{}, $vi{}, {}", m, in.rt & 15, in.rd & 15, in.imm);
        case Op::VCALLMS: return std::format("{} 0x{:x}", m, in.uimm * 8);
        case Op::VCALLMSR: return std::format("{} $vi27", m);
        case Op::VDIV: case Op::VRSQRT:
            return std::format("{} $Q, $vf{}{}, $vf{}{}", m, in.rd, "xyzw"[(in.word >> 21) & 3], in.rt,
                               "xyzw"[(in.word >> 23) & 3]);
        case Op::VSQRT: return std::format("{} $Q, $vf{}{}", m, in.rt, "xyzw"[(in.word >> 23) & 3]);
        case Op::VMTIR: return std::format("{} $vi{}, $vf{}{}", m, in.rt & 15, in.rd, "xyzw"[(in.word >> 21) & 3]);
        case Op::VMFIR: return std::format("{}{} $vf{}, $vi{}", m, dest_suffix(in.dest), in.rt, in.rd & 15);
        case Op::VILWR: case Op::VISWR:
            return std::format("{}{} $vi{}, ($vi{})", m, dest_suffix(in.dest), in.rt & 15, in.rd & 15);
        case Op::VLQI: return std::format("{}{} $vf{}, ($vi{}++)", m, dest_suffix(in.dest), in.rt, in.rd & 15);
        case Op::VSQI: return std::format("{}{} $vf{}, ($vi{}++)", m, dest_suffix(in.dest), in.rd, in.rt & 15);
        case Op::VLQD: return std::format("{}{} $vf{}, (--$vi{})", m, dest_suffix(in.dest), in.rt, in.rd & 15);
        case Op::VSQD: return std::format("{}{} $vf{}, (--$vi{})", m, dest_suffix(in.dest), in.rd, in.rt & 15);
        case Op::VRNEXT: case Op::VRGET: return std::format("{}{} $vf{}, $R", m, dest_suffix(in.dest), in.rt);
        case Op::VRINIT: case Op::VRXOR:
            return std::format("{} $R, $vf{}{}", m, in.rd, "xyzw"[(in.word >> 21) & 3]);
        case Op::VMOVE: case Op::VMR32: case Op::VABS: case Op::VITOF0: case Op::VITOF4: case Op::VITOF12:
        case Op::VITOF15: case Op::VFTOI0: case Op::VFTOI4: case Op::VFTOI12: case Op::VFTOI15:
            return std::format("{}{} $vf{}, $vf{}", m, dest_suffix(in.dest), in.rt, in.rd);
        case Op::VCLIPw: return std::format("{}.xyz $vf{}, $vf{}w", m, in.rd, in.rt);
        default: break;
    }
    if (op_class(in.op) == Class::Mmi || op_class(in.op) == Class::Integer)
        return std::format("{} {}, {}, {}", m, R(in.rd), R(in.rs), R(in.rt));
    if (op_class(in.op) == Class::Load || op_class(in.op) == Class::Store)
        return std::format("{} {}, {}", m, R(in.rt), mem(0));
    if (op_class(in.op) == Class::Vu0Macro) {
        // Arithmetic: fd (or ACC), fs, ft (or bc, I or Q).
        const std::string_view name = op_name(in.op);
        const bool acc = (in.op == Op::VADDAbc || in.op == Op::VSUBAbc || in.op == Op::VMADDAbc ||
                          in.op == Op::VMSUBAbc || in.op == Op::VMULAbc || in.op == Op::VMULAq ||
                          in.op == Op::VMULAi || in.op == Op::VADDAq || in.op == Op::VMADDAq ||
                          in.op == Op::VADDAi || in.op == Op::VMADDAi || in.op == Op::VSUBAq ||
                          in.op == Op::VMSUBAq || in.op == Op::VSUBAi || in.op == Op::VMSUBAi ||
                          in.op == Op::VADDA || in.op == Op::VMADDA || in.op == Op::VMULA || in.op == Op::VSUBA ||
                          in.op == Op::VMSUBA || in.op == Op::VOPMULA);
        const std::string dst = acc ? std::string("$ACC") : std::format("$vf{}", in.sa);
        std::string third;
        if (vu_has_bc(in.op)) third = std::format("$vf{}{}", in.rt, "xyzw"[in.bc]);
        else if (name.ends_with('q')) third = "$Q";
        else if (in.op != Op::VMINI && name.ends_with('i')) third = "$I";
        else third = std::format("$vf{}", in.rt);
        return std::format("{}{} {}, $vf{}, {}", m, dest_suffix(in.dest), dst, in.rd, third);
    }
    return std::format("{} 0x{:08x}", m, in.word);
}

}  // namespace p3fes::ee
