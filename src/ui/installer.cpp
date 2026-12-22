#include "ui/installer.h"

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cstring>
#include <format>
#include <memory>

#include <SDL3/SDL.h>

#include <windows.h>

#include "common/sha256.h"
#include "imgui.h"
#include "install/disc.h"
#include "render/renderer.h"
#include "ui/imgui_host.h"
#include "ui/swapchain.h"

namespace p3fes::ui {

namespace {

enum Step : size_t { kCheck, kCopy, kSelfTest, kExtract, kCensus, kRecompile };

std::string region_of(std::string_view boot) {
    if (boot.starts_with("SLES") || boot.starts_with("SCES")) return "the European release";
    if (boot.starts_with("SLPM") || boot.starts_with("SLPS") || boot.starts_with("SCPS") || boot.starts_with("SCAJ"))
        return "a Japanese or Asian release";
    if (boot.starts_with("SLKA") || boot.starts_with("SCKA")) return "the Korean release";
    if (boot.starts_with("SLUS") || boot.starts_with("SCUS")) return "an American release of a different game";
    return {};
}

} // namespace

Installer::Installer(SDL_Window* window, InstallerOptions options) : window_(window), options_(std::move(options)) {
#ifdef P3FES_PLAYER
    destination_ = options_.target_folder;
    options_.copy_only = false;
    for (const char* label : {"Check disc image", "Copy and verify disc", "Translate game code", "Compile for Windows", "Finish installation"})
        steps_.push_back({label, {}, {}});
#else
    steps_ = {{"Check the disc image", {}, {}}, {"Copy the disc image and check it", {}, {}}};
    if (!options_.copy_only && options_.run_steps) {
        steps_.push_back({"Self-test the tool", {}, {}});
        steps_.push_back({"Unpack and index the disc", {}, {}});
        steps_.push_back({"Record what the game contains", {}, {}});
        steps_.push_back({"Translate the game's code", {}, {}});
    }
#endif
}

Installer::~Installer() {
    cancel_.store(true);
    if (thread_.joinable()) thread_.join();
}

void Installer::set_step(size_t index, InstallerStep::State state, std::string detail) {
    std::lock_guard lock(mutex_);
    if (index < steps_.size()) {
        steps_[index].state = state;
        if (!detail.empty() || state != InstallerStep::State::Running) steps_[index].detail = std::move(detail);
    }
}

bool Installer::check_source(const fs::path& source, std::string& problem) {
    std::error_code ec;
    if (!fs::is_regular_file(source, ec)) {
        problem = "That file cannot be opened. Pick the .iso file of your disc image.";
        return false;
    }
    const u64 size = fs::file_size(source, ec);
    try {
        const Disc disc(source);
        const std::string boot = boot_executable(disc.system_cnf());
        if (boot != supported::kBootFile) {
            const std::string known = known_release(boot);
            if (!known.empty())
                problem = std::format(
                    "This is {}, not Persona 3 FES. This project supports Shin Megami Tensei: Persona 3 FES "
                    "(USA), serial {}. Persona 3 FES is the disc that contains both The Journey and The Answer.",
                    known, supported::kSerial);
            else if (const std::string region = region_of(boot); !region.empty())
                problem =
                    std::format("This disc boots {}, which is {}. This project supports only the American (NTSC-U) "
                                "release of Persona 3 FES, serial {}: the wrong region.",
                                boot, region, supported::kSerial);
            else
                problem = std::format("This disc image is a different game (it boots {}). This project supports only "
                                      "Persona 3 FES, USA, serial {}.",
                                      boot.empty() ? "nothing" : boot, supported::kSerial);
            return false;
        }
        for (const std::string_view name : supported::kCvmNames) (void)disc.cvm(name);
    } catch (const std::exception& e) {
        problem =
            std::format("This file is not a usable PS2 disc image, or it is damaged (the disc's file system could not "
                        "be read). Detail: {}",
                        e.what());
        return false;
    }
    if (size != supported::kIsoSize) {
        problem =
            std::format("This looks like Persona 3 FES but the image is {} bytes and the supported disc is {} bytes. "
                        "It is a bad or modified dump (trimmed, padded or converted).",
                        size, supported::kIsoSize);
        return false;
    }
    return true;
}

bool Installer::copy_image(const fs::path& source, fs::path& installed, std::string& problem) {
    std::error_code ec;
    fs::create_directories(options_.target_folder, ec);
#ifdef P3FES_PLAYER
    installed = options_.target_folder / "disc.iso";
#else
    installed = options_.target_folder / source.filename();
#endif
    const u64 size = fs::file_size(source, ec);
    // The same file already in place needs no copy, only its check.
    const bool in_place = fs::exists(installed, ec) && fs::equivalent(installed, source, ec);
    if (!in_place) {
        const fs::space_info space = fs::space(options_.target_folder, ec);
        if (!ec && space.available < size + (64ull << 20)) {
            problem = std::format("There is not enough room: the disc image needs {} and the drive has {} free.",
                                  format_size(size), format_size(space.available));
            return false;
        }
    }
    fs::path part = installed;
    part += ".part";
    std::unique_ptr<OutputFile> out;
    try {
        const InputFile in(source);
        if (!in_place) out = std::make_unique<OutputFile>(part);
        Sha256 hash;
        std::vector<u8> buffer(8u << 20);
        for (u64 at = 0; at < size; at += buffer.size()) {
            if (cancel_.load()) {
                out.reset();
                if (!in_place) fs::remove(part, ec);
                problem = "Cancelled.";
                return false;
            }
            const u64 n = std::min<u64>(buffer.size(), size - at);
            in.read(at, std::span<u8>(buffer.data(), n));
            hash.update(std::span<const u8>(buffer.data(), n));
            if (out) out->write(std::span<const u8>(buffer.data(), n));
            progress_.store(static_cast<double>(at + n) / static_cast<double>(std::max<u64>(size, 1)));
        }
        if (out) out->close();
        out.reset();
        const std::string digest = hex(hash.finish());
        if (!options_.copy_only && digest != supported::kIsoSha256) {
            if (!in_place) fs::remove(part, ec);
            problem = std::format(
                "The disc image is damaged or modified. Its SHA-256 starts with {} and the supported "
                "disc starts with {}. Make a fresh image of your US disc.",
                digest.substr(0, 16) + "...", std::string(supported::kIsoSha256).substr(0, 16) + "...");
            return false;
        }
        if (!in_place) {
            fs::remove(installed, ec);
            fs::rename(part, installed);
        }
        set_step(kCopy, InstallerStep::State::Done,
                 std::format("{} copied; SHA-256 {}", format_size(size), digest.substr(0, 16) + "..."));
    } catch (const std::exception& e) {
        out.reset();
        if (!in_place) fs::remove(part, ec);
        problem = std::format("The disc image could not be copied: {}", e.what());
        return false;
    }
    return true;
}

#ifndef P3FES_PLAYER
bool Installer::run_tool(const std::vector<std::string>& arguments, std::string& problem) {
    wchar_t exe_path[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, exe_path, MAX_PATH * 2);
    fs::path tool = fs::path(exe_path).parent_path() / "p3fes-tool.exe";
    if (!fs::exists(tool)) tool = options_.root / "build" / "release" / "p3fes-tool.exe";
    if (!fs::exists(tool)) {
        problem = "p3fes-tool.exe was not found next to p3fes.exe. Run Build.cmd first.";
        return false;
    }
    std::wstring command = L"\"" + tool.wstring() + L"\"";
    for (const std::string& a : arguments) command += L" " + fs::path(a).wstring();
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE read_end = nullptr, write_end = nullptr;
    if (!CreatePipe(&read_end, &write_end, &sa, 0)) {
        problem = "A pipe for the tool's output could not be made.";
        return false;
    }
    SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = write_end;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    const std::wstring cwd = options_.root.wstring();
    const BOOL started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                                        cwd.c_str(), &si, &pi);
    CloseHandle(write_end);
    if (!started) {
        CloseHandle(read_end);
        problem = "p3fes-tool could not be started.";
        return false;
    }
    std::string error_line, last_line, pending;
    char chunk[4096];
    DWORD got = 0;
    while (ReadFile(read_end, chunk, sizeof(chunk), &got, nullptr) && got) {
        pending.append(chunk, got);
        size_t newline;
        while ((newline = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, newline);
            pending.erase(0, newline + 1);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (line.empty() || line[0] == '{' || line[0] == '}' || line[0] == ' ' || line[0] == '"') continue;
            last_line = line;
            if (line.starts_with("error:")) error_line = line.substr(6);
            std::lock_guard lock(mutex_);
            status_ = line;
        }
    }
    CloseHandle(read_end);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (code != 0) {
        const std::string detail = !error_line.empty() ? error_line : last_line;
        problem = std::format("The step failed (exit code {}).{}{} The tool's own report is in data\\local\\reports.",
                              code, detail.empty() ? "" : " It said:", detail.empty() ? "" : " " + detail + ".");
        return false;
    }
    return true;
}

void Installer::worker(fs::path source) {
    working_.store(true);
    std::string problem;
    set_step(kCheck, InstallerStep::State::Running);
    fs::path installed;
    bool ok = options_.copy_only || check_source(source, problem);
    if (ok) {
        set_step(kCheck, InstallerStep::State::Done,
                 options_.copy_only ? "skipped (copy only)" : "Persona 3 FES, USA (SLUS-21621)");
        set_step(kCopy, InstallerStep::State::Running);
        ok = copy_image(source, installed, problem);
        if (!ok) set_step(kCopy, InstallerStep::State::Failed, problem);
    } else {
        set_step(kCheck, InstallerStep::State::Failed, problem);
    }
    if (ok && !options_.copy_only && options_.run_steps) {
        const std::vector<std::pair<Step, std::vector<std::string>>> tool_steps = {
            {kSelfTest, {"selftest"}},
            {kExtract, {"extract"}},
            {kCensus, {"census"}},
            {kRecompile, {"recompile", "--stage", "all"}}};
        for (const auto& [step, arguments] : tool_steps) {
            if (cancel_.load()) {
                problem = "Cancelled.";
                ok = false;
                break;
            }
            set_step(step, InstallerStep::State::Running);
            progress_.store(-1);
            if (!run_tool(arguments, problem)) {
                set_step(step, InstallerStep::State::Failed, problem);
                ok = false;
                break;
            }
            set_step(step, InstallerStep::State::Done);
        }
    }
    {
        std::lock_guard lock(mutex_);
        problem_ = ok ? std::string() : problem;
        status_ = ok ? "Done." : "";
    }
    progress_.store(ok ? 1.0 : 0.0);
    succeeded_.store(ok);
    finished_.store(true);
    working_.store(false);
}

void Installer::pick_file(bool) {
    if (dialog_open_ || working_.load()) return;
    dialog_open_ = true;
    static const SDL_DialogFileFilter filters[] = {{"PS2 disc images", "iso"}, {"All files", "*"}};
    SDL_ShowOpenFileDialog(
        [](void* user, const char* const* list, int) {
            auto* self = static_cast<Installer*>(user);
            std::lock_guard lock(self->mutex_);
            self->dialog_open_ = false;
            if (list && list[0]) {
                self->picked_ = fs::path(std::u8string(reinterpret_cast<const char8_t*>(list[0])));
                self->picked_ready_ = true;
            }
        },
        this, window_, filters, 2, nullptr, false);
}

void Installer::draw(ImGuiHost&) {
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("Install", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::TextUnformatted("New Moon: install");
    ImGui::Separator();
    ImGui::TextWrapped(
        "%s",
        options_.reason.empty()
            ? "Pick your disc image. It is copied into the game folder and never changed; then the game is checked and "
              "its code translated. This takes a few minutes and needs about 5 GB of free space."
            : options_.reason.c_str());
    ImGui::TextWrapped("You need the American (NTSC-U) Persona 3 FES disc image, serial SLUS-21621, as an .iso file "
                       "you dumped yourself.");
    ImGui::Spacing();
    const bool working = working_.load(), finished = finished_.load();
    if (!working && !finished) {
        if (ImGui::Button("Choose the disc image (.iso)...")) pick_file();
        ImGui::SameLine();
        ImGui::TextDisabled("%s", dialog_open_ ? "waiting for the file dialog ..." : "");
    }
    {
        std::lock_guard lock(mutex_);
        if (picked_ready_ && !working && !finished) {
            picked_ready_ = false;
            if (thread_.joinable()) thread_.join();
            thread_ = std::thread([this, p = picked_] { worker(p); });
        }
    }
    ImGui::Spacing();
    std::vector<InstallerStep> steps;
    std::string status, problem;
    {
        std::lock_guard lock(mutex_);
        steps = steps_;
        status = status_;
        problem = problem_;
    }
    for (const InstallerStep& s : steps) {
        const char* mark = s.state == InstallerStep::State::Done      ? "[done]   "
                           : s.state == InstallerStep::State::Running ? "[working]"
                           : s.state == InstallerStep::State::Failed  ? "[FAILED] "
                                                                      : "[ ]      ";
        ImVec4 colour = s.state == InstallerStep::State::Done      ? ImVec4(0.4f, 0.9f, 0.4f, 1)
                        : s.state == InstallerStep::State::Failed  ? ImVec4(0.95f, 0.45f, 0.35f, 1)
                        : s.state == InstallerStep::State::Running ? ImVec4(0.95f, 0.85f, 0.4f, 1)
                                                                   : ImVec4(0.6f, 0.6f, 0.6f, 1);
        ImGui::TextColored(colour, "%s %s", mark, s.name.c_str());
        if (s.state == InstallerStep::State::Done && !s.detail.empty()) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", s.detail.c_str());
        }
    }
    if (working) {
        const double p = progress_.load();
        if (p < 0)
            ImGui::ProgressBar(-1.0f * static_cast<float>(ImGui::GetTime()), ImVec2(-FLT_MIN, 0), status.c_str());
        else
            ImGui::ProgressBar(static_cast<float>(p), ImVec2(-FLT_MIN, 0));
        if (ImGui::Button("Cancel")) cancel_.store(true);
    }
    if (finished && !succeeded_.load()) {
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.35f, 1), "The install did not finish.");
        ImGui::TextWrapped("%s", problem.c_str());
        if (ImGui::Button("Try another file")) {
            finished_.store(false);
            cancel_.store(false);
            std::lock_guard lock(mutex_);
            for (InstallerStep& s : steps_) s = InstallerStep{s.name, InstallerStep::State::Waiting, {}};
            problem_.clear();
        }
        ImGui::SameLine();
    }
    if (finished && succeeded_.load()) {
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.4f, 1), "The install finished.");
        ImGui::TextWrapped("%s", options_.copy_only ? "The image was copied. (Copy-only mode: nothing else was run.)"
                                                    : "Close this window. The game's translated code is built next by "
                                                      "Install.cmd (Build.cmd), and then Play.cmd starts the game.");
    }
    if (!working && ImGui::Button("Close")) {
        SDL_Event quit{};
        quit.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&quit);
    }
    ImGui::End();
}

#endif

int Installer::run() {
    // A Direct3D device of the installer's own (the game's is the renderer's).
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 1, D3D11_SDK_VERSION, &device,
                                   nullptr, &context);
    if (FAILED(hr))
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 1, D3D11_SDK_VERSION, &device,
                               nullptr, &context);
    if (FAILED(hr)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "New Moon", "No Direct3D 11 device could be created.",
                                 window_);
        return 1;
    }
    SwapChain chain;
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(window_, &pw, &ph);
    std::string why;
    void* hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    if (!hwnd || !chain.create(device.Get(), hwnd, static_cast<u32>(pw), static_cast<u32>(ph), why)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "New Moon", why.c_str(), window_);
        return 1;
    }
    ImGuiHost host;
    if (!host.init(window_, device.Get(), context.Get())) return 1;

    if (!options_.source.empty()) {
        std::lock_guard lock(mutex_);
        picked_ = options_.source;
        picked_ready_ = true;
    }
    bool quit = false, shot_taken = false;
    unsigned long long shown_at = 0;
    int exit_code = 1;
    while (!quit) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            host.process_event(e);
            if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
                if (!dialog_open_.load()) quit = true;
            }
            if (e.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED)
                host.set_scale(SDL_GetWindowDisplayScale(window_) * host.base_scale());
        }
        if (options_.exit_when_done && finished_.load()) {
            exit_code = succeeded_.load() ? 0 : 1;
            // A moment to show the result, then out.
            if (!shown_at) shown_at = SDL_GetTicks();
            if (SDL_GetTicks() - shown_at > 1200) quit = true;
        }
        SDL_GetWindowSizeInPixels(window_, &pw, &ph);
        if (pw > 0 && ph > 0) {
            if (static_cast<u32>(pw) != chain.width() || static_cast<u32>(ph) != chain.height())
                chain.resize(static_cast<u32>(pw), static_cast<u32>(ph));
            ID3D11RenderTargetView* rtv = chain.rtv();
            context->OMSetRenderTargets(1, &rtv, nullptr);
            const float clear[4] = {0.05f, 0.05f, 0.08f, 1};
            context->ClearRenderTargetView(rtv, clear);
            const D3D11_VIEWPORT vp{0, 0, static_cast<float>(pw), static_cast<float>(ph), 0, 1};
            context->RSSetViewports(1, &vp);
            host.begin_frame();
            draw(host);
            host.render(rtv);
            if (options_.exit_when_done && finished_.load() && !options_.screenshot.empty() && !shot_taken &&
                shown_at && SDL_GetTicks() - shown_at > 600) {
                std::vector<u8> rgba;
                u32 w = 0, h = 0;
                std::string ignored;
                if (chain.read_back(rgba, w, h)) render::write_png(options_.screenshot, w, h, rgba.data(), ignored);
                shot_taken = true;
            }
            chain.present(true);
        } else {
            SDL_Delay(30);
        }
    }
    cancel_.store(true);
    if (thread_.joinable()) thread_.join();
    if (finished_.load() && succeeded_.load()) exit_code = 0;
    host.shutdown();
    return exit_code;
}

} // namespace p3fes::ui
