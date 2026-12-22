#pragma once
// The kinds of generated branch-group test (recompile --stage tests) and the slot variants, shared by the
// generator that writes them and the checks that run them (p3fes-tool cpu --unicorn).
//
// Every test is a small function laid out like real code: the branch, a delay slot that changes a register, a
// taken path and a fall-through path that set different markers, and for the linking forms a callee. The checks
// give each test inputs and compare the registers it leaves with Unicorn's and with what the branch's
// definition says.
//
//   t0 ($t0)  incremented by variant 0's delay slot: tells whether the slot ran
//   a0        variant 1's delay slot adds 1 to $a0 (the register the branch reads), for JALR and JR it clears $a2, for
//             BC0F and BC0T it stores $a1 at $a2 (kTestCondition, the word the check's CPCOND0 reads)
//   t1        1 on the fall-through path, 2 on the taken path and in the callee
//   t2        1 after a call returns
//   t3        $ra as it is right after the branch group (the link register)
//   s7        $ra on entry, restored before the function returns

#include "common/bytes.h"

namespace p3fes::ee {

enum class BranchKind : u32 {
    Beq, Bne, Blez, Bgtz, Bltz, Bgez,
    Beql, Bnel, Blezl, Bgtzl, Bltzl, Bgezl,
    Bltzal, Bgezal, Bltzall, Bgezall,
    Bc1f, Bc1t, Bc1fl, Bc1tl,
    J, Jal, Jalr, JalrOtherLink, JrRegister, JrTable,
    Bc0f, Bc0t,
    JalrBuilt,  // JALR to a function whose address only the flow of the whole function gives
    Count
};

inline constexpr u32 kBranchVariants = 2;  // 0: the slot changes a marker; 1: the slot changes what the branch reads

// Register numbers the tests use.
inline constexpr u32 kRegA0 = 4, kRegA1 = 5, kRegA2 = 6, kRegT0 = 8, kRegT1 = 9, kRegT2 = 10, kRegT3 = 11, kRegS7 = 23,
                     kRegRa = 31;

// Where the instruction tests run in Unicorn and in the arena.
inline constexpr u32 kTestCodeBase = 0x0010'0000;
inline constexpr u32 kTestScratch = 0x0020'0000;
inline constexpr u32 kTestScratchSize = 0x2000;
inline constexpr u32 kTestCondition = kTestScratch;   // CPCOND0 in the BC0F and BC0T tests: a nonzero word
inline constexpr u32 kBranchBase = 0x0040'0000;     // test i is at kBranchBase + i * kBranchStride
inline constexpr u32 kBranchStride = 0x400;
inline constexpr u32 kTestExit = 0x00F0'0000;       // $ra on entry: where the test function returns to

}  // namespace p3fes::ee
