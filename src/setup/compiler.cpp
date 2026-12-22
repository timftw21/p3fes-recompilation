#include "setup/compiler.h"

#include <windows.h>
#include <objbase.h>
#include <fstream>

#include "install/disc.h"
#include "recompiler/recompile.h"
#include "setup/module.h"

namespace p3fes::setup {
Staging::Staging(const fs::path& parent) {
    GUID id{};
    wchar_t name[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, 40))
        fail("Windows could not create a build folder.");
    path = parent / name;
    if (!fs::create_directory(path)) fail("Choose a writable destination.");
}

Staging::~Staging() {
    std::error_code ec;
    if (!path.empty()) fs::remove_all(path, ec);
}

namespace {
// This environment without the developer options the tools would obey. New Moon Setup's launcher clears the same
// names, but a code mod is compiled long after it has gone.
std::wstring tool_environment() {
    wchar_t* const all = GetEnvironmentStringsW();
    if (!all) fail("Windows could not read the environment.");
    std::wstring block;
    for (const wchar_t* entry = all; *entry; entry += wcslen(entry) + 1) {
        const std::wstring_view text(entry);
        const auto name = text.substr(0, text.find(L'=', 1));
        const bool dropped = std::ranges::any_of(
            std::array{L"CL", L"_CL_", L"LINK", L"_LINK_", L"CCC_OVERRIDE_OPTIONS", L"CLANG_CONFIG_FILE_SYSTEM_DIR",
                       L"CLANG_CONFIG_FILE_USER_DIR", L"INCLUDE", L"LIB", L"LIBPATH"},
            [&](const wchar_t* other) {
                return CompareStringOrdinal(name.data(), int(name.size()), other, -1, TRUE) == CSTR_EQUAL;
            });
        if (!dropped) block.append(text).push_back(L'\0');
    }
    FreeEnvironmentStringsW(all);
    block.push_back(L'\0');
    return block;
}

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
        std::wstring environment = tool_environment();
        SECURITY_ATTRIBUTES attr{sizeof(attr), nullptr, TRUE};
        HANDLE file = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &attr,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) fail("Setup cannot write its temporary files.");
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdOutput = startup.hStdError = file;
        PROCESS_INFORMATION info{};
        const BOOL started = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                                            CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, environment.data(),
                                            dir.c_str(), &startup, &info);
        const DWORD error = GetLastError();
        CloseHandle(file);
        if (!started) fail("Windows could not start {} (error {}).", display(exe.filename()), error);
        CloseHandle(info.hThread);
        process = info.hProcess;
    }

    bool done(DWORD timeout = 0) {
        if (WaitForSingleObject(process, timeout) == WAIT_TIMEOUT) return false;
        DWORD code = 1;
        GetExitCodeProcess(process, &code);
        CloseHandle(process);
        process = nullptr;
        if (code) {
            std::ifstream input(log);
            std::string line, detail;
            while (std::getline(input, line)) {
                std::erase(line, '\0'); // Atlus Script Compiler redirects UTF-16 diagnostics.
                if (line.contains("error:") || line.contains("Error:")) {
                    detail = line.substr(0, 320);
                    break;
                }
            }
            fail("The compiler stopped (code {}). {}", code, detail);
        }
        return true;
    }

    void wait(const std::atomic<bool>& cancel) {
        while (!done(25))
            if (cancel.load()) fail("Installation cancelled.");
    }
};

} // namespace
void compile(const fs::path& root, const fs::path& dir, const std::atomic<bool>& cancel, std::atomic<double>& progress) {
    // The module is freestanding. Use only the project's own headers and the
    // configured Clang, never a compiler or a build script from a package.
#ifdef P3FES_PLAYER
    const auto bin = root, include = root / "include", lib = root / "p3fes.lib";
#else
    const fs::path bin = utf8_path(P3FES_COMPILER_BIN), include = utf8_path(P3FES_COMPILER_INCLUDE);
    wchar_t exe[32768];
    if (!GetModuleFileNameW(nullptr, exe, 32768)) fail("Cannot locate the player.");
    const auto lib = fs::path(exe).replace_extension(".lib");
#endif
    // The offline DLL has no training profile. Use Clang's shorter optimisation
    // pipeline here while keeping the same CPU, floating-point and unwind rules.
    const std::wstring flags =
        L"/nologo /c /std:c++latest /X /I\"" + include.native() + L"\" /I\"" + (root / "src").native() +
        L"\" /I. /DP3FES_MODULE=1 /Zl /GS- /GR- /clang:-O1 "
        L"--no-default-config /clang:-ffreestanding /clang:-march=x86-64-v3 /clang:-ffp-contract=off /clang:-fwrapv "
        L"/clang:-fno-strict-aliasing /clang:-funwind-tables /clang:-fno-caret-diagnostics "
        L"/FIcpu/guest.h /FIfunctions.h /Fpguest.pch ";
    std::vector<fs::path> files{"function_table.cpp"};
    for (unsigned i = 0;; ++i) {
        const fs::path name = std::format("shard_{:04d}.cpp", i);
        if (!fs::is_regular_file(dir / name)) break;
        files.push_back(name);
    }
    if (files.size() < 2) fail("Translation produced no game functions.");
    std::wstring link = L"/dll /noentry /nodefaultlib /machine:x64 /opt:ref /threads:3 /out:p3fes-guest.dll \"" +
                        lib.native() + L"\" module.obj";
    Job jobs[3];
    // Build the module entry and precompile the shared CPU helpers and function
    // declarations once. The PCH stays in this build's private staging directory.
    if (cancel.load()) fail("Installation cancelled.");
    const auto entry = root / "src/setup/module.cpp";
    jobs[0].start(bin / "clang-cl.exe", dir, flags + L"/Ycfunctions.h \"" + entry.native() + L"\"", dir / "module.log");
    jobs[0].wait(cancel);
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
            job.start(bin / "clang-cl.exe", dir, flags + L"/Yufunctions.h \"" + name.native() + L"\"",
                      dir / name.filename().replace_extension(".log"));
            link += L" " + name.filename().replace_extension(".obj").native();
        }
        // Refill a slot as soon as any compiler exits. Bound the wait for cancellation.
        HANDLE running[std::size(jobs)];
        DWORD count = 0;
        for (const auto& job : jobs)
            if (job.process) running[count++] = job.process;
        if (count) WaitForMultipleObjects(count, running, FALSE, 25);
    }
    jobs[0].start(bin / "lld-link.exe", dir, link, dir / "link.log");
    jobs[0].wait(cancel);
}

void compile_script(const fs::path& compiler, const fs::path& source, const fs::path& output) {
    Job job;
    const auto args = L"-Compile -Library P3F -Encoding P3 -OutFormat V1 -Hook -In \"" + source.native() +
                      L"\" -Out \"" + output.native() + L"\"";
    job.start(compiler, source.parent_path(), args, output.parent_path() / "compile.log");
    const auto start = GetTickCount64();
    while (!job.done()) {
        if (GetTickCount64() - start > 120000) fail("Script compilation timed out.");
        Sleep(25);
    }
    if (!fs::is_regular_file(output)) fail("The script compiler produced no output.");
}

// Different executables have different import libraries. Rebuild once per
// executable build and patch set. Never replace the original guest module.
fs::path build_mods(Paths paths, mods::Patches& patches, const std::atomic<bool>& cancel,
                    std::atomic<double>& progress) {
    if (!patches.code) return {};
    patches.split();
    wchar_t exe[32768];
    if (!GetModuleFileNameW(nullptr, exe, 32768)) fail("Cannot locate the player.");
    const fs::path binary(exe);
    const auto cache = paths.local / "cache" / "mods" / binary.stem() /
                       std::to_string(fs::last_write_time(binary).time_since_epoch().count());
    const auto folder = cache / patches.id();
    const auto ready = [&] {
        patches.drop_code(read_file(folder / "instructions.bin"));
        return folder;
    };
    if (fs::is_regular_file(folder / "p3fes-guest.dll")) return ready();
    fs::create_directories(cache);
    Staging stage(cache);
    const auto generated = stage.path / "generated";
#ifdef P3FES_PLAYER
    const auto root = paths.local / "compiler";
    paths.knowledge = root;
#else
    const auto root = paths.root;
#endif
    JsonWriter report;
    if (recompile_command(paths, {.patches = &patches, .output = generated, .generate = true}, report)) {
        write_text(paths.local / "reports/mod_translation.json", report.text());
        fail("Cannot translate this combination of patches. See mod_translation.json.");
    }
    compile(root, generated, cancel, progress);
    check_module(generated);
    fs::create_directories(folder);
    fs::rename(generated / "instructions.bin", folder / "instructions.bin");
    fs::rename(generated / "p3fes-guest.dll", folder / "p3fes-guest.dll");
    return ready();
}

} // namespace p3fes::setup
