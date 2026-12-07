#pragma once
// p3fes-tool movie (see movie_command.cpp).

#include <map>
#include <string>

#include "common/json.h"
#include "install/install.h"

namespace p3fes {
int movie_command(const Paths& paths, const std::map<std::string, std::string>& options, JsonWriter& out);
}
