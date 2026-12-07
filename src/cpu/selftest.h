#pragma once
// Known-answer cases for src/cpu/ (the arena, the memory and integer helpers, MMI and the exact float model),
// run by p3fes-tool selftest. Each case names its source in a comment.

#include <functional>

#include "common/file.h"

namespace p3fes::cpu {

using CheckFn = std::function<bool(std::string_view name, bool ok, std::string_view detail)>;

// Calls `check` for every case and returns whether all passed. With the extracted executable's path (empty
// to skip), also loads it into a fresh arena and compares it byte for byte.
bool selftest(const CheckFn& check, const fs::path& executable);

}  // namespace p3fes::cpu
