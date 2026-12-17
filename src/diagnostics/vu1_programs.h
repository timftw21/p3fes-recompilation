#pragma once

#include "recompiler/census.h"

namespace p3fes {
bool inspect_vu_programs(const ee::Analysis& analysis, const fs::path& knowledge, JsonWriter& out);
}
