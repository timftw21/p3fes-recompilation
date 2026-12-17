#pragma once
// p3fes-tool census, the executable's part (DESIGN.txt sections 1 and 8): functions and their identities,
// instructions, kernel calls, hardware accesses, VU microcode and the strings that answer step 1's questions.

#include "common/file.h"
#include "common/json.h"
#include "recompiler/ee_analysis.h"

namespace p3fes {

struct NamedFunction {
    std::string name;
    std::string library;   // "libkernl", "CRI ADX", ... when the evidence says
    std::string evidence;  // what named it
};

// Names functions from the strings they reference and from kernel-call stubs.
std::map<u32, NamedFunction> identify_functions(const ee::Analysis& analysis);

// The constant arguments ($a0-$a3 and $t0-$t3, the EABI's a0-a7) at the call (JAL or J) at `call_pc`, read from
// straight-line code before it and its delay slot; nullopt for an argument that is not a constant there.
std::array<std::optional<u32>, 8> constant_call_arguments(const ee::Analysis& analysis, u32 call_pc);

// Writes the executable's census into knowledge/ and its summary into `out` (an open JSON object).
void census_executable(const ee::Analysis& analysis, const fs::path& knowledge, JsonWriter& out);

// Reassemble one known upload and verify its load range. Returns the hash used by vu_code.tsv.
std::string read_vu_program(const ee::Analysis& analysis, u32 header, std::span<u64> code);

}  // namespace p3fes
