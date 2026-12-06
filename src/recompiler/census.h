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

// Writes the executable's census into knowledge/ and its summary into `out` (an open JSON object).
void census_executable(const ee::Analysis& analysis, const fs::path& knowledge, JsonWriter& out);

}  // namespace p3fes
