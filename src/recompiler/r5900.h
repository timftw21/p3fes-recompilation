#pragma once
// MIPS R5900 (Emotion Engine core) instruction decoding and disassembly: MIPS III with the R5900's MIPS IV
// subset, the 128-bit multimedia instructions (MMI), COP0, the single-precision FPU (COP1) and VU0 macro
// mode (COP2). Sources: the EE Core Instruction Set Manual's encoding tables as ps2tek and PS2SDK describe
// them (DESIGN.txt section 6). Reserved encodings decode as Op::Invalid.

#include "common/bytes.h"

namespace p3fes::ee {

// Instruction classes for censuses and analysis.
enum class Class : u8 {
    Invalid,
    Integer,    // ALU, shifts, moves, HI/LO, SA
    MulDiv,     // MULT/DIV and their pipeline-1 and MADD forms
    Branch,     // conditional branches (PC-relative)
    Jump,       // J, JAL, JR, JALR
    Load,
    Store,
    Mmi,        // 128-bit multimedia (parallel) instructions
    Fpu,        // COP1
    Vu0Macro,   // COP2 macro instructions and transfers
    Cop0,       // system control coprocessor
    System,     // SYSCALL, BREAK, SYNC, CACHE, PREF
    Trap,       // conditional traps
};

#define P3FES_EE_OPS(X)                                                                                     \
    X(Invalid, "invalid", Invalid)                                                                          \
    /* SPECIAL */                                                                                           \
    X(SLL, "sll", Integer) X(SRL, "srl", Integer) X(SRA, "sra", Integer) X(SLLV, "sllv", Integer)          \
    X(SRLV, "srlv", Integer) X(SRAV, "srav", Integer) X(JR, "jr", Jump) X(JALR, "jalr", Jump)               \
    X(MOVZ, "movz", Integer) X(MOVN, "movn", Integer) X(SYSCALL, "syscall", System)                         \
    X(BREAK, "break", System) X(SYNC, "sync", System) X(SYNC_P, "sync.p", System) X(MFHI, "mfhi", Integer) \
    X(MTHI, "mthi", Integer) X(MFLO, "mflo", Integer) X(MTLO, "mtlo", Integer) X(DSLLV, "dsllv", Integer)  \
    X(DSRLV, "dsrlv", Integer) X(DSRAV, "dsrav", Integer) X(MULT, "mult", MulDiv) X(MULTU, "multu", MulDiv) \
    X(DIV, "div", MulDiv) X(DIVU, "divu", MulDiv) X(ADD, "add", Integer) X(ADDU, "addu", Integer)           \
    X(SUB, "sub", Integer) X(SUBU, "subu", Integer) X(AND, "and", Integer) X(OR, "or", Integer)             \
    X(XOR, "xor", Integer) X(NOR, "nor", Integer) X(MFSA, "mfsa", Integer) X(MTSA, "mtsa", Integer)        \
    X(SLT, "slt", Integer) X(SLTU, "sltu", Integer) X(DADD, "dadd", Integer) X(DADDU, "daddu", Integer)    \
    X(DSUB, "dsub", Integer) X(DSUBU, "dsubu", Integer) X(TGE, "tge", Trap) X(TGEU, "tgeu", Trap)           \
    X(TLT, "tlt", Trap) X(TLTU, "tltu", Trap) X(TEQ, "teq", Trap) X(TNE, "tne", Trap)                       \
    X(DSLL, "dsll", Integer) X(DSRL, "dsrl", Integer) X(DSRA, "dsra", Integer) X(DSLL32, "dsll32", Integer)\
    X(DSRL32, "dsrl32", Integer) X(DSRA32, "dsra32", Integer)                                               \
    /* REGIMM */                                                                                            \
    X(BLTZ, "bltz", Branch) X(BGEZ, "bgez", Branch) X(BLTZL, "bltzl", Branch) X(BGEZL, "bgezl", Branch)    \
    X(TGEI, "tgei", Trap) X(TGEIU, "tgeiu", Trap) X(TLTI, "tlti", Trap) X(TLTIU, "tltiu", Trap)             \
    X(TEQI, "teqi", Trap) X(TNEI, "tnei", Trap) X(BLTZAL, "bltzal", Branch) X(BGEZAL, "bgezal", Branch)    \
    X(BLTZALL, "bltzall", Branch) X(BGEZALL, "bgezall", Branch) X(MTSAB, "mtsab", Integer)                  \
    X(MTSAH, "mtsah", Integer)                                                                              \
    /* primary */                                                                                           \
    X(J, "j", Jump) X(JAL, "jal", Jump) X(BEQ, "beq", Branch) X(BNE, "bne", Branch) X(BLEZ, "blez", Branch)\
    X(BGTZ, "bgtz", Branch) X(ADDI, "addi", Integer) X(ADDIU, "addiu", Integer) X(SLTI, "slti", Integer)   \
    X(SLTIU, "sltiu", Integer) X(ANDI, "andi", Integer) X(ORI, "ori", Integer) X(XORI, "xori", Integer)    \
    X(LUI, "lui", Integer) X(BEQL, "beql", Branch) X(BNEL, "bnel", Branch) X(BLEZL, "blezl", Branch)       \
    X(BGTZL, "bgtzl", Branch) X(DADDI, "daddi", Integer) X(DADDIU, "daddiu", Integer) X(LDL, "ldl", Load)  \
    X(LDR, "ldr", Load) X(LQ, "lq", Load) X(SQ, "sq", Store) X(LB, "lb", Load) X(LH, "lh", Load)           \
    X(LWL, "lwl", Load) X(LW, "lw", Load) X(LBU, "lbu", Load) X(LHU, "lhu", Load) X(LWR, "lwr", Load)      \
    X(LWU, "lwu", Load) X(SB, "sb", Store) X(SH, "sh", Store) X(SWL, "swl", Store) X(SW, "sw", Store)      \
    X(SDL, "sdl", Store) X(SDR, "sdr", Store) X(SWR, "swr", Store) X(CACHE, "cache", System)                \
    X(LWC1, "lwc1", Load) X(PREF, "pref", System) X(LQC2, "lqc2", Load) X(LD, "ld", Load)                  \
    X(SWC1, "swc1", Store) X(SQC2, "sqc2", Store) X(SD, "sd", Store)                                        \
    /* MMI */                                                                                               \
    X(MADD, "madd", MulDiv) X(MADDU, "maddu", MulDiv) X(PLZCW, "plzcw", Mmi) X(MFHI1, "mfhi1", Integer)    \
    X(MTHI1, "mthi1", Integer) X(MFLO1, "mflo1", Integer) X(MTLO1, "mtlo1", Integer)                        \
    X(MULT1, "mult1", MulDiv) X(MULTU1, "multu1", MulDiv) X(DIV1, "div1", MulDiv) X(DIVU1, "divu1", MulDiv)\
    X(MADD1, "madd1", MulDiv) X(MADDU1, "maddu1", MulDiv) X(PMFHL_LW, "pmfhl.lw", Mmi)                      \
    X(PMFHL_UW, "pmfhl.uw", Mmi) X(PMFHL_SLW, "pmfhl.slw", Mmi) X(PMFHL_LH, "pmfhl.lh", Mmi)               \
    X(PMFHL_SH, "pmfhl.sh", Mmi) X(PMTHL_LW, "pmthl.lw", Mmi) X(PSLLH, "psllh", Mmi) X(PSRLH, "psrlh", Mmi)\
    X(PSRAH, "psrah", Mmi) X(PSLLW, "psllw", Mmi) X(PSRLW, "psrlw", Mmi) X(PSRAW, "psraw", Mmi)            \
    /* MMI0 */                                                                                              \
    X(PADDW, "paddw", Mmi) X(PSUBW, "psubw", Mmi) X(PCGTW, "pcgtw", Mmi) X(PMAXW, "pmaxw", Mmi)            \
    X(PADDH, "paddh", Mmi) X(PSUBH, "psubh", Mmi) X(PCGTH, "pcgth", Mmi) X(PMAXH, "pmaxh", Mmi)            \
    X(PADDB, "paddb", Mmi) X(PSUBB, "psubb", Mmi) X(PCGTB, "pcgtb", Mmi) X(PADDSW, "paddsw", Mmi)          \
    X(PSUBSW, "psubsw", Mmi) X(PEXTLW, "pextlw", Mmi) X(PPACW, "ppacw", Mmi) X(PADDSH, "paddsh", Mmi)      \
    X(PSUBSH, "psubsh", Mmi) X(PEXTLH, "pextlh", Mmi) X(PPACH, "ppach", Mmi) X(PADDSB, "paddsb", Mmi)      \
    X(PSUBSB, "psubsb", Mmi) X(PEXTLB, "pextlb", Mmi) X(PPACB, "ppacb", Mmi) X(PEXT5, "pext5", Mmi)        \
    X(PPAC5, "ppac5", Mmi)                                                                                  \
    /* MMI1 */                                                                                              \
    X(PABSW, "pabsw", Mmi) X(PCEQW, "pceqw", Mmi) X(PMINW, "pminw", Mmi) X(PADSBH, "padsbh", Mmi)          \
    X(PABSH, "pabsh", Mmi) X(PCEQH, "pceqh", Mmi) X(PMINH, "pminh", Mmi) X(PCEQB, "pceqb", Mmi)            \
    X(PADDUW, "padduw", Mmi) X(PSUBUW, "psubuw", Mmi) X(PEXTUW, "pextuw", Mmi) X(PADDUH, "padduh", Mmi)    \
    X(PSUBUH, "psubuh", Mmi) X(PEXTUH, "pextuh", Mmi) X(PADDUB, "paddub", Mmi) X(PSUBUB, "psubub", Mmi)    \
    X(PEXTUB, "pextub", Mmi) X(QFSRV, "qfsrv", Mmi)                                                         \
    /* MMI2 */                                                                                              \
    X(PMADDW, "pmaddw", Mmi) X(PSLLVW, "psllvw", Mmi) X(PSRLVW, "psrlvw", Mmi) X(PMSUBW, "pmsubw", Mmi)    \
    X(PMFHI, "pmfhi", Mmi) X(PMFLO, "pmflo", Mmi) X(PINTH, "pinth", Mmi) X(PMULTW, "pmultw", Mmi)          \
    X(PDIVW, "pdivw", Mmi) X(PCPYLD, "pcpyld", Mmi) X(PMADDH, "pmaddh", Mmi) X(PHMADH, "phmadh", Mmi)      \
    X(PAND, "pand", Mmi) X(PXOR, "pxor", Mmi) X(PMSUBH, "pmsubh", Mmi) X(PHMSBH, "phmsbh", Mmi)            \
    X(PEXEH, "pexeh", Mmi) X(PREVH, "prevh", Mmi) X(PMULTH, "pmulth", Mmi) X(PDIVBW, "pdivbw", Mmi)        \
    X(PEXEW, "pexew", Mmi) X(PROT3W, "prot3w", Mmi)                                                         \
    /* MMI3 */                                                                                              \
    X(PMADDUW, "pmadduw", Mmi) X(PSRAVW, "psravw", Mmi) X(PMTHI, "pmthi", Mmi) X(PMTLO, "pmtlo", Mmi)      \
    X(PINTEH, "pinteh", Mmi) X(PMULTUW, "pmultuw", Mmi) X(PDIVUW, "pdivuw", Mmi) X(PCPYUD, "pcpyud", Mmi)  \
    X(POR, "por", Mmi) X(PNOR, "pnor", Mmi) X(PEXCH, "pexch", Mmi) X(PCPYH, "pcpyh", Mmi)                  \
    X(PEXCW, "pexcw", Mmi)                                                                                  \
    /* COP0 */                                                                                              \
    X(MFC0, "mfc0", Cop0) X(MTC0, "mtc0", Cop0) X(BC0F, "bc0f", Branch) X(BC0T, "bc0t", Branch)            \
    X(BC0FL, "bc0fl", Branch) X(BC0TL, "bc0tl", Branch) X(TLBR, "tlbr", Cop0) X(TLBWI, "tlbwi", Cop0)      \
    X(TLBWR, "tlbwr", Cop0) X(TLBP, "tlbp", Cop0) X(ERET, "eret", Cop0) X(EI, "ei", Cop0) X(DI, "di", Cop0) \
    /* COP1 */                                                                                              \
    X(MFC1, "mfc1", Fpu) X(CFC1, "cfc1", Fpu) X(MTC1, "mtc1", Fpu) X(CTC1, "ctc1", Fpu)                    \
    X(BC1F, "bc1f", Branch) X(BC1T, "bc1t", Branch) X(BC1FL, "bc1fl", Branch) X(BC1TL, "bc1tl", Branch)    \
    X(ADD_S, "add.s", Fpu) X(SUB_S, "sub.s", Fpu) X(MUL_S, "mul.s", Fpu) X(DIV_S, "div.s", Fpu)            \
    X(SQRT_S, "sqrt.s", Fpu) X(ABS_S, "abs.s", Fpu) X(MOV_S, "mov.s", Fpu) X(NEG_S, "neg.s", Fpu)          \
    X(RSQRT_S, "rsqrt.s", Fpu) X(ADDA_S, "adda.s", Fpu) X(SUBA_S, "suba.s", Fpu) X(MULA_S, "mula.s", Fpu)  \
    X(MADD_S, "madd.s", Fpu) X(MSUB_S, "msub.s", Fpu) X(MADDA_S, "madda.s", Fpu)                            \
    X(MSUBA_S, "msuba.s", Fpu) X(CVT_W_S, "cvt.w.s", Fpu) X(MAX_S, "max.s", Fpu) X(MIN_S, "min.s", Fpu)    \
    X(C_F_S, "c.f.s", Fpu) X(C_EQ_S, "c.eq.s", Fpu) X(C_LT_S, "c.lt.s", Fpu) X(C_LE_S, "c.le.s", Fpu)      \
    X(CVT_S_W, "cvt.s.w", Fpu)                                                                              \
    /* COP2 transfers and branches */                                                                       \
    X(QMFC2, "qmfc2", Vu0Macro) X(CFC2, "cfc2", Vu0Macro) X(QMTC2, "qmtc2", Vu0Macro)                       \
    X(CTC2, "ctc2", Vu0Macro) X(BC2F, "bc2f", Branch) X(BC2T, "bc2t", Branch) X(BC2FL, "bc2fl", Branch)    \
    X(BC2TL, "bc2tl", Branch)                                                                               \
    /* VU0 macro, special1 */                                                                               \
    X(VADDbc, "vadd", Vu0Macro) X(VSUBbc, "vsub", Vu0Macro) X(VMADDbc, "vmadd", Vu0Macro)                   \
    X(VMSUBbc, "vmsub", Vu0Macro) X(VMAXbc, "vmax", Vu0Macro) X(VMINIbc, "vmini", Vu0Macro)                 \
    X(VMULbc, "vmul", Vu0Macro) X(VMULq, "vmulq", Vu0Macro) X(VMAXi, "vmaxi", Vu0Macro)                     \
    X(VMULi, "vmuli", Vu0Macro) X(VMINIi, "vminii", Vu0Macro) X(VADDq, "vaddq", Vu0Macro)                   \
    X(VMADDq, "vmaddq", Vu0Macro) X(VADDi, "vaddi", Vu0Macro) X(VMADDi, "vmaddi", Vu0Macro)                 \
    X(VSUBq, "vsubq", Vu0Macro) X(VMSUBq, "vmsubq", Vu0Macro) X(VSUBi, "vsubi", Vu0Macro)                   \
    X(VMSUBi, "vmsubi", Vu0Macro) X(VADD, "vadd", Vu0Macro) X(VMADD, "vmadd", Vu0Macro)                     \
    X(VMUL, "vmul", Vu0Macro) X(VMAX, "vmax", Vu0Macro) X(VSUB, "vsub", Vu0Macro) X(VMSUB, "vmsub", Vu0Macro)\
    X(VOPMSUB, "vopmsub", Vu0Macro) X(VMINI, "vmini", Vu0Macro) X(VIADD, "viadd", Vu0Macro)                 \
    X(VISUB, "visub", Vu0Macro) X(VIADDI, "viaddi", Vu0Macro) X(VIAND, "viand", Vu0Macro)                   \
    X(VIOR, "vior", Vu0Macro) X(VCALLMS, "vcallms", Vu0Macro) X(VCALLMSR, "vcallmsr", Vu0Macro)             \
    /* VU0 macro, special2 */                                                                               \
    X(VADDAbc, "vadda", Vu0Macro) X(VSUBAbc, "vsuba", Vu0Macro) X(VMADDAbc, "vmadda", Vu0Macro)             \
    X(VMSUBAbc, "vmsuba", Vu0Macro) X(VITOF0, "vitof0", Vu0Macro) X(VITOF4, "vitof4", Vu0Macro)             \
    X(VITOF12, "vitof12", Vu0Macro) X(VITOF15, "vitof15", Vu0Macro) X(VFTOI0, "vftoi0", Vu0Macro)           \
    X(VFTOI4, "vftoi4", Vu0Macro) X(VFTOI12, "vftoi12", Vu0Macro) X(VFTOI15, "vftoi15", Vu0Macro)           \
    X(VMULAbc, "vmula", Vu0Macro) X(VMULAq, "vmulaq", Vu0Macro) X(VABS, "vabs", Vu0Macro)                   \
    X(VMULAi, "vmulai", Vu0Macro) X(VCLIPw, "vclipw", Vu0Macro) X(VADDAq, "vaddaq", Vu0Macro)               \
    X(VMADDAq, "vmaddaq", Vu0Macro) X(VADDAi, "vaddai", Vu0Macro) X(VMADDAi, "vmaddai", Vu0Macro)           \
    X(VSUBAq, "vsubaq", Vu0Macro) X(VMSUBAq, "vmsubaq", Vu0Macro) X(VSUBAi, "vsubai", Vu0Macro)             \
    X(VMSUBAi, "vmsubai", Vu0Macro) X(VADDA, "vadda", Vu0Macro) X(VMADDA, "vmadda", Vu0Macro)               \
    X(VMULA, "vmula", Vu0Macro) X(VSUBA, "vsuba", Vu0Macro) X(VMSUBA, "vmsuba", Vu0Macro)                   \
    X(VOPMULA, "vopmula", Vu0Macro) X(VNOP, "vnop", Vu0Macro) X(VMOVE, "vmove", Vu0Macro)                   \
    X(VMR32, "vmr32", Vu0Macro) X(VLQI, "vlqi", Vu0Macro) X(VSQI, "vsqi", Vu0Macro) X(VLQD, "vlqd", Vu0Macro)\
    X(VSQD, "vsqd", Vu0Macro) X(VDIV, "vdiv", Vu0Macro) X(VSQRT, "vsqrt", Vu0Macro)                         \
    X(VRSQRT, "vrsqrt", Vu0Macro) X(VWAITQ, "vwaitq", Vu0Macro) X(VMTIR, "vmtir", Vu0Macro)                 \
    X(VMFIR, "vmfir", Vu0Macro) X(VILWR, "vilwr", Vu0Macro) X(VISWR, "viswr", Vu0Macro)                     \
    X(VRNEXT, "vrnext", Vu0Macro) X(VRGET, "vrget", Vu0Macro) X(VRINIT, "vrinit", Vu0Macro)                 \
    X(VRXOR, "vrxor", Vu0Macro)

enum class Op : u16 {
#define P3FES_X(name, text, cls) name,
    P3FES_EE_OPS(P3FES_X)
#undef P3FES_X
        Count
};

struct Insn {
    Op op = Op::Invalid;
    u32 word = 0;
    u8 rs = 0, rt = 0, rd = 0, sa = 0;  // COP1: fs = rd, ft = rt, fd = sa; COP2 macro: fs = rd, ft = rt, fd = sa
    u8 dest = 0;                         // VU0 macro destination mask (x = 8, y = 4, z = 2, w = 1)
    u8 bc = 0;                           // VU0 macro broadcast field (0 = x ... 3 = w)
    bool interlock = false;              // COP2 transfers: the .I form
    s32 imm = 0;                         // sign-extended 16-bit immediate (or the VU0 5-bit immediate)
    u32 uimm = 0;                        // zero-extended 16-bit immediate
    u32 target26 = 0;                    // J/JAL instruction index
};

Insn decode(u32 word);
std::string_view op_name(Op op);           // base mnemonic without the broadcast suffix
Class op_class(Op op);
std::string_view class_name(Class c);
std::string mnemonic(const Insn& insn);   // full mnemonic, e.g. "vaddx", "qmfc2.i", "sync.p"

// Control flow.
bool has_delay_slot(Op op);   // branches and jumps
bool is_likely(Op op);        // branch-likely: the delay slot runs only when taken
bool is_conditional_branch(Op op);
bool is_link(Op op);          // writes the return address (JAL, JALR, BxxAL)
u32 branch_target(const Insn& insn, u32 pc);  // conditional branches
u32 jump_target(const Insn& insn, u32 pc);    // J, JAL
// Memory access size in bytes for loads and stores (0 otherwise).
unsigned access_size(Op op);
// The integer register written by this instruction, or -1 for instructions with no GPR destination.
int gpr_dest(const Insn& in);

std::string disassemble(const Insn& insn, u32 pc);
std::string_view gpr_name(unsigned r);

}  // namespace p3fes::ee
