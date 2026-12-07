# R5900 and VU0 arithmetic

These rules apply to the integer reference, scalar fast path, four-lane VU0 path and translated instructions. The rule IDs also appear in `p3fes-tool cpu --model`. A console capture establishes the result for the recorded operands. Agreement between the local model and generated code checks implementation consistency.

## Floating point

| Rule IDs | Behavior and evidence |
|---|---|
| F-FMT, F-FLUSH-IN, F-EXP255, F-EXP255-OPERANDS | Arithmetic reads an exponent-zero value as signed zero. Exponents 1 through 255 include the leading significand bit. Both signs of exponent 255 are finite. Moves and sign changes preserve the fraction. See the hardware arithmetic and conversion captures below. |
| F-RZ, F-RZ-EXACT, F-ADD-ALIGN | The adder retains one guard bit when aligning its smaller operand. An exponent difference of 25 discards that operand. Opposite equal magnitudes cancel to positive zero. Two negative zeros add to negative zero. |
| F-MUL | Operand order matters. The radix-four Booth multiplier can lose a carry at bit 15 of the unnormalized product. One times 129.5 returns `43017fff`. Reversing the operands returns `43018000`. The fast path uses ordinary multiplication where this carry cannot affect a result bit. |
| F-DIV, F-SQRT | Division and square root select 25 signed radix-two digits using a carry-save remainder. The last digit can differ from mathematical truncation. RSQRT divides by the separately rounded root. For example, SQRT(3) gives `3fddb3d7` and RSQRT(1,25) gives `3e4ccccd`. Exhaustive low-bit agreement across inputs and console revisions is **unverified**. |
| F-OVF, F-UNF | Overflow above exponent 255 saturates to `7fffffff` or `ffffffff`. A multiply underflow yields signed zero. An adder underflow can leave fraction bits in the register. For example, `0080008b - 008000ea` produces `803e0000`. A subsequent arithmetic operation reads this residue as negative zero. |
| F-ZERO-SIGN, F-DIV-ZERO | Product and quotient signs use XOR. Division by zero returns signed maximum and sets D, or I for zero divided by zero. SQRT takes the magnitude of its input and its sign drives I. For RSQRT a negative-zero radicand can set both I and D. The raw EE results include both signs of zero. The SCPH-75001 capture covers all four sign combinations of exponent-zero numerator and radicand on both FPU and VU0. These raise I rather than D and return signed maximum. |
| F-MADD-STAGES | The product rounds before addition or subtraction. A product overflow takes priority over ACC. A previously overflowed ACC takes priority over a normal product. A product underflow contributes to sticky underflow even when the final sum is normal. Each VU accumulator lane has its own overflow latch. |
| F-CVTWS, F-CVTSW | Float to signed integer truncates and saturates at the signed 32-bit limits. Integer to float truncates the magnitude to 24 significant bits. The VU fixed-point forms scale by the encoded number of fractional bits. |
| F-CMP, F-MAXMIN | Comparisons equate signed zero and arithmetic denormals. MAX and MIN select original bit patterns, including denormal fractions, and order negative zero below positive zero. |

The EE arithmetic, multiply/divide, root, conversion and comparison fixtures include raw input and result bits. Separate console measurements cover multiplier asymmetry, underflow residue, FCR31 exceptions and ACC overflow. The carry network and radix-two digit-selection research describe the implementation details absent from the instruction manual. [PS2 hardware fixtures](https://github.com/unknownbrackets/ps2autotests/tree/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee_fpu) · [VU multiplication measurement](https://fobes.dev/ps2/detecting-emu-vu-floats/) · [SCPH-90000 measurements](https://github.com/PCSX2/pcsx2/pull/12001#issuecomment-5074203305) · [SCPH-75001 results and flags](https://github.com/PCSX2/pcsx2/pull/15228) · [Arithmetic circuit research](https://github.com/PCSX2/pcsx2/pull/12001) · [Adder alignment](https://pcsx2.net/blog/2009/ps2-vu-vector-unit-documentation-part-1/)

## Control and VU flags

| Rule IDs | Behavior and evidence |
|---|---|
| F-FCR31-LAYOUT | CFC1 indices 0–15 return the configured revision `00002e30`, matching ps2autotests. A separate SCPH-75001 capture reports `00002e40`. Indices 16–31 return FCR31 with hardwired bits `01000001`. Its writable mask is `0083c078`, including condition bit 23, causes I/D/O/U at 17–14 and sticky copies at 6–3. The manual defines CTC1 writes to index 31 only. Other indices leave the modeled status alone. Noncanonical writes are **unverified**. |
| F-FCR31-CAUSE | FMAC arithmetic updates O/U. Division, square root and reciprocal square root update I/D. Prior sticky flags persist. A clamped FDIV result alone never sets O/U. |
| F-VU-MAC, F-VU-MAC-MASK, F-VU-STATUS | MAC holds Z/S/U/O nibbles, with X in the high bit. Underflow sets Z and U, even for a readable adder residue. Disabled lanes clear their MAC flags and preserve destination data. STATUS combines the lanes, including the documented intermediate sticky exceptions of MADD/MSUB. |
| F-VU-FDIV, F-VU-NOFLAGS | FDIV writes Q, I/D and their stickies. MAX, MINI, ABS and the conversion instructions preserve the arithmetic flags. Macro execution exposes results at the next dependent instruction. |
| F-VU-OPM, F-VU-CLIP | OPMULA and OPMSUB operate on the rotated XYZ lane products. CLIP compares XYZ against plus and minus the magnitude of W and shifts six decisions into a 24-bit history. |
| F-VU-CTRL | VI0 and VF0 are constant. STATUS accepts sticky bits only, MAC is read-only, CLIP stores 24 bits, and R exposes the low 23 bits. I and Q store full words. CMSAR0 stores 16 bits. K-VU-CONTROL records the behavior of idle units. Reserved control registers are **unverified** and stop if reached. |

Flag-elision analysis tracks reads of FCR31 and VU flags in reachable code. ACC overflow influences later data values and is retained in every generation mode. [FCR readback](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee_fpu/fcr.expected) · [VU0 transfer capture](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/vu0_macro/transfer.expected) · [Sony VU User’s Manual, sections 3.3 and 5.1](https://docs.alexrp.com/mips/ee_vu.pdf)

## Integer, memory and multimedia instructions

| Rule IDs | Behavior and evidence |
|---|---|
| F-INT-SA | MFSA reads a byte count. MTSA retains the low nibble. MTSAB uses the low four bits of the XOR of its operands. MTSAH doubles the low three XOR bits. QFSRV uses eight bits per byte of SA. |
| F-MMI-HMULH | PHMADH and PHMSBH write all words of HI/LO. The even words hold pair sums or differences. Odd words receive the odd product for PHMADH and its bitwise complement for PHMSBH. |
| F-INT-UPPER, F-INT-MULT, F-MMI-REST | Scalar integer writes preserve the high 64 bits of the GPR. MULT and MADD split the result into sign-extended 32-bit halves in LO and HI. Pipeline 1 uses the other halves. The MMI reference checks packing, permutations, arithmetic, saturation and multiply/divide lane layout. |
| F-INT-DIV | Signed division by zero leaves the dividend in HI and writes –1 to LO for nonnegative dividends or 1 otherwise. Unsigned division by zero writes all ones to LO. Signed minimum divided by –1 yields the minimum and a zero remainder. The parallel divides use these rules per lane. |
| F-INT-LWR, F-INT-EA | Effective addresses use the low 32 bits. LWL sign-extends. Partial LWR preserves the upper word. Left/right stores touch only the selected bytes. Integer LQ and SQ mask off the low four address bits. LQC2 and SQC2 signal an address error on an unaligned quadword. |

The funnel tests read SA directly. The multiply/divide captures expose the normally unobserved HI/LO words. Sony describes integer quadwords in the EE instruction manual and COP2 transfers separately in the VU manual. [Scalar multiply/divide capture](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee/muldiv.expected) · [Funnel shift capture](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee_simd/funnel.expected) · [Multimedia multiply/divide capture](https://github.com/unknownbrackets/ps2autotests/blob/97469ffbed8631277b94e28d01dabd702aa97ef3/tests/cpu/ee_simd/muldiv.expected) · [Sony EE Core Instruction Set Manual](https://docs.alexrp.com/mips/ee_insns.pdf) · [Sony VU User’s Manual, transfer instructions](https://docs.alexrp.com/mips/ee_vu.pdf#page=236)
