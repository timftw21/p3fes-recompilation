#pragma once
// VU micro-mode instruction decoding and disassembly (VU0 and VU1 microprograms). Each instruction is a
// 64-bit pair: the lower word (integer, load/store, branch, FDIV and EFU operations) at the lower address,
// the upper word (FMAC operations and the I, E, M, D and T flags) above it. With the I flag set the lower
// word is a 32-bit float loaded into the I register. Sources: the VU User's Manual's encodings as ps2tek
// describes them (DESIGN.txt section 6).

#include "common/bytes.h"

namespace p3fes::vu {

#define P3FES_VU_UPPER_OPS(X)                                                                                  \
    X(UInvalid, "invalid") X(ADDbc, "add") X(SUBbc, "sub") X(MADDbc, "madd") X(MSUBbc, "msub")               \
    X(MAXbc, "max") X(MINIbc, "mini") X(MULbc, "mul") X(MULq, "mulq") X(MAXi, "maxi") X(MULi, "muli")       \
    X(MINIi, "minii") X(ADDq, "addq") X(MADDq, "maddq") X(ADDi, "addi") X(MADDi, "maddi") X(SUBq, "subq")   \
    X(MSUBq, "msubq") X(SUBi, "subi") X(MSUBi, "msubi") X(ADD, "add") X(MADD, "madd") X(MUL, "mul")         \
    X(MAX, "max") X(SUB, "sub") X(MSUB, "msub") X(OPMSUB, "opmsub") X(MINI, "mini") X(ADDAbc, "adda")       \
    X(SUBAbc, "suba") X(MADDAbc, "madda") X(MSUBAbc, "msuba") X(ITOF0, "itof0") X(ITOF4, "itof4")           \
    X(ITOF12, "itof12") X(ITOF15, "itof15") X(FTOI0, "ftoi0") X(FTOI4, "ftoi4") X(FTOI12, "ftoi12")         \
    X(FTOI15, "ftoi15") X(MULAbc, "mula") X(MULAq, "mulaq") X(ABS, "abs") X(MULAi, "mulai") X(CLIP, "clipw")\
    X(ADDAq, "addaq") X(MADDAq, "maddaq") X(ADDAi, "addai") X(MADDAi, "maddai") X(SUBAq, "subaq")           \
    X(MSUBAq, "msubaq") X(SUBAi, "subai") X(MSUBAi, "msubai") X(ADDA, "adda") X(MADDA, "madda")             \
    X(MULA, "mula") X(SUBA, "suba") X(MSUBA, "msuba") X(OPMULA, "opmula") X(NOP, "nop")

#define P3FES_VU_LOWER_OPS(X)                                                                                  \
    X(LInvalid, "invalid") X(LQ, "lq") X(SQ, "sq") X(ILW, "ilw") X(ISW, "isw") X(IADDIU, "iaddiu")           \
    X(ISUBIU, "isubiu") X(FCEQ, "fceq") X(FCSET, "fcset") X(FCAND, "fcand") X(FCOR, "fcor") X(FSEQ, "fseq")  \
    X(FSSET, "fsset") X(FSAND, "fsand") X(FSOR, "fsor") X(FMEQ, "fmeq") X(FMAND, "fmand") X(FMOR, "fmor")   \
    X(FCGET, "fcget") X(B, "b") X(BAL, "bal") X(JR, "jr") X(JALR, "jalr") X(IBEQ, "ibeq") X(IBNE, "ibne")   \
    X(IBLTZ, "ibltz") X(IBGTZ, "ibgtz") X(IBLEZ, "iblez") X(IBGEZ, "ibgez") X(IADD, "iadd") X(ISUB, "isub")  \
    X(IADDI, "iaddi") X(IAND, "iand") X(IOR, "ior") X(MOVE, "move") X(MR32, "mr32") X(LQI, "lqi")           \
    X(SQI, "sqi") X(LQD, "lqd") X(SQD, "sqd") X(DIV, "div") X(SQRT, "sqrt") X(RSQRT, "rsqrt")               \
    X(WAITQ, "waitq") X(MTIR, "mtir") X(MFIR, "mfir") X(ILWR, "ilwr") X(ISWR, "iswr") X(RNEXT, "rnext")     \
    X(RGET, "rget") X(RINIT, "rinit") X(RXOR, "rxor") X(MFP, "mfp") X(XTOP, "xtop") X(XITOP, "xitop")       \
    X(XGKICK, "xgkick") X(ESADD, "esadd") X(ERSADD, "ersadd") X(ELENG, "eleng") X(ERLENG, "erleng")         \
    X(EATANxy, "eatanxy") X(EATANxz, "eatanxz") X(ESUM, "esum") X(ESQRT, "esqrt") X(ERSQRT, "ersqrt")       \
    X(ERCPR, "ercpr") X(WAITP, "waitp") X(ESIN, "esin") X(EATAN, "eatan") X(EEXP, "eexp")                   \
    X(LoiImmediate, "loi")

enum class Upper : u8 {
#define P3FES_X(name, text) name,
    P3FES_VU_UPPER_OPS(P3FES_X)
#undef P3FES_X
        Count
};

enum class Lower : u8 {
#define P3FES_X(name, text) name,
    P3FES_VU_LOWER_OPS(P3FES_X)
#undef P3FES_X
        Count
};

struct Pair {
    u32 lower_word = 0, upper_word = 0;
    Upper upper = Upper::UInvalid;
    Lower lower = Lower::LInvalid;  // Lower::LoiImmediate when the I flag is set
    bool i = false, e = false, m = false, d = false, t = false;
    u8 upper_bc = 0;

    bool valid() const { return upper != Upper::UInvalid && lower != Lower::LInvalid; }
};

Pair decode(u32 lower_word, u32 upper_word);
std::string upper_mnemonic(const Pair& p);
std::string_view lower_mnemonic(Lower op);
bool lower_is_branch(Lower op);  // has a delay slot (B, BAL, JR, JALR, IBxx)
s32 branch_offset(const Pair& p);  // in instructions, relative to the next pair (B, BAL, IBxx)
std::string disassemble(const Pair& p, u32 index);  // index: instruction number in micro memory

}  // namespace p3fes::vu
