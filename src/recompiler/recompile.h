#pragma once
// p3fes-tool recompile (DESIGN.txt sections 2 and 8): analyse the executable and generate the C++ guest library.

#include "common/json.h"
#include "install/install.h"
#include "mods/patches.h"
#include "recompiler/elf.h"

namespace p3fes {

// The extracted executable, after checking its SHA-256 against the supported build's.
EeImage load_executable(const Paths& paths);

struct RecompileOptions {
    const mods::Patches* patches = nullptr;
    fs::path output{}; // mod builds have their own workspace
    bool generate = false;  // write data/local/generated as well as report
    bool tests = false;     // write data/local/generated_tests (the CPU checks' functions)
    u32 shard_kib = 32;
    bool promote = true;       // --promote on|off: keep registers in locals (emit.h)
    bool exact_flags = false;  // --flags lazy|exact: compute only the flags reached code reads, or all of them
    bool block_safe_points = false;  // --safe-points back-edges|blocks: the diagnostic build that checks at every block
};

// Returns the exit code: 0 when every reached instruction has a translation and every target is known.
int recompile_command(const Paths& paths, const RecompileOptions& options, JsonWriter& out);

}  // namespace p3fes
