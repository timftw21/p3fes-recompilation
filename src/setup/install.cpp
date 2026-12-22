#include "ui/installer.h"

#include <windows.h>

#include "install/disc.h"
#include "recompiler/recompile.h"
#include "setup/compiler.h"
#include "setup/module.h"

namespace p3fes::ui {

static bool same_volume(const fs::path& a, const fs::path& b) {
    wchar_t first[MAX_PATH + 1], second[MAX_PATH + 1];
    return GetVolumePathNameW(a.c_str(), first, MAX_PATH + 1) && GetVolumePathNameW(b.c_str(), second, MAX_PATH + 1) &&
           CompareStringOrdinal(first, -1, second, -1, TRUE) == CSTR_EQUAL;
}

void Installer::worker(fs::path source) {
    size_t step = 0;
    const auto advance = [&](double progress) {
        if (cancel_.load()) fail("Installation cancelled.");
        set_step(step++, InstallerStep::State::Done);
        progress_.store(progress);
        set_step(step, InstallerStep::State::Running);
    };
    try {
        set_step(step, InstallerStep::State::Running);
        const auto& root = options_.root;
        if (!fs::is_regular_file(root / "clang-cl.exe") || !fs::is_regular_file(root / "p3fes.lib"))
            fail("Open NewMoonSetup.exe to install the game.");
        if (!fs::is_regular_file(source) || lower(display(source.extension())) != ".iso" ||
            fs::file_size(source) != supported::kIsoSize)
            fail("Choose an unmodified US Persona 3 FES ISO (SLUS-21621, version 1.00, {} bytes).", supported::kIsoSize);
        if (destination_.empty() || fs::exists(destination_))
            fail("This location already exists. Choose another folder. Your existing files will be left alone.");
        const auto parent = destination_.parent_path();
        fs::create_directories(parent);
        constexpr u64 kGame = supported::kIsoSize + (256ull << 20), kTemporary = 1ull << 30;
        if (same_volume(parent, root) && fs::space(parent).available < kGame + kTemporary)
            fail("Setup needs 6 GB free on this drive: 5 GB for the game and 1 GB of temporary space.");
        if (fs::space(parent).available < kGame) fail("Please choose a drive with at least 5 GB free.");
        if (fs::space(root).available < kTemporary) fail("Setup needs 1 GB of temporary space on the Windows drive.");
        setup::Staging stage(parent);
        setup::Staging workspace(root);
        options_.target_folder = stage.path / supported::kGameFolder;
        advance(0);
        fs::path iso;
        std::string problem;
        if (!copy_image(source, iso, problem)) fail("{}", problem);

        // Only open the ISO filesystem after the complete copy matches SHA-256.
        // The translator independently verifies the boot executable as well.
        advance(-1);
        const Paths paths{stage.path, iso, workspace.path, root};
        {
            const Disc disc(iso);
            const auto* boot = disc.root().find(supported::kBootFile);
            if (!boot) fail("The boot executable is missing.");
            write_file(paths.executable(), disc.root().read_all(*boot));
        }
        JsonWriter report;
        if (recompile_command(paths, {.generate = true}, report)) fail("The disc could not be translated.");
        advance(0);
        const auto generated = workspace.path / "generated";
        setup::compile(root, generated, cancel_, progress_);
        advance(-1);
        fs::create_directories(stage.path / "data/local/disc");
        fs::copy_file(paths.executable(), stage.path / "data/local/disc" / supported::kBootFile);
        fs::copy_file(generated / "p3fes-guest.dll", stage.path / "p3fes-guest.dll");
        const auto compiler = stage.path / "data/local/compiler";
        fs::create_directories(compiler);
        for (const char* name : {"clang-cl.exe", "lld-link.exe", "p3fes.lib", "platform-bindings.tsv", "include", "src"})
            fs::copy(root / name, compiler / name, fs::copy_options::recursive);
        for (const char* name : {"p3fes.exe", "SDL3.dll"}) fs::copy_file(root / name, stage.path / name);
        fs::copy(root / "licenses", stage.path / "licenses", fs::copy_options::recursive);
        setup::check_module(stage.path);
        if (cancel_.load()) fail("Installation cancelled.");
        // Publish in one rename on the destination drive. MoveFile never replaces
        // another directory, even if one appeared during the build.
        if (!MoveFileW(stage.path.c_str(), destination_.c_str()))
            fail("Windows could not create the final folder (error {}). Choose a different location.", GetLastError());
        stage.path.clear();
        set_step(step, InstallerStep::State::Done);
        succeeded_.store(true);
    } catch (const std::exception& error) {
        set_step(step, InstallerStep::State::Failed);
        std::lock_guard lock(mutex_);
        problem_ = error.what();
    }
    finished_.store(true);
    working_.store(false);
}

} // namespace p3fes::ui
