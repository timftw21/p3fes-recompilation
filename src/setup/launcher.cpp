// The only executable distributed. No SDL, compiler or other non-system DLL has
// to be present before the embedded cabinet has been unpacked.
#include <windows.h>
#include <setupapi.h>
#include <objbase.h>

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;

namespace {

struct Workspace {
    fs::path path;
    Workspace() {
        GUID id{};
        wchar_t name[40]{};
        if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, 40))
            throw std::runtime_error("Cannot create a unique setup folder.");
        path = fs::temp_directory_path() / name;
        if (!fs::create_directory(path)) throw std::runtime_error("Cannot create the setup folder.");
    }
    ~Workspace() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

UINT CALLBACK extract(void* context, UINT notification, UINT_PTR param, UINT_PTR) noexcept {
    if (notification == SPFILENOTIFY_FILEEXTRACTED)
        return reinterpret_cast<FILEPATHS_W*>(param)->Win32Error;
    if (notification == SPFILENOTIFY_NEEDNEWCABINET) return ERROR_INVALID_DATA;
    if (notification != SPFILENOTIFY_FILEINCABINET) return NO_ERROR;
    auto& file = *reinterpret_cast<FILE_IN_CABINET_INFO_W*>(param);
    try {
        const fs::path member(file.NameInCabinet);
        if (member.has_root_path() || member.native().find(L':') != std::wstring::npos) return FILEOP_ABORT;
        for (const auto& part : member)
            if (part == L".." || part == L".") return FILEOP_ABORT;
        const auto dest = *static_cast<fs::path*>(context) / member;
        if (dest.native().size() >= MAX_PATH || fs::exists(dest)) return FILEOP_ABORT;
        fs::create_directories(dest.parent_path());
        wcscpy_s(file.FullTargetName, dest.c_str());
        return FILEOP_DOIT;
    } catch (...) {
        return FILEOP_ABORT;
    }
}

int run(HINSTANCE instance, const wchar_t* args) {
    Workspace work;
    const fs::path cabinet = work.path / "payload.cab";
    HRSRC resource = FindResourceW(instance, MAKEINTRESOURCEW(101), MAKEINTRESOURCEW(10));
    if (!resource) throw std::runtime_error("The setup file is incomplete.");
    const auto size = SizeofResource(instance, resource);
    const void* data = LockResource(LoadResource(instance, resource));
    if (!data || !size) throw std::runtime_error("The setup file is incomplete.");
    std::ofstream out(cabinet, std::ios::binary);
    out.write(static_cast<const char*>(data), size);
    out.close();
    if (!out || !SetupIterateCabinetW(cabinet.c_str(), 0, extract, &work.path))
        throw std::runtime_error("Setup could not unpack its files. Check free space in your Windows temporary folder.");
    fs::remove(cabinet);

    // Tools must not inherit developer compiler or linker options.
    for (const auto var : {L"CL", L"_CL_", L"LINK", L"_LINK_", L"CCC_OVERRIDE_OPTIONS",
                           L"CLANG_CONFIG_FILE_SYSTEM_DIR", L"CLANG_CONFIG_FILE_USER_DIR",
                           L"INCLUDE", L"LIB", L"LIBPATH"})
        SetEnvironmentVariableW(var, nullptr);
    const auto exe = work.path / L"p3fes.exe";
    std::wstring command = L"\"" + exe.native() + L"\" --install " + args;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                        &startup, &child))
        throw std::runtime_error("Windows could not start New Moon Setup.");
    CloseHandle(child.hThread);
    WaitForSingleObject(child.hProcess, INFINITE);
    DWORD result = 1;
    GetExitCodeProcess(child.hProcess, &result);
    CloseHandle(child.hProcess);
    return static_cast<int>(result);
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR args, int) {
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    try {
        return run(instance, args);
    } catch (const std::exception& error) {
        MessageBoxA(nullptr, error.what(), "New Moon Setup", MB_ICONERROR);
        return 3;
    }
}
