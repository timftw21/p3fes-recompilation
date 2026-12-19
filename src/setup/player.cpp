#include "setup/module.h"

#include <windows.h>

namespace p3fes::setup {

static Module open_module(const std::filesystem::path& directory, bool check_only) {
    HMODULE dll = LoadLibraryExW((directory / "p3fes-guest.dll").c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) fail("Windows could not load the game module (error {}). Run New Moon Setup again.", GetLastError());
    auto load = reinterpret_cast<LoadModule>(GetProcAddress(dll, "new_moon_load"));
    Module module{};
    if (load) load(&module);
    if (!module.table || !module.count || !module.entry) {
        FreeLibrary(dll);
        fail("The game module is incomplete. Run New Moon Setup again.");
    }
    if (check_only) {
        FreeLibrary(dll);
        return {};
    }
    // The previous run has stopped before the player switches modules.
    static HMODULE active = nullptr;
    if (active) FreeLibrary(active);
    active = dll;
    return module;
}

Module load_module(const std::filesystem::path& directory) { return open_module(directory, false); }
void check_module(const std::filesystem::path& directory) { open_module(directory, true); }

} // namespace p3fes::setup
