#pragma once

#include "cpu/runtime.h"
#ifndef P3FES_MODULE
#include <filesystem>
#endif

namespace p3fes::setup {

// Shared by the clean player and the DLL compiled on the player's PC.
struct Module {
    const cpu::FunctionEntry* table;
    u64 count;
    cpu::GuestFn entry;
};
using LoadModule = void (*)(Module*);

#ifndef P3FES_MODULE
Module load_module(const std::filesystem::path& directory);
void check_module(const std::filesystem::path& directory);
#endif

} // namespace p3fes::setup
