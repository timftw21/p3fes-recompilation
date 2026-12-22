#include <algorithm>

#include "recompiler/branch_tests.h"
#include "recompiler/emit_internal.h"

// The generated CPU tests (recompile --stage tests, DESIGN.txt sections 6 and 8). Two kinds:
//  - a test function per distinct instruction form in reached code (and per MMI instruction, reached or not),
//    whose body is exactly what emit_insn writes for that word, so the checks run the generator's own output;
//  - a small function per branch or jump form, translated by emit_function from a synthetic image laid out like
//    real code.
// The checks that run them are in src/diagnostics/cpu_unicorn.cpp and cpu_model.cpp.

namespace p3fes::ee {

namespace {

// ---- which fields of an instruction word are registers ----

enum class F : u8 { None, Gpr, Fpr, Vf, Vi, Keep };

struct Roles {
    F rs = F::None, rt = F::None, rd = F::None, sa = F::None;
};

Roles roles_of(Op op) {
    using enum F;
    switch (op) {
        case Op::SLLV: case Op::SRLV: case Op::SRAV: case Op::DSLLV: case Op::DSRLV: case Op::DSRAV: case Op::MOVZ:
        case Op::MOVN: case Op::ADD: case Op::ADDU: case Op::SUB: case Op::SUBU: case Op::AND: case Op::OR:
        case Op::XOR: case Op::NOR: case Op::SLT: case Op::SLTU: case Op::DADD: case Op::DADDU: case Op::DSUB:
        case Op::DSUBU: case Op::MULT: case Op::MULTU: case Op::MADD: case Op::MADDU: case Op::MULT1:
        case Op::MULTU1: case Op::MADD1: case Op::MADDU1: case Op::QFSRV:
            return {Gpr, Gpr, Gpr, None};
        case Op::SLL: case Op::SRL: case Op::SRA: case Op::DSLL: case Op::DSRL: case Op::DSRA: case Op::DSLL32:
        case Op::DSRL32: case Op::DSRA32: case Op::PSLLH: case Op::PSRLH: case Op::PSRAH: case Op::PSLLW:
        case Op::PSRLW: case Op::PSRAW:
            return {None, Gpr, Gpr, Keep};
        case Op::DIV: case Op::DIVU: case Op::DIV1: case Op::DIVU1: case Op::TGE: case Op::TGEU: case Op::TLT:
        case Op::TLTU: case Op::TEQ: case Op::TNE: case Op::PDIVW: case Op::PDIVUW: case Op::PDIVBW:
            return {Gpr, Gpr, None, None};
        case Op::MTHI: case Op::MTLO: case Op::MTHI1: case Op::MTLO1: case Op::MTSA: case Op::PMTHI: case Op::PMTLO:
        case Op::PMTHL_LW:
            return {Gpr, None, None, None};
        case Op::MFHI: case Op::MFLO: case Op::MFHI1: case Op::MFLO1: case Op::MFSA: case Op::PMFHI: case Op::PMFLO:
        case Op::PMFHL_LW: case Op::PMFHL_UW: case Op::PMFHL_SLW: case Op::PMFHL_LH: case Op::PMFHL_SH:
            return {None, None, Gpr, None};
        case Op::ADDI: case Op::ADDIU: case Op::DADDI: case Op::DADDIU: case Op::SLTI: case Op::SLTIU: case Op::ANDI:
        case Op::ORI: case Op::XORI: case Op::LB: case Op::LBU: case Op::LH: case Op::LHU: case Op::LW: case Op::LWU:
        case Op::LWL: case Op::LWR: case Op::LD: case Op::LDL: case Op::LDR: case Op::LQ: case Op::SB: case Op::SH:
        case Op::SW: case Op::SWL: case Op::SWR: case Op::SD: case Op::SDL: case Op::SDR: case Op::SQ:
            return {Gpr, Gpr, None, None};
        case Op::LWC1: case Op::SWC1: return {Gpr, Fpr, None, None};
        case Op::LQC2: case Op::SQC2: return {Gpr, Vf, None, None};
        case Op::LUI: return {None, Gpr, None, None};
        case Op::TGEI: case Op::TGEIU: case Op::TLTI: case Op::TLTIU: case Op::TEQI: case Op::TNEI: case Op::MTSAB:
        case Op::MTSAH:
            return {Gpr, None, None, None};
        case Op::PLZCW: return {Gpr, None, Gpr, None};
        case Op::PABSW: case Op::PABSH: case Op::PEXEH: case Op::PREVH: case Op::PEXEW: case Op::PROT3W:
        case Op::PEXCH: case Op::PCPYH: case Op::PEXCW: case Op::PEXT5: case Op::PPAC5:
            return {None, Gpr, Gpr, None};
        case Op::CACHE: case Op::PREF: return {Gpr, Keep, None, None};
        case Op::MFC0: case Op::MTC0: return {None, Gpr, Keep, None};
        case Op::MFC1: case Op::MTC1: return {None, Gpr, Fpr, None};
        case Op::CFC1: case Op::CTC1: return {None, Gpr, Keep, None};
        case Op::ADD_S: case Op::SUB_S: case Op::MUL_S: case Op::DIV_S: case Op::RSQRT_S: case Op::MADD_S:
        case Op::MSUB_S: case Op::MAX_S: case Op::MIN_S:
            return {None, Fpr, Fpr, Fpr};
        case Op::SQRT_S: return {None, Fpr, None, Fpr};
        case Op::ABS_S:
        case Op::MOV_S:
        case Op::NEG_S:
        case Op::CVT_W_S:
        case Op::CVT_S_W: return {None, None, Fpr, Fpr};
        case Op::ADDA_S: case Op::SUBA_S: case Op::MULA_S: case Op::MADDA_S: case Op::MSUBA_S: case Op::C_F_S:
        case Op::C_EQ_S: case Op::C_LT_S: case Op::C_LE_S:
            return {None, Fpr, Fpr, None};
        case Op::QMFC2: case Op::QMTC2: return {None, Gpr, Vf, None};
        case Op::CFC2: case Op::CTC2: return {None, Gpr, Keep, None};
        // VU0 macro arithmetic: fd = sa, fs = rd, ft = rt.
        case Op::VADD: case Op::VSUB: case Op::VMUL: case Op::VMADD: case Op::VMSUB: case Op::VMAX: case Op::VMINI:
        case Op::VOPMSUB: case Op::VADDbc: case Op::VSUBbc: case Op::VMULbc: case Op::VMADDbc: case Op::VMSUBbc:
        case Op::VMAXbc: case Op::VMINIbc:
            return {Keep, Vf, Vf, Vf};
        case Op::VADDq: case Op::VADDi: case Op::VSUBq: case Op::VSUBi: case Op::VMULq: case Op::VMULi: case Op::VMADDq:
        case Op::VMADDi: case Op::VMSUBq: case Op::VMSUBi: case Op::VMAXi: case Op::VMINIi:
            return {Keep, None, Vf, Vf};
        case Op::VADDA: case Op::VSUBA: case Op::VMULA: case Op::VMADDA: case Op::VMSUBA: case Op::VOPMULA:
        case Op::VADDAbc: case Op::VSUBAbc: case Op::VMULAbc: case Op::VMADDAbc: case Op::VMSUBAbc: case Op::VCLIPw:
            return {Keep, Vf, Vf, None};
        case Op::VADDAq: case Op::VADDAi: case Op::VSUBAq: case Op::VSUBAi: case Op::VMULAq: case Op::VMULAi:
        case Op::VMADDAq: case Op::VMADDAi: case Op::VMSUBAq: case Op::VMSUBAi:
            return {Keep, None, Vf, None};
        case Op::VMOVE: case Op::VMR32: case Op::VABS: case Op::VITOF0: case Op::VITOF4: case Op::VITOF12:
        case Op::VITOF15: case Op::VFTOI0: case Op::VFTOI4: case Op::VFTOI12: case Op::VFTOI15:
            return {Keep, Vf, Vf, None};
        case Op::VDIV: case Op::VRSQRT: return {Keep, Vf, Vf, None};
        case Op::VSQRT: return {Keep, Vf, None, None};
        case Op::VIADD: case Op::VISUB: case Op::VIAND: case Op::VIOR: return {Keep, Vi, Vi, Vi};
        case Op::VIADDI: return {Keep, Vi, Vi, None};
        case Op::VMTIR: return {Keep, Vi, Vf, None};
        case Op::VMFIR: return {Keep, Vf, Vi, None};
        default:
            // Every other multimedia instruction is rd = f(rs, rt); the rest have no register fields.
            if (op_class(op) == Class::Mmi) return {Gpr, Gpr, Gpr, None};
            return {};
    }
}

u32 field(u32 w, int shift) { return (w >> shift) & 31; }
u32 with_field(u32 w, int shift, u32 v) { return (w & ~(31u << shift)) | (v << shift); }

// Immediates and shift counts that behave the same fall in one class.
u32 immediate_class(u32 imm) {
    const s32 v = static_cast<s16>(imm);
    if (v == 0) return 0;
    if (v == 1) return 1;
    if (v > 1 && v <= 0xFF) return 0x12;
    if (v > 0xFF && v < 0x7FFF) return 0x1234;
    if (v == 0x7FFF) return 0x7FFF;
    if (v == -0x8000) return 0x8000;
    if (v == -1) return 0xFFFF;
    if (v < -1 && v >= -0x100) return 0xFFEE;
    return 0x8123;
}

bool is_memory_op(Op op) { return op_class(op) == Class::Load || op_class(op) == Class::Store; }

bool has_data_immediate(Op op) {
    switch (op) {
        case Op::ADDI: case Op::ADDIU: case Op::DADDI: case Op::DADDIU: case Op::SLTI: case Op::SLTIU: case Op::ANDI:
        case Op::ORI: case Op::XORI: case Op::LUI: case Op::TGEI: case Op::TGEIU: case Op::TLTI: case Op::TLTIU:
        case Op::TEQI: case Op::TNEI:
            return true;
        default: return false;
    }
}

// The word of a form with its registers renumbered to a fixed set and its immediates in a class representative.
u32 canonical_word(const Insn& in) {
    const Roles r = roles_of(in.op);
    u32 w = in.word;
    struct Pool {
        std::map<u32, u32> numbers;
        bool zero_is_special;
        u32 first;
        u32 pick(u32 v) {
            if (zero_is_special && v == 0) return 0;
            auto [it, inserted] = numbers.emplace(v, first + static_cast<u32>(numbers.size()));
            return it->second;
        }
    };
    Pool gpr{{}, true, 4}, fpr{{}, false, 1}, vf{{}, true, 1}, vi{{}, true, 1};
    const auto renumber = [&](F kind, int shift) {
        if (kind == F::None || kind == F::Keep) return;
        Pool& pool = kind == F::Gpr ? gpr : kind == F::Fpr ? fpr : kind == F::Vf ? vf : vi;
        const u32 value = field(in.word, shift);
        w = with_field(w, shift, pool.pick(kind == F::Vi ? value & 15 : value));
    };
    renumber(r.rs, 21);
    renumber(r.rt, 16);
    renumber(r.rd, 11);
    renumber(r.sa, 6);
    if (is_memory_op(in.op)) {
        const s32 v = in.imm;
        w = (w & ~0xFFFFu) | (v == 0 ? 0u : v > 0 ? 0x10u : 0xFFF0u);
    } else if (has_data_immediate(in.op)) {
        w = (w & ~0xFFFFu) | immediate_class(in.uimm);
    } else if (r.sa == F::Keep && roles_of(in.op).rs == F::None && roles_of(in.op).rt == F::Gpr) {
        // A shift count of 0, 1, 31 or in between (the DSLL32 family adds 32).
        const u32 sa = field(in.word, 6);
        w = with_field(w, 6, sa == 0 || sa == 1 || sa == 31 ? sa : 7);
    }
    if (in.op == Op::SYSCALL || in.op == Op::BREAK) w &= 0xFC00003F;  // the code field does not matter
    return w;
}

// ---- machine code for the branch tests ----

constexpr u32 kA0 = 4, kA1 = 5, kA2 = 6, kV0 = 2, kV1 = 3, kT0 = 8, kT1 = 9, kT2 = 10, kT3 = 11, kT4 = 12, kS7 = 23,
              kRa = 31;

u32 r_type(u32 funct, u32 rs, u32 rt, u32 rd, u32 sa = 0) { return rs << 21 | rt << 16 | rd << 11 | sa << 6 | funct; }
u32 i_type(u32 op, u32 rs, u32 rt, u32 imm) { return op << 26 | rs << 21 | rt << 16 | (imm & 0xFFFF); }
u32 or_(u32 rd, u32 rs, u32 rt) { return r_type(0x25, rs, rt, rd); }
u32 addu_(u32 rd, u32 rs, u32 rt) { return r_type(0x21, rs, rt, rd); }
u32 addiu(u32 rt, u32 rs, s32 imm) { return i_type(9, rs, rt, static_cast<u32>(imm)); }
u32 jr(u32 rs) { return r_type(8, rs, 0, 0); }
u32 jalr(u32 rd, u32 rs) { return r_type(9, rs, 0, rd); }
u32 sll(u32 rd, u32 rt, u32 sa) { return r_type(0, 0, rt, rd, sa); }
u32 sltiu(u32 rt, u32 rs, u32 imm) { return i_type(0xB, rs, rt, imm); }
u32 lui(u32 rt, u32 imm) { return i_type(0xF, 0, rt, imm); }
u32 lw(u32 rt, u32 base, s32 off) { return i_type(0x23, base, rt, static_cast<u32>(off)); }
u32 sw(u32 rt, u32 base, s32 off) { return i_type(0x2B, base, rt, static_cast<u32>(off)); }
u32 j(u32 target) { return 2u << 26 | ((target >> 2) & 0x03FF'FFFF); }
u32 jal(u32 target) { return 3u << 26 | ((target >> 2) & 0x03FF'FFFF); }
// Branch offsets count words from the instruction after the branch.
u32 branch_to(u32 op, u32 rs, u32 rt, u32 from, u32 to) {
    return i_type(op, rs, rt, static_cast<u32>(static_cast<s32>(to) - static_cast<s32>(from) - 1));
}

struct Image {
    u32 base;
    std::vector<u32> words;
    void at(size_t index, u32 word) {
        if (words.size() <= index) words.resize(index + 1, 0);
        words[index] = word;
    }
    u32 address(size_t index) const { return base + static_cast<u32>(index * 4); }
};

// A fake ELF holding one image, so the analysis and the generator run on it as they do on the executable.
std::vector<u8> make_elf(const Image& image, u32 entry) {
    const u32 size = static_cast<u32>(image.words.size() * 4);
    std::vector<u8> elf(0x80 + size, 0);
    const auto put16 = [&](size_t at, u16 v) { std::memcpy(&elf[at], &v, 2); };
    const auto put32 = [&](size_t at, u32 v) { std::memcpy(&elf[at], &v, 4); };
    std::memcpy(elf.data(), "\x7f" "ELF", 4);
    elf[4] = 1;
    elf[5] = 1;
    elf[6] = 1;
    put16(16, 2);
    put16(18, 8);
    put32(20, 1);
    put32(24, entry);
    put32(28, 52);
    put16(40, 52);
    put16(42, 32);
    put16(44, 1);
    put32(52, 1);       // PT_LOAD
    put32(52 + 4, 0x80);
    put32(52 + 8, image.base);
    put32(52 + 12, image.base);
    put32(52 + 16, size);
    put32(52 + 20, size);
    put32(52 + 24, 7);
    std::memcpy(&elf[0x80], image.words.data(), size);
    return elf;
}

struct BranchTestSource {
    std::string name;
    BranchKind kind;
    u32 variant;
    Image image;
    u32 callee = 0;  // the callee's address, or 0
};

constexpr u32 kCalleeIndex = 16;

void put_callee(Image& im) {
    im.at(kCalleeIndex, addiu(kT1, 0, 2));
    im.at(kCalleeIndex + 1, jr(kRa));
    im.at(kCalleeIndex + 2, 0);
}

// The delay slot of a variant: variant 0 changes a marker, variant 1 changes a register the branch reads.
u32 slot_word(BranchKind kind, u32 variant) {
    if (variant == 0) return addiu(kT0, kT0, 1);
    switch (kind) {
        case BranchKind::Jalr: case BranchKind::JalrOtherLink: case BranchKind::JrRegister: return or_(kA2, 0, 0);
        case BranchKind::JrTable: return or_(kV0, 0, 0);
        case BranchKind::Bc1f: case BranchKind::Bc1t: case BranchKind::Bc1fl: case BranchKind::Bc1tl:
            return 0x4602'0832;  // c.eq.s $f1, $f2 sets C from the values the check gives $f1 and $f2
        case BranchKind::Bc0f: case BranchKind::Bc0t: return sw(kA1, kA2, 0);
        default: return addiu(kA0, kA0, 1);
    }
}

const char* kind_name(BranchKind k) {
    static constexpr const char* names[] = {"beq", "bne", "blez", "bgtz", "bltz", "bgez", "beql", "bnel", "blezl",
                                            "bgtzl", "bltzl", "bgezl", "bltzal", "bgezal", "bltzall", "bgezall",
                                            "bc1f", "bc1t", "bc1fl", "bc1tl", "j", "jal", "jalr", "jalr (link t4)",
                                            "jr (register)", "jr (jump table)", "bc0f", "bc0t", "jalr (built address)"};
    return names[static_cast<u32>(k)];
}

BranchTestSource make_branch_test(BranchKind kind, u32 variant, u32 index) {
    BranchTestSource t{
        std::format("{} / slot {}", kind_name(kind), variant ? "changes the condition" : "changes a marker"),
        kind,
        variant,
        {kBranchBase + index * kBranchStride, {}}};
    Image& im = t.image;
    const u32 slot = slot_word(kind, variant);
    const u32 k = static_cast<u32>(kind);
    const bool plain = k <= static_cast<u32>(BranchKind::Bgezl) ||
                       (k >= static_cast<u32>(BranchKind::Bc1f) && k <= static_cast<u32>(BranchKind::Bc1tl)) ||
                       kind == BranchKind::Bc0f || kind == BranchKind::Bc0t;
    const bool link_branch = k >= static_cast<u32>(BranchKind::Bltzal) && k <= static_cast<u32>(BranchKind::Bgezall);
    if (plain) {
        u32 branch = 0;
        switch (kind) {
            case BranchKind::Beq: branch = branch_to(4, kA0, kA1, 1, 6); break;
            case BranchKind::Bne: branch = branch_to(5, kA0, kA1, 1, 6); break;
            case BranchKind::Blez: branch = branch_to(6, kA0, 0, 1, 6); break;
            case BranchKind::Bgtz: branch = branch_to(7, kA0, 0, 1, 6); break;
            case BranchKind::Beql: branch = branch_to(0x14, kA0, kA1, 1, 6); break;
            case BranchKind::Bnel: branch = branch_to(0x15, kA0, kA1, 1, 6); break;
            case BranchKind::Blezl: branch = branch_to(0x16, kA0, 0, 1, 6); break;
            case BranchKind::Bgtzl: branch = branch_to(0x17, kA0, 0, 1, 6); break;
            case BranchKind::Bltz: branch = branch_to(1, kA0, 0, 1, 6); break;
            case BranchKind::Bgez: branch = branch_to(1, kA0, 1, 1, 6); break;
            case BranchKind::Bltzl: branch = branch_to(1, kA0, 2, 1, 6); break;
            case BranchKind::Bgezl: branch = branch_to(1, kA0, 3, 1, 6); break;
            case BranchKind::Bc1f: branch = branch_to(0x11, 8, 0, 1, 6); break;
            case BranchKind::Bc1t: branch = branch_to(0x11, 8, 1, 1, 6); break;
            case BranchKind::Bc1fl: branch = branch_to(0x11, 8, 2, 1, 6); break;
            case BranchKind::Bc0f: branch = branch_to(0x10, 8, 0, 1, 6); break;
            case BranchKind::Bc0t: branch = branch_to(0x10, 8, 1, 1, 6); break;
            default: branch = branch_to(0x11, 8, 3, 1, 6); break;
        }
        im.at(0, or_(kS7, kRa, 0));
        im.at(1, branch);
        im.at(2, slot);
        im.at(3, addiu(kT1, 0, 1));
        im.at(4, j(im.address(7)));
        im.at(5, 0);
        im.at(6, addiu(kT1, 0, 2));
        im.at(7, or_(kRa, kS7, 0));
        im.at(8, jr(kRa));
        im.at(9, 0);
    } else if (link_branch || kind == BranchKind::Jal) {
        u32 branch = 0;
        switch (kind) {
            case BranchKind::Bltzal: branch = branch_to(1, kA0, 0x10, 1, kCalleeIndex); break;
            case BranchKind::Bgezal: branch = branch_to(1, kA0, 0x11, 1, kCalleeIndex); break;
            case BranchKind::Bltzall: branch = branch_to(1, kA0, 0x12, 1, kCalleeIndex); break;
            case BranchKind::Bgezall: branch = branch_to(1, kA0, 0x13, 1, kCalleeIndex); break;
            default: branch = jal(im.address(kCalleeIndex)); break;
        }
        im.at(0, or_(kS7, kRa, 0));
        im.at(1, branch);
        im.at(2, slot);
        im.at(3, or_(kT3, kRa, 0));
        im.at(4, addiu(kT2, 0, 1));
        im.at(5, or_(kRa, kS7, 0));
        im.at(6, jr(kRa));
        im.at(7, 0);
        put_callee(im);
        t.callee = im.address(kCalleeIndex);
    } else if (kind == BranchKind::Jalr || kind == BranchKind::JalrOtherLink) {
        im.at(0, or_(kS7, kRa, 0));
        im.at(1, branch_to(5, 0, 0, 1, 12));  // bne zero, zero: never taken, but the analysis follows it to the call
        im.at(2, 0);
        im.at(3, jalr(kind == BranchKind::Jalr ? kRa : kT4, kA2));
        im.at(4, slot);
        im.at(5, or_(kT3, kRa, 0));
        im.at(6, addiu(kT2, 0, 1));
        im.at(7, or_(kRa, kS7, 0));
        im.at(8, jr(kRa));
        im.at(9, 0);
        im.at(12, jal(im.address(kCalleeIndex)));
        im.at(13, 0);
        im.at(14, jr(kRa));
        im.at(15, 0);
        put_callee(im);
        if (kind == BranchKind::JalrOtherLink && variant == 1) im.at(kCalleeIndex + 1, jr(kT4));
        t.callee = im.address(kCalleeIndex);
    } else if (kind == BranchKind::JrRegister) {
        im.at(0, or_(kS7, kRa, 0));
        im.at(1, branch_to(5, 0, 0, 1, 12));
        im.at(2, 0);
        im.at(3, jr(kA2));
        im.at(4, slot);
        im.at(12, jal(im.address(kCalleeIndex)));
        im.at(13, 0);
        im.at(14, jr(kRa));
        im.at(15, 0);
        put_callee(im);
        t.callee = im.address(kCalleeIndex);
    } else if (kind == BranchKind::J && variant == 0) {
        // The call marks word 9 as a separate function. Word 8 must write back and tail-call it.
        im.at(0, or_(kS7, kRa, 0));
        im.at(1, j(im.address(6)));
        im.at(2, slot);
        im.at(6, branch_to(5, 0, 0, 6, 12));
        im.at(7, 0);
        im.at(8, addiu(kT1, 0, 1));
        im.at(9, addiu(kT1, kT1, 1));
        im.at(10, jr(kRa));
        im.at(11, 0);
        im.at(12, jal(im.address(9)));
        im.at(13, 0);
        im.at(14, jr(kRa));
        im.at(15, 0);
    } else if (kind == BranchKind::J) {
        // Word 7 is first discovered as a return's delay slot. Jumping directly to it also reaches word 8.
        im.at(0, branch_to(4, kA0, kA0, 0, 12));
        im.at(1, or_(kS7, kRa, 0));
        im.at(2, j(im.address(6)));
        im.at(3, 0);
        im.at(6, jr(kRa));
        im.at(7, addiu(kT1, 0, 1));
        im.at(8, addiu(kT1, kT1, 1));
        im.at(9, jr(kRa));
        im.at(10, 0);
        im.at(12, j(im.address(7)));
        im.at(13, slot);
    } else if (kind == BranchKind::JalrBuilt) {
        // The upper half is set in a slot, copied, and completed in the next block. The callee follows a tail jump and
        // a nop that a data word names, so the analysis has already reached it as part of another function.
        const u32 callee = im.address(20);
        im.at(0, or_(kS7, kRa, 0));
        im.at(1, branch_to(5, 0, 0, 1, 24));
        im.at(2, lui(kV0, (callee + 0x8000) >> 16));
        im.at(3, or_(kV1, kV0, 0));
        im.at(4, addiu(kV1, kV1, static_cast<s16>(callee & 0xFFFF)));
        im.at(5, jalr(kRa, kV1));
        im.at(6, slot);
        im.at(7, or_(kRa, kS7, 0));
        im.at(8, jr(kRa));
        im.at(9, 0);
        im.at(17, j(im.address(7)));
        im.at(18, 0);
        im.at(19, 0);
        im.at(20, addiu(kT1, 0, 2));
        im.at(21, jr(kRa));
        im.at(22, 0);
        im.at(24, j(im.address(7)));
        im.at(25, 0);
        im.at(28, im.address(19));
        t.callee = callee;
    } else {  // a jump table of three entries and a default
        const u32 table = im.address(24);
        const u32 hi = (table + 0x8000) >> 16;
        const s32 lo = static_cast<s16>(table & 0xFFFF);
        im.at(0, or_(kS7, kRa, 0));
        im.at(1, sltiu(kV1, kA0, 3));
        im.at(2, branch_to(4, kV1, 0, 2, 19));
        im.at(3, sll(kV1, kA0, 2));
        im.at(4, lui(kV0, hi));
        im.at(5, addu_(kV0, kV0, kV1));
        im.at(6, lw(kV0, kV0, lo));
        im.at(7, jr(kV0));
        im.at(8, slot);
        for (u32 e = 0; e < 3; ++e) {
            im.at(10 + 3 * e, addiu(kT1, 0, 3 + static_cast<s32>(e)));
            im.at(11 + 3 * e, j(im.address(20)));
            im.at(12 + 3 * e, 0);
            im.at(24 + e, im.address(10 + 3 * e));
        }
        im.at(19, addiu(kT1, 0, 9));
        im.at(20, or_(kRa, kS7, 0));
        im.at(21, jr(kRa));
        im.at(22, 0);
    }
    return t;
}

// A jump into the middle of a function that keeps a local for the display steps (glyph_alpha at 0x003b1360,
// camp_remaining at 0x0011d6d0), as code patches make. Compiled, not run: every copy of the code needs the local.
std::string detour_functions(u32 base, std::initializer_list<size_t> uses, u32 use, const EmitOptions& options) {
    Image im{base, {}};
    im.at(0, jr(kRa));
    im.at(1, 0);
    for (const size_t at : uses) im.at(at, use);
    im.at(110, jr(kRa));
    im.at(111, 0);
    im.at(120, j(im.address(*uses.begin() - 1)));
    im.at(121, 0);
    const EeImage fake(make_elf(im, im.address(120)));
    const u32 start = im.base;
    const Analysis a(fake, false, {&start, 1});
    std::string out;
    for (const GeneratedFunction& f : emit_program(a, options).functions) out += f.text + "\n";
    return out;
}

// ---- writing ----

std::string c_string(std::string_view text) {
    std::string out = "\"";
    for (const char ch : text) {
        if (ch == '"' || ch == '\\') out += '\\';
        out += ch;
    }
    return out + "\"";
}

void write_if_changed(const fs::path& path, const std::string& text, TestStats& stats) {
    stats.bytes += text.size();
    if (fs::exists(path) && fs::file_size(path) == text.size()) {
        const std::vector<u8> current = read_file(path);
        if (std::memcmp(current.data(), text.data(), text.size()) == 0) return;
    }
    write_text(path, text);
}

// The body of a form's test function. Promoted, the function declares the registers the form uses, loads them
// from the context, runs the instruction's text and stores what it wrote back, so the check sees the context
// change as a function call would leave it.
std::string form_body(const EmitContext& ctx, const InsnText& text) {
    if (!ctx.promoted) return resolve_tokens(text.text, Layout{});
    const RegSet used = text.fx.reads | text.fx.writes;
    Layout layout;  // a form uses one register at a time: whole vectors, never pairs
    layout.wide = text.fx.wide;
    std::string declarations, writeback, reload, everything;
    for (unsigned res = 0; res < kResCount; ++res) {
        if (!used.test(res)) continue;
        declarations += declare_local(res, layout) + " ";
        reload += reload_local(res, layout) + " ";
        if (res != kResVf) everything += writeback_local(res, layout) + " ";
        if (text.fx.writes.test(res)) writeback += writeback_local(res, layout) + " ";
    }
    // A form that calls into the runtime (SYSCALL) writes everything back first and loads it again after.
    return declarations + resolve_tokens(text.text, layout, everything, reload) + " " + writeback;
}

}  // namespace

TestStats write_tests(const Analysis& analysis, const fs::path& dir, const EmitOptions& options) {
    TestStats stats;
    EmitContext ctx;
    ctx.promoted = options.promote;
    ctx.exact_flags = options.exact_flags;
    ctx.plan = plan_flags(find_flag_consumers(analysis));
    const EeImage& image = analysis.image();

    // Every distinct form in reached code, then every MMI instruction (found by decoding all encodings, so the
    // list does not come from the tables the translation uses).
    struct Form {
        u32 sites = 0;
    };
    std::map<u32, Form> forms;
    for (u32 a = analysis.code_start(); a < analysis.code_end(); a += 4) {
        if (!analysis.is_code(a)) continue;
        const Insn in = decode(image.word(a));
        if (has_delay_slot(in.op) || in.op == Op::Invalid) continue;
        ++forms[canonical_word(in)].sites;
    }
    stats.reached_forms = static_cast<u32>(forms.size());
    std::set<Op> mmi_seen;
    for (u32 function = 0; function < 64; ++function)
        for (u32 sa = 0; sa < 32; ++sa) {
            const u32 word = 0x7000'0000u | kA0 << 21 | kA1 << 16 | kA2 << 11 | sa << 6 | function;
            const Insn in = decode(word);
            if (in.op == Op::Invalid || op_class(in.op) != Class::Mmi || !mmi_seen.insert(in.op).second) continue;
            forms.try_emplace(canonical_word(in));
        }
    // MADD, MADDU, MULT1 and the like are MulDiv-class MMI-space instructions: include them too.
    for (u32 function = 0; function < 64; ++function) {
        const Insn in = decode(0x7000'0000u | kA0 << 21 | kA1 << 16 | kA2 << 11 | function);
        if (in.op != Op::Invalid && op_class(in.op) != Class::Mmi) forms.try_emplace(canonical_word(in));
    }
    stats.forms = static_cast<u32>(forms.size());

    std::string body =
        "// Generated by p3fes-tool recompile --stage tests. Do not edit.\n#include \"cpu/guest.h\"\n#include "
        "\"tests.h\"\n\n"
        "namespace guest_tests {\nusing namespace p3fes::cpu;\nusing p3fes::u8;\nusing p3fes::u16;\nusing p3fes::u32;\n"
        "using p3fes::u64;\nusing p3fes::s8;\nusing p3fes::s16;\nusing p3fes::s32;\nusing p3fes::s64;\n\n";
    std::string table = "const FormTest kForms[] = {\n";
    u32 n = 0;
    for (const auto& [word, form] : forms) {
        const Insn in = decode(word);
        const auto text = emit_insn(ctx, in, kTestCodeBase, nullptr);
        if (!text) fail("no translation for the form {}", disassemble(in, kTestCodeBase));
        body += std::format("void form_{:04d}([[maybe_unused]] Context& c) {{ {} }}\n", n, form_body(ctx, *text));
        table += std::format("    {{{}, 0x{:08x}u, form_{:04d}, {}}},\n", c_string(disassemble(in, kTestCodeBase)),
                             word, n, form.sites);
        ++n;
    }
    body += "\n";
    table += std::format("}};\nconst unsigned long long kFormCount = {};\n\n", n);

    // Each branch fixture installs its own verified targets, including alternate-link continuations.
    std::string branches;
    EmitOptions branch_options = options;
    branch_options.bindings = nullptr;  // Synthetic code can share addresses with bindings in the game.
    std::string branch_table = "const BranchTest kBranches[] = {\n";
    u32 index = 0;
    for (u32 kind = 0; kind < static_cast<u32>(BranchKind::Count); ++kind)
        for (u32 variant = 0; variant < kBranchVariants; ++variant) {
            const BranchTestSource t = make_branch_test(static_cast<BranchKind>(kind), variant, index);
            const EeImage fake(make_elf(t.image, t.image.base));
            const Analysis a(fake);
            const Program p = emit_program(a, branch_options);
            for (const GeneratedFunction& f : p.functions) branches += f.text + "\n";
            branches += std::format("void branch_{}(Context& c) {{\n    static constexpr FunctionEntry targets[] = {{\n", index);
            for (const GeneratedFunction& f : p.functions)
                branches += std::format("        {{{}, {}}},\n", hex32(f.address), function_name(f.address));
            branches += std::format("    }};\n    set_function_table(targets, std::size(targets));\n    {}(c);\n}}\n",
                                    function_name(t.image.base));
            branches += std::format("const unsigned code_{}[] = {{", index);
            for (const u32 w : t.image.words) branches += std::format("0x{:08x}u,", w);
            branches += "};\n\n";
            branch_table +=
                std::format("    {{{}, {}, {}, 0x{:x}u, 0x{:x}u, 0x{:x}u, code_{}, {}, branch_{}}},\n", c_string(t.name),
                            kind, variant, t.image.base, t.image.base, t.callee, index, t.image.words.size(), index);
            ++index;
        }
    const u32 leaf = jal(0x003b1360);
    branches += detour_functions(0x003b1360, {91, 107}, leaf, branch_options);       // 0x003b14cc, 0x003b150c
    branches += detour_functions(0x0011d6d0, {13}, r_type(0x23, kA0, kA1, kV0), branch_options);  // 0x0011d704
    stats.branch_tests = index;
    branch_table += std::format("}};\nconst unsigned long long kBranchCount = {};\n", index);

    const std::string header =
        "// Generated by p3fes-tool recompile --stage tests. Do not edit.\n#pragma once\n#include \"cpu/context.h\"\n\n"
        "namespace guest_tests {\n" +
        std::format("inline constexpr bool kPromoted = {};\ninline constexpr bool kExactFlags = {};\n", options.promote,
                    options.exact_flags) +
        "struct FormTest {\n    const char* name;\n    unsigned word;\n    p3fes::cpu::GuestFn function;\n    unsigned "
        "sites;\n};\n"
        "struct BranchTest {\n    const char* name;\n    unsigned kind;\n    unsigned variant;\n    unsigned base;\n   "
        " unsigned entry;\n"
        "    unsigned callee;\n    const unsigned* code;\n    unsigned long long words;\n    p3fes::cpu::GuestFn "
        "function;\n"
        "};\n"
        "extern const FormTest kForms[];\nextern const unsigned long long kFormCount;\n"
        "extern const BranchTest kBranches[];\nextern const unsigned long long kBranchCount;\n}  // namespace "
        "guest_tests\n";
    // The branch tests' functions refer to each other, so declare them first.
    std::string declarations;
    {
        std::set<std::string> seen;
        std::string::size_type at = 0;
        while ((at = branches.find("\nvoid f_", at)) != std::string::npos) {
            const auto end = branches.find(" {\n", at);
            const std::string prototype = branches.substr(at + 1, end - at - 1) + ";\n";
            if (seen.insert(prototype).second) declarations += prototype;
            at = end;
        }
    }
    const std::string forms_cpp = body;
    const std::string includes =
        "// Generated by p3fes-tool recompile --stage tests. Do not edit.\n#include \"cpu/guest.h\"\n#include "
        "\"tests.h\"\n\n"
        "namespace guest_tests {\nusing namespace p3fes::cpu;\nusing p3fes::u8;\nusing p3fes::u16;\nusing p3fes::u32;\n"
        "using p3fes::u64;\nusing p3fes::s8;\nusing p3fes::s16;\nusing p3fes::s32;\nusing p3fes::s64;\n\n";
    write_if_changed(dir / "forms.cpp", forms_cpp + table + "}  // namespace guest_tests\n", stats);
    write_if_changed(dir / "branches.cpp",
                     includes + declarations + "\n" + branches + branch_table + "}  // namespace guest_tests\n", stats);
    write_if_changed(dir / "tests.h", header, stats);
    write_if_changed(dir / "sources.cmake",
                     "# Generated by p3fes-tool recompile --stage tests. Do not edit.\nset(P3FES_TEST_SOURCES\n"
                     "    ${CMAKE_CURRENT_LIST_DIR}/forms.cpp\n    ${CMAKE_CURRENT_LIST_DIR}/branches.cpp\n)\n",
                     stats);
    return stats;
}

}  // namespace p3fes::ee
