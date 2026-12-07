#pragma once
// p3fes-tool run (DESIGN.txt section 8): runs the generated guest code headless and reports how the run ended.

#include <map>

#include "common/json.h"
#include "install/install.h"

namespace p3fes {

// Options: --headless, --seconds N, --selftest fault. Returns the exit code: 0 for a clean return or a passed
// self-test, 1 for a named stop or a failed check.
int run_command(const Paths& paths, const std::map<std::string, std::string>& options, JsonWriter& out);

}  // namespace p3fes
