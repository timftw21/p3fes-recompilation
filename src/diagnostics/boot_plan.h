#pragma once
// p3fes-tool boot --plan (DESIGN.txt section 8): the static boot path and what stands between it and the first
// frame, as ranked queues: the kernel calls it makes, the library functions that reach the IOP (the SIF RPC layer,
// by server and function number where the arguments are constants) and the hardware frontier by function, each
// with its binding status. Binding coverage (knowledge/platform-bindings.tsv) is reported apart from the
// translated code.

#include <map>

#include "common/json.h"
#include "install/install.h"

namespace p3fes {

// Options: --plan (required), --top N (the length of the merged "next stops" queue, default 40).
int boot_command(const Paths& paths, const std::map<std::string, std::string>& options, JsonWriter& out);

} // namespace p3fes
