#pragma once
// p3fes-tool cpu (DESIGN.txt section 8): the CPU checks against Unicorn and against the exact float model.

#include <map>

#include "common/json.h"
#include "install/install.h"

namespace p3fes {

// Options: --unicorn, --unicorn-functions, --model, --mmi, --cases <n>, --sample <n>, --only <hex address>,
// --seed <n>. Returns 0 when every check passed, 1 when one found a mismatch.
int cpu_command(const Paths& paths, const std::map<std::string, std::string>& options, JsonWriter& out);

}  // namespace p3fes
