# Floating point, VU0 flag and integer rules in src/cpu/

The exact model in `src/cpu/ps2float.cpp` (EE FPU and the FMAC/FDIV arithmetic), `src/cpu/vu0.cpp` (VU0 macro
mode flags) and `src/cpu/guest.h` (integer and MMI helpers) is written from documentation, because there is no
PS2 to test on (DESIGN.txt section 6). This file gives the source of every rule and marks the ones no
documentation settles. `p3fes-tool cpu --model` lists the rule IDs each check depends on.

## What was read, and what was not

- **ps2tek** (https://psi-rockin.github.io/ps2tek/) was read for step 2, through a fetch tool that returns a
  summary, and only the first 200,000 of its 227,555 characters were reachable. The EE COP1 section gives the
  number format and nothing else: it has no FCR31 bit table and no per-instruction behaviour. The VU section gives
  the MAC, clip and status flag layouts and a few rules, and its status-flag text is cut off. The COP0 Status
  layout is complete. Anything below marked **ps2tek** is a statement found there.
- The **EE Core User's Manual**, the **EE Core Instruction Set Manual**, the **VU User's Manual** and the **MIPS
  III** manual were not available to read. Where a rule below cites one of them, it is recalled from memory and
  has not been checked against the published text. Each such rule is marked **recalled**.
- Rules whose only basis is how emulators behave are marked **UNVERIFIED (emulator-derived)**. No emulator source
  was copied or consulted; these are behaviours recalled from emulators' documented results.
- **UNVERIFIED (own choice)** marks a rule where nothing says what the hardware does and the model picked the
  simplest behaviour.

A rule marked UNVERIFIED must be checked against the game's observed behaviour first when a difference appears
(DESIGN.txt section 6).

## How the model was checked

The model's `add`, `sub`, `mul`, `div`, `sqrt`, `madd`, `to_int` and `from_int` were compared with the host's SSE
unit in round-toward-zero mode with flush-to-zero and denormals-are-zero on, over 28.9 million random operand
pairs (exponent windows chosen so results are mostly in range, with zero and all-ones mantissas over-weighted).
`rsqrt` was compared with a double-precision computation. There were no mismatches except where the model
deliberately differs: F-ADD-ALIGN (below) and the cases where the host would produce an infinity or NaN. This
shows the integer code truncates exactly; it says nothing about the hardware. That harness was a throwaway;
`cpu --model` is the permanent comparison, against the fast paths the generated code uses.

## Flags the generated code does not compute

The rules below that set flags (F-FCR31-CAUSE, F-VU-MAC, F-VU-MAC-MASK, F-VU-STATUS, F-VU-FDIV, F-VU-CLIP) describe
the model, which `cpu --model` checks in full. Generated code computes a flag class only when reached code can read
it (`recompile --flags lazy`, the default; `--flags exact` computes all of them). `recompile --stage analysis`
reports the readers under `flag_consumers`: in the supported executable no reached instruction is a CFC1 of FCR31
or a CFC2 of the VU0 status, MAC or clip register (CFC2 reads Q, and registers 28 and 29, which stop), so FCR31's
cause and sticky bits and VU0's MAC, status and clip flags are not computed; FCR31's condition bit, read by 878
BC1F and BC1T sites, always is. A flag nobody reads cannot show in the game's behaviour, but it is state a save of
the thread context would carry: if the kernel binding ever saves FCR31 or VU0's flags and a game reads them back
after a switch, the first CFC1 or CFC2 of that kind makes the analysis report it and the library needs
regenerating.

## Number format and arithmetic (`ps2f::`)

| ID | Rule | Source | Status |
|---|---|---|---|
| F-FMT | A float is sign, 8-bit exponent, 23-bit fraction. Exponent 0 is zero; otherwise the value is `(-1)^s * 2^(e-127) * 1.fraction`. | ps2tek, EE COP1 floating point format | documented |
| F-FLUSH-IN | Every arithmetic operation reads a denormal (exponent 0, fraction not 0) as a zero with the same sign. ADD, SUB, MUL, DIV, SQRT, RSQRT, MADD, MSUB, the accumulator forms, CVT, compares, MAX and MIN flush. ABS, NEG, MOV and the VU's ABS copy bits and do not. | ps2tek ("a denormal is automatically truncated to zero") for the arithmetic; the bitwise ones are UNVERIFIED (own choice) | documented / UNVERIFIED (own choice) for ABS, NEG, MOV |
| F-EXP255 | Exponent 255 is an ordinary finite number, `2^128 * 1.fraction`, with no NaN or infinity. | ps2tek; DESIGN.txt section 2 | documented |
| F-EXP255-OPERANDS | An exponent-255 operand takes part in arithmetic with its real value (for example `0x7F800000 * 0.5 = 0x7F000000`). Emulators clamp such inputs to the largest finite value first, which gives different results when the other operand pulls the result back into range. | none | UNVERIFIED (own choice) |
| F-RZ | Every result is truncated toward zero (the magnitude is rounded down). | ps2tek ("the rounding mode is always forced to round-towards-zero") | documented |
| F-RZ-EXACT | The truncation is of the infinitely precise result. ps2tek adds that the PS2 "uses a quirky version where the least-significant-bit may vary after a round" and says no more. The model has no such variation. | none | UNVERIFIED |
| F-ADD-ALIGN | In ADD and SUB, an operand whose exponent is 25 or more below the other's does not take part: the result is the larger operand (so `1.0 - 2^-25 = 1.0`, where exact truncation would give `0x3F7FFFFF`). For exponent differences below 25 the result is the exact sum truncated. This is the one place the model differs from host round-toward-zero arithmetic. It is the adder's guard-bit behaviour as emulators implement it; whether VU0 shares it is not known. | none | UNVERIFIED (emulator-derived). To switch it off, drop the `shift >= 25` line in `ps2f::add`. |
| F-MUL | MUL is the 48-bit product of the two 24-bit significands truncated to 24 bits. | none beyond F-RZ | UNVERIFIED (multiplier rounding corner cases) |
| F-DIV | DIV is the exact quotient truncated. | none beyond F-RZ | UNVERIFIED (the hardware divider is not documented) |
| F-SQRT | SQRT is the exact `sqrt(\|x\|)` truncated; RSQRT is the exact `a / sqrt(\|b\|)` truncated. A negative operand uses its magnitude and raises the invalid flag. A negative zero is not negative. A zero operand gives +0. | ps2tek says negative input to SQRT raises I (text cut off); the rest none | UNVERIFIED (emulator-derived) |
| F-OVF | A result whose exponent would be 255 or more (after truncation) becomes `sign \| 0x7F7FFFFF` and raises overflow. An exponent-255 input that passes through unchanged (`x + 0`) also saturates. | DESIGN.txt section 2; ps2tek (VU: overflow when the exponent field is 0xFF) | documented for the saturation; UNVERIFIED for pass-through |
| F-UNF | A nonzero result whose exponent would be 0 or less becomes a zero with the result's sign and raises underflow. An exact zero raises nothing. | DESIGN.txt section 2 | documented |
| F-ZERO-SIGN | `x - x` and `x + -x` give +0; `-0 + -0` gives -0; `+0 + -0` gives +0; a product or quotient with a zero operand has the sign of the XOR of the operand signs (RSQRT with a zero `a`: the sign of `a`); an underflowed result keeps the result's sign; SQRT of a zero gives +0. | none (IEEE round-toward-zero conventions) | UNVERIFIED (own choice) |
| F-DIV-ZERO | A divisor of zero (after flushing) gives `0x7F7FFFFF` with the XOR of the operand signs, raising divide-by-zero, or invalid when the dividend is also zero. RSQRT with a zero `b` gives `0x7F7FFFFF` with the sign of `a`. | ps2tek, VU status flags: D for division by zero except 0/0, I for 0/0 (flags); the result value is emulator-derived | flags documented for the VU; UNVERIFIED (emulator-derived) for the value and for the FPU |
| F-MADD-STAGES | MADD and MSUB (EE FPU and VU) truncate the product to a float first, then add or subtract it with the adder's rules (never fused). Flags come from the final result only: an overflow or underflow of the product alone raises nothing. | DESIGN.txt section 2 for "never fuse"; the flag handling is none | documented for never-fuse; UNVERIFIED (own choice) for the intermediate flags |
| F-CVTWS | CVT.W.S and VU FTOI truncate toward zero and saturate to `0x7FFFFFFF` or `0x80000000`; a zero or denormal gives 0; exponent 255 saturates. They raise no flags. FTOI4, FTOI12 and FTOI15 scale by 2^4, 2^12 and 2^15 before truncating. | DESIGN.txt section 2 ("CVT.W.S saturates") | documented for saturation; UNVERIFIED (own choice) for the flags |
| F-CVTSW | CVT.S.W and VU ITOF truncate toward zero when the integer needs more than 24 bits (`0x01000003` gives `0x4B800001`; round-to-nearest would give `0x4B800002`). ITOF4, ITOF12 and ITOF15 then subtract 4, 12 or 15 from the exponent. | none beyond F-RZ | UNVERIFIED (own choice) |
| F-CMP | C.EQ, C.LT and C.LE compare the numeric order of flushed values, so `-0 == +0` and a denormal equals zero. C.F is false. | MIPS III (compare) | recalled |
| F-MAXMIN | MAX and MIN return the flushed operand that is larger or smaller, ordering `-0` below `+0`. | none | UNVERIFIED (own choice) |

## EE FPU (`fpu::`)

| ID | Rule | Source | Status |
|---|---|---|---|
| F-FCR31-LAYOUT | FCR31: C bit 23; cause bits I 17, D 16, O 15, U 14; sticky bits SI 6, SD 5, SO 4, SU 3. CTC1 keeps only those bits (`0x0083C078`). CFC1 of FCR31 reports them with bit 24 (flush to zero) and bit 0 (rounding mode toward zero) set (`\| 0x01000001`). FCR0 reads `0x2E00`. CFC1 of any other register reads 0. | ps2tek names `fcr0` and `fcr31` without a bit table; the layout is **recalled** from the EE Core User's Manual and agrees with every emulator | UNVERIFIED (recalled, not checked against the manual) |
| F-FCR31-CAUSE | An operation clears the cause bits it can raise, then sets those it raised together with their sticky bits. ADD, SUB, MUL, MADD, MSUB and the accumulator forms own O and U; DIV and RSQRT own I, D, O and U; SQRT owns I and D; ABS, NEG, MAX and MIN clear O and U; MOV, CVT and the compares touch nothing but C. Sticky bits are cleared only by CTC1. | none | UNVERIFIED (emulator-derived) |

## VU0 macro mode (`vu0::`)

| ID | Rule | Source | Status |
|---|---|---|---|
| F-VU-MAC | The MAC flag is 16 bits: Z in 3:0, S in 7:4, U in 11:8, O in 15:12, the x lane in the high bit of each nibble. A lane's flags come from the value written: Z when it is zero (negative zero included); S when bit 31 is set (zero included); O when it overflowed (Z, U clear); U and Z both when it underflowed. | ps2tek: layout; "zero is set when the result is 0.0f or -0.0f (which also clears overflow and underflow)"; sign is bit 31; overflow and underflow are exponent field 0xFF and 0x0 | layout and Z/S/O documented; U-with-Z for an underflowed result and S for a zero are UNVERIFIED (emulator-derived) |
| F-VU-MAC-MASK | A lane not in the destination mask is not written and its four MAC flags are cleared. | none | UNVERIFIED (emulator-derived) |
| F-VU-STATUS | The status flag is 12 bits: Z S U O in 3:0 (each the OR of that flag over the four MAC lanes), I and D in 5:4, sticky copies ZS SS US OS in 9:6 and IS DS in 11:10. An FMAC operation replaces bits 3:0 and ORs them into the sticky bits; it leaves I, D, IS and DS alone. Sticky bits clear only when the status flag is written (CTC2). | ps2tek: layout, "Z, S, U, O set when any per-field flag in MAC is set", "bits 6-11 are sticky" | documented except that FMAC operations leave I and D alone (UNVERIFIED, own choice) |
| F-VU-NOFLAGS | MAX, MINI, ABS, ITOF and FTOI change no flags. | VU User's Manual, **recalled** | UNVERIFIED (recalled) |
| F-VU-FDIV | DIV, SQRT and RSQRT write Q and set the status flag's I and D bits to what the operation raised (clearing them otherwise), adding them to IS and DS. SQRT always clears D. They leave the MAC flags and Z S U O alone, and raise no overflow or underflow flag. Q is available at once (macro mode has no latency model here). | ps2tek: "D flag set for division by zero (except 0/0) on DIV/RSQRT and always cleared on SQRT", I for 0/0 | partly documented; the rest UNVERIFIED (emulator-derived) |
| F-VU-OPM | OPMULA computes ACC.xyz = s.yzx * t.zxy and OPMSUB out.xyz = ACC.xyz - s.yzx * t.zxy (the cross-product pair), both with destination xyz and the flags of FMAC operations. | VU User's Manual, **recalled** | recalled |
| F-VU-CLIP | CLIP compares s.xyz with +/-\|t.w\| (flushed values) and shifts six new bits into the 24-bit clip flag: bit 0 +x, 1 -x, 2 +y, 3 -y, 4 +z, 5 -z, each set when the field is above `+\|w\|` or below `-\|w\|`. The history holds four results. | ps2tek: "-z\|+z\|-y\|+y\|-x\|+x", four results; comparison against `\|w\|` is **recalled** | layout documented; comparison UNVERIFIED (recalled) |
| F-VU-CTRL | CFC2 and CTC2 reach VI0-VI15 (VI0 reads 0), 16 status (12 bits), 17 MAC (16 bits), 18 clip (24 bits), 20 R (CTC2 stores `0x3F800000 \| low 23 bits`), 21 I, 22 Q and 27 CMSAR0. Other numbers stop with UnsupportedInstruction. The game also uses 28 (FBRST) and 29 (VPU_STAT), which belong to the system bindings. | numbers **recalled**; ps2tek's table is cut off | UNVERIFIED (recalled) |

## Integer and MMI (`guest.h`)

| ID | Rule | Source | Status |
|---|---|---|---|
| F-INT-UPPER | Non-MMI instructions read and write only bits 63:0 of a GPR. | ps2tek: GPRs are 128 bits "only used in certain instructions"; EE Core User's Manual **recalled** | UNVERIFIED (recalled) |
| F-INT-DIV | DIV by zero gives LO = -1 (1 when the dividend is negative), HI = the dividend; DIVU by zero gives LO = -1, HI = the dividend; `INT_MIN / -1` gives LO = `INT_MIN`, HI = 0. PDIVW, PDIVUW and PDIVBW apply the same per lane. MIPS III leaves these undefined. | emulators' results from hardware tests | UNVERIFIED (emulator-derived) |
| F-INT-SA | SA holds the QFSRV shift in bits. MTSAB stores `((rs ^ imm) & 15) * 8` and MTSAH `((rs ^ imm) & 7) * 16`. One emulator stores bytes and shifts by 8 times SA in QFSRV; the results of QFSRV are the same, and only a read of SA through MFSA (never used by the game) could tell. | EE Core Instruction Set Manual **recalled** | UNVERIFIED (unit) |
| F-INT-LWR | LWR and LDR load the low bytes of the register and leave the others; LWR sign-extends only when it loads the whole word (address aligned), otherwise bits 63:32 keep their value; LWL always sign-extends. | MIPS III **recalled** | UNVERIFIED (recalled) |
| F-INT-EA | A load or store address is the low 32 bits of base + offset: the upper half of the base register does not take part, and a sum outside the sign-extended 32-bit range is not an error (MIPS64 raises an address error for it). The translated code uses the low 32 bits as the guest address (`guest.h`). | the EE's address space is 32 bits (ps2tek memory map); the wrap itself is **recalled** from emulator interpreters | UNVERIFIED (recalled) |
| F-INT-MULT | MULT, MULTU, MADD and MADDU write LO and HI (the sign-extended 32-bit halves) and rd = LO; the accumulating forms read only the low 32 bits of HI and LO. The "1" forms use bits 127:64. | EE Core Instruction Set Manual **recalled** | UNVERIFIED (recalled) |
| F-MMI-HMULH | PHMADH and PHMSBH write LO and HI words 0 and 2 and leave words 1 and 3 as they were; the manual calls them undefined. | EE Core Instruction Set Manual **recalled** | UNVERIFIED |
| F-MMI-REST | Every other MMI instruction (parallel add, subtract, saturation, compare, pack, extend, interleave, shift, PMULT/PMADD/PMSUB W and H, PMFHL and PMTHL) follows the EE Core Instruction Set Manual as recalled. The KATs in `src/cpu/selftest.cpp` pin each lane layout. | **recalled** | UNVERIFIED (recalled) |
