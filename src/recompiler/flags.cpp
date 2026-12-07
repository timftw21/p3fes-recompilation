#include "recompiler/flags.h"

#include "recompiler/emit_internal.h"

namespace p3fes::ee {

namespace {

// Whether the instruction reads general register `r` (its rs or rt field as a source).
bool reads_register(const Insn& in, unsigned r) {
    switch (in.op) {
        case Op::SLL: case Op::SRL: case Op::SRA: case Op::DSLL: case Op::DSRL: case Op::DSRA: case Op::DSLL32:
        case Op::DSRL32: case Op::DSRA32: case Op::MTC1: case Op::CTC1: case Op::QMTC2: case Op::CTC2:
            return in.rt == r;
        case Op::ADDI: case Op::ADDIU: case Op::SLTI: case Op::SLTIU: case Op::ANDI: case Op::ORI: case Op::XORI:
        case Op::DADDI: case Op::DADDIU: case Op::JR: case Op::MTHI: case Op::MTLO: case Op::BLEZ: case Op::BGTZ:
        case Op::BLTZ: case Op::BGEZ: case Op::BLEZL: case Op::BGTZL: case Op::BLTZL: case Op::BGEZL:
        case Op::LB: case Op::LBU: case Op::LH: case Op::LHU: case Op::LW: case Op::LWU: case Op::LD: case Op::LQ:
        case Op::LWC1: case Op::SWC1: case Op::LQC2: case Op::SQC2: case Op::JALR:
            return in.rs == r;
        case Op::SB: case Op::SH: case Op::SW: case Op::SD: case Op::SQ: case Op::SWL: case Op::SWR: case Op::SDL:
        case Op::SDR: case Op::BEQ: case Op::BNE: case Op::BEQL: case Op::BNEL:
        default:
            return in.rs == r || in.rt == r;
    }
}

// What the first instruction that reads `reg` after `pc` does with it, looking at straight-line code only.
std::string first_use(const Analysis& a, u32 pc, unsigned reg, u32 end) {
    const EeImage& image = a.image();
    for (u32 q = pc + 4; q < end && q < pc + 4 + 4 * 12; q += 4) {
        if (!a.is_code(q)) break;
        const Insn in = decode(image.word(q));
        if (reads_register(in, reg) && in.op != Op::Invalid) {
            if (in.op == Op::ANDI) return std::format("andi 0x{:x}", in.uimm);
            if (in.op == Op::SB || in.op == Op::SH || in.op == Op::SW || in.op == Op::SD) return "stored";
            if (in.op == Op::SLL || in.op == Op::SRL || in.op == Op::SRA)
                return std::format("{} {}", mnemonic(in), in.sa);
            return mnemonic(in);
        }
        if (gpr_dest(in) == static_cast<int>(reg)) return "overwritten";
        if (has_delay_slot(in.op)) return "kept across a branch";
    }
    return "kept";
}

// FMAC arithmetic: the VU0 instructions that set the MAC and status flags (MAX, MINI, ABS, the conversions and
// the transfers do not).
bool vu_updates_flags(Op op) {
    const std::string_view name = op_name(op);
    for (const std::string_view prefix : {"vadd", "vsub", "vmul", "vmadd", "vmsub", "vopmula", "vopmsub"})
        if (name.starts_with(prefix)) return true;
    return false;
}

}  // namespace

FlagConsumers find_flag_consumers(const Analysis& a) {
    FlagConsumers out;
    const EeImage& image = a.image();
    for (const auto& [start, f] : a.functions()) {
        for (u32 pc = f.start; pc < f.end; pc += 4) {
            if (!a.is_code(pc)) continue;
            const Insn in = decode(image.word(pc));
            const FlagSite site{pc, f.start, in.rd, {}};
            const auto with_use = [&](FlagSite s) {
                s.use = first_use(a, pc, in.rt, f.end);
                return s;
            };
            switch (in.op) {
                case Op::CFC1:
                    if (in.rd >= 16) out.fcr31_reads.push_back(with_use(site));
                    break;
                case Op::CTC1:
                    if (in.rd == 31) out.fcr31_writes.push_back(site);
                    break;
                case Op::BC1F:
                case Op::BC1T:
                case Op::BC1FL:
                case Op::BC1TL: out.fp_condition_reads.push_back(site); break;
                case Op::C_F_S: case Op::C_EQ_S: case Op::C_LT_S: case Op::C_LE_S: ++out.fp_condition_writes; break;
                case Op::ADD_S: case Op::SUB_S: case Op::MUL_S: case Op::DIV_S: case Op::SQRT_S: case Op::RSQRT_S:
                case Op::ABS_S: case Op::NEG_S: case Op::MAX_S: case Op::MIN_S: case Op::ADDA_S: case Op::SUBA_S:
                case Op::MULA_S: case Op::MADD_S: case Op::MSUB_S: case Op::MADDA_S: case Op::MSUBA_S:
                    ++out.fp_arithmetic_sites;
                    break;
                case Op::CFC2:
                    ++out.cfc2_by_register[in.rd];
                    if (in.rd == 16) out.vu_status_reads.push_back(with_use(site));
                    else if (in.rd == 17) out.vu_mac_reads.push_back(with_use(site));
                    else if (in.rd == 18) out.vu_clip_reads.push_back(with_use(site));
                    break;
                case Op::CTC2:
                    ++out.ctc2_by_register[in.rd];
                    if (in.rd == 16 || in.rd == 18 || in.rd == 28) out.vu_status_writes.push_back(site);
                    break;
                case Op::VCLIPw: ++out.vu_clip_sites; break;
                case Op::VDIV: case Op::VSQRT: case Op::VRSQRT: ++out.vu_division_sites; break;
                default:
                    if (op_class(in.op) == Class::Vu0Macro && (vu_updates_flags(in.op))) ++out.vu_flag_sites;
                    break;
            }
        }
    }
    return out;
}

FlagPlan plan_flags(const FlagConsumers& c) {
    FlagPlan plan;
    plan.fpu_exceptions = !c.fcr31_reads.empty();
    plan.vu_mac = !c.vu_mac_reads.empty();
    plan.vu_status = !c.vu_status_reads.empty();
    plan.vu_clip = !c.vu_clip_reads.empty();
    return plan;
}

}  // namespace p3fes::ee
