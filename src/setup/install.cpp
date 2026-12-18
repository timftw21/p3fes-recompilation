#include "ui/installer.h"

#include <windows.h>
#include <objbase.h>
#include <fstream>

#include "install/disc.h"
#include "recompiler/recompile.h"
#include "setup/module.h"

namespace p3fes::ui {
namespace {

struct Staging {
    fs::path path;
    explicit Staging(const fs::path& parent) {
        GUID id{};
        wchar_t name[40]{};
        if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, 40))
            fail("Windows could not create an installation folder.");
        path = parent / name;
        if (!fs::create_directory(path)) fail("Choose a writable installation folder.");
    }
    ~Staging() {
        std::error_code ec;
        if (!path.empty()) fs::remove_all(path, ec);
    }
};

// Only compiler processes started by this installation are waited on or cancelled.
// A separate log for each child keeps diagnostics out of the window and avoids a
// pipe blocking the compiler while a different child is being waited on.
struct Job {
    HANDLE process = nullptr;
    fs::path log;

    ~Job() {
        if (!process) return;
        if (WaitForSingleObject(process, 0) == WAIT_TIMEOUT) {
            TerminateProcess(process, ERROR_CANCELLED);
            WaitForSingleObject(process, INFINITE);
        }
        CloseHandle(process);
    }

    void start(const fs::path& exe, const fs::path& dir, const std::wstring& args, const fs::path& output) {
        log = output;
        std::wstring command = L"\"" + exe.native() + L"\" " + args;
        SECURITY_ATTRIBUTES attr{sizeof(attr), nullptr, TRUE};
        HANDLE file = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &attr,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) fail("Setup cannot write its temporary files.");
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdOutput = startup.hStdError = file;
        PROCESS_INFORMATION info{};
        const BOOL started = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                            nullptr, dir.c_str(), &startup, &info);
        const DWORD error = GetLastError();
        CloseHandle(file);
        if (!started) fail("Windows could not start {} (error {}).", display(exe.filename()), error);
        CloseHandle(info.hThread);
        process = info.hProcess;
    }

    bool done() {
        if (WaitForSingleObject(process, 0) == WAIT_TIMEOUT) return false;
        DWORD code = 1;
        GetExitCodeProcess(process, &code);
        CloseHandle(process);
        process = nullptr;
        if (code) {
            std::ifstream input(log);
            std::string line, detail;
            while (std::getline(input, line)) {
                if (line.contains("error:")) {
                    detail = line.substr(0, 320);
                    break;
                }
            }
            fail("The compiler stopped (code {}). {}", code, detail);
        }
        return true;
    }
};

void compile(const fs::path& root, const fs::path& dir, const std::atomic<bool>& cancel, std::atomic<double>& progress) {
    // The whole toolchain is relative to the private workspace. Do not search for
    // SDKs, VS headers, default libraries or compiler options on the user's PC.
    constexpr auto flags =
        LR"(/nologo /c /std:c++latest /X /I..\..\include /I..\..\src /I. /DP3FES_MODULE=1 /Zl /GS- /GR- /O2 )"
        L"--no-default-config /clang:-ffreestanding /clang:-march=x86-64-v3 /clang:-ffp-contract=off /clang:-fwrapv "
        L"/clang:-fno-strict-aliasing /clang:-funwind-tables /clang:-fno-caret-diagnostics ";
    std::vector<fs::path> files{LR"(..\..\src\setup\module.cpp)", "function_table.cpp"};
    for (unsigned i = 0;; ++i) {
        const fs::path name = std::format("shard_{:04d}.cpp", i);
        if (!fs::is_regular_file(dir / name)) break;
        files.push_back(name);
    }
    if (files.size() < 3) fail("Translation produced no game functions.");
    std::wstring link = LR"(/dll /noentry /nodefaultlib /machine:x64 /opt:ref /threads:3 /out:p3fes-guest.dll ..\..\p3fes.lib)";
    Job jobs[3];
    size_t next = 0, completed = 0;
    while (completed < files.size()) {
        if (cancel.load()) fail("Installation cancelled.");
        for (auto& job : jobs) {
            if (job.process && job.done()) {
                ++completed;
                progress.store(double(completed) / (files.size() + 1));
            }
            if (job.process || next == files.size()) continue;
            const auto& name = files[next++];
            job.start(root / "clang-cl.exe", dir, flags + name.native(), dir / name.filename().replace_extension(".log"));
            link += L" " + name.filename().replace_extension(".obj").native();
        }
        Sleep(25);
    }
    jobs[0].start(root / "lld-link.exe", dir, link, dir / "link.log");
    while (!jobs[0].done()) {
        if (cancel.load()) fail("Installation cancelled.");
        Sleep(25);
    }
}

} // namespace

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
        if (fs::space(parent).available < supported::kIsoSize + (256ull << 20))
            fail("Please choose a drive with at least 5 GB free.");
        if (fs::space(root).available < (1ull << 30))
            fail("Setup needs 1 GB of temporary space on the Windows drive.");
        Staging stage(parent);
        Staging workspace(root);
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
        compile(root, generated, cancel_, progress_);
        advance(-1);
        fs::create_directories(stage.path / "data/local/disc");
        fs::copy_file(paths.executable(), stage.path / "data/local/disc" / supported::kBootFile);
        fs::copy_file(generated / "p3fes-guest.dll", stage.path / "p3fes-guest.dll");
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
