#pragma once
// VU0 in macro mode (COP2): the float operations that touch the MAC, status and clip flags, on top of the
// exact arithmetic in ps2float.h. Vectors are four raw float words, x in element 0 and w in element 3;
// `dest` is the destination mask as r5900.h's Insn::dest has it (x = 8, y = 4, z = 2, w = 1). A broadcast
// operand (bc, I or Q forms) is passed as the scalar to broadcast.
//
// Instructions that write the accumulator (ADDA, MULA, MADDA, MSUBA and the others) pass `c.vu_acc` as
// `out`; a destination of VF0, which cannot be written, passes nullptr (the flags still update). Results are
// written only for the lanes in `dest`, after every input has been read, so `out` may be one of the inputs.
// knowledge/fp_semantics.md gives the source of each flag rule.

#include "cpu/context.h"
#include "cpu/ps2float.h"

namespace p3fes::cpu::vu0 {

inline constexpr u8 kX = 8, kY = 4, kZ = 2, kW = 1;

enum class Fmac : u8 {
    Add,   // s + t
    Sub,   // s - t
    Mul,   // s * t
    Madd,  // ACC + s * t
    Msub,  // ACC - s * t
};

// Generated code uses the AVX2 operations and the integer model for cases that need the EE rounding circuit.
// MADD and MSUB read `acc`. Passing the same register for `out` and `acc` updates its overflow latch in the
// selected lanes. Generated register locals live for the duration of the call (noescape).
//
// The `_flags` forms also set the MAC flags of the lanes in `dest` (the other lanes' flags are cleared) and the
// status flag's Z, S, U and O bits and their sticky copies. The plain forms still maintain the accumulator
// overflow latch when the destination is ACC because later operations depend on it.
#define P3FES_NOESCAPE __attribute__((noescape))
P3FES_API void fmac(u8& acc_overflow, Fmac op, u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE acc, const u32* P3FES_NOESCAPE s,
          const u32* P3FES_NOESCAPE t, u8 dest);
P3FES_API void fmac_scalar(u8& acc_overflow, Fmac op, u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE acc, const u32* P3FES_NOESCAPE s, u32 t,
                 u8 dest);
P3FES_API void fmac_flags(Context& c, Fmac op, u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE acc,
                const u32* P3FES_NOESCAPE s, const u32* P3FES_NOESCAPE t, u8 dest);
P3FES_API void fmac_scalar_flags(Context& c, Fmac op, u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE acc,
                       const u32* P3FES_NOESCAPE s, u32 t, u8 dest);
// The same on the context's own accumulator and with flags: what the checks compare with the exact versions.
P3FES_API void fmac(Context& c, Fmac op, u32* out, const u32* s, const u32* t, u8 dest);
P3FES_API void fmac_scalar(Context& c, Fmac op, u32* out, const u32* s, u32 t, u8 dest);
// OPMULA (ACC.xyz = s.yzx * t.zxy) and OPMSUB (out.xyz = ACC.xyz - s.yzx * t.zxy).
P3FES_API void opmula(u8& acc_overflow, u32* P3FES_NOESCAPE acc, const u32* P3FES_NOESCAPE s, const u32* P3FES_NOESCAPE t);
P3FES_API void opmsub(u8& acc_overflow, u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE acc, const u32* P3FES_NOESCAPE s,
            const u32* P3FES_NOESCAPE t);
P3FES_API void opmula_flags(Context& c, u32* P3FES_NOESCAPE acc, const u32* P3FES_NOESCAPE s, const u32* P3FES_NOESCAPE t);
P3FES_API void opmsub_flags(Context& c, u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE acc, const u32* P3FES_NOESCAPE s,
                  const u32* P3FES_NOESCAPE t);
P3FES_API void opmula(Context& c, const u32* s, const u32* t);
P3FES_API void opmsub(Context& c, u32* out, const u32* s, const u32* t);

// The same operations lane by lane on the exact integer model: what `p3fes-tool cpu --model` compares the
// versions above with.
namespace exact {
P3FES_API void fmac(Context& c, Fmac op, u32* out, const u32* s, const u32* t, u8 dest);
P3FES_API void fmac_scalar(Context& c, Fmac op, u32* out, const u32* s, u32 t, u8 dest);
P3FES_API void opmula(Context& c, const u32* s, const u32* t);
P3FES_API void opmsub(Context& c, u32* out, const u32* s, const u32* t);
}  // namespace exact

// MAX, MINI, ABS, ITOF and FTOI with 0, 4, 12 or 15 fraction bits: no flags.
P3FES_API void vmax(u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE s, const u32* P3FES_NOESCAPE t, u8 dest);
P3FES_API void vmax_scalar(u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE s, u32 t, u8 dest);
P3FES_API void vmini(u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE s, const u32* P3FES_NOESCAPE t, u8 dest);
P3FES_API void vmini_scalar(u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE s, u32 t, u8 dest);
P3FES_API void vabs(u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE s, u8 dest);
P3FES_API void vitof(u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE s, unsigned fraction_bits, u8 dest);
P3FES_API void vftoi(u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE s, unsigned fraction_bits, u8 dest);
// MOVE, MR32 (x, y, z, w become y, z, w, x) and MFIR (a sign-extended integer register in every lane).
P3FES_API void vmove(u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE s, u8 dest);
P3FES_API void vmr32(u32* P3FES_NOESCAPE out, const u32* P3FES_NOESCAPE s, u8 dest);
P3FES_API void vbroadcast(u32* P3FES_NOESCAPE out, u32 value, u8 dest);

// CLIP: compares s.xyz with +/-|t_w| and shifts the six results into the clip flag history.
P3FES_API void vclip(Context& c, const u32* s, u32 t_w);

// DIV, SQRT and RSQRT return Q; the operands are the selected fields of the source registers. The `_flags` forms
// also set the status flag's I and D bits (and their sticky copies) in the context. They leave the MAC flags
// alone.
P3FES_API u32 vdiv_value(u32 fs, u32 ft);
P3FES_API u32 vsqrt_value(u32 ft);
P3FES_API u32 vrsqrt_value(u32 fs, u32 ft);
P3FES_API u32 vdiv_flags(Context& c, u32 fs, u32 ft);
P3FES_API u32 vsqrt_flags(Context& c, u32 ft);
P3FES_API u32 vrsqrt_flags(Context& c, u32 fs, u32 ft);
// The same on the context's own Q.
P3FES_API void vdiv(Context& c, u32 fs, u32 ft);
P3FES_API void vsqrt(Context& c, u32 ft);
P3FES_API void vrsqrt(Context& c, u32 fs, u32 ft);

// CFC2 and CTC2 on VU0 controls. Registers 0-15 are integers, 16 status, 17 MAC,
// 18 clip, 19 revision, 20 R, 21 I, 22 Q, 23 zero. Reads of 24-27 mirror 28-31.
// Writing CMSAR1 would launch VU1 and stops at the instruction.
P3FES_API void reset_control();  // start a new machine with both units idle and debug interrupts disabled
void reset_units(Context& c, bool include_vu0);  // completed library reset of VU1 or both units
P3FES_API u32 cfc2(const Context& c, unsigned reg, u32 pc);
P3FES_API void ctc2(Context& c, unsigned reg, u32 value, u32 pc);

}  // namespace p3fes::cpu::vu0
