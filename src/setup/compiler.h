#pragma once

#include <atomic>

#include "install/install.h"
#include "mods/patches.h"

namespace p3fes::setup {

struct Staging {
    fs::path path;
    explicit Staging(const fs::path& parent);
    ~Staging();
    Staging(const Staging&) = delete;
    Staging& operator=(const Staging&) = delete;
};

void compile(const fs::path& root, const fs::path& dir, const std::atomic<bool>& cancel, std::atomic<double>& progress);
void compile_script(const fs::path& compiler, const fs::path& source, const fs::path& output);
fs::path build_mods(Paths paths, mods::Patches& patches, const std::atomic<bool>& cancel,
                    std::atomic<double>& progress);

} // namespace p3fes::setup
