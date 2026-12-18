#include "ui/installer.h"

#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>

#include <SDL3/SDL.h>
#include "imgui.h"
#include "ui/imgui_host.h"

namespace p3fes::ui {
namespace {

void close_window() {
    SDL_Event event{};
    event.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&event);
}

void heading(const char* text, float scale = 1.f) {
    ImGui::PushFont(heading_font(), ImGui::GetStyle().FontSizeBase * scale);
    ImGui::TextUnformatted(text);
    ImGui::PopFont();
}

bool primary(const char* text, float width) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_CheckMark));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(.49f, .54f, .92f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(.34f, .40f, .77f, 1));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
    const bool pressed = ImGui::Button(text, {width, ImGui::GetFontSize() * 2.1f});
    ImGui::PopStyleColor(4);
    return pressed;
}

// Long paths stay on one line. Keep the file name visible and show the full
// location on hover, without cutting through a UTF-8 character.
bool location(const char* label, const fs::path& path, const char* button) {
    ImGui::PushID(label);
    heading(label);
    const float width = ImGui::GetFontSize() * 6.5f;
    const float available = ImGui::GetContentRegionAvail().x - width - ImGui::GetStyle().ItemSpacing.x;
    std::string text = path.empty() ? "Choose a disc image (.iso)" : display(path);
    const float limit = available - ImGui::GetStyle().FramePadding.x * 2;
    if (ImGui::CalcTextSize(text.c_str()).x > limit) text = "... \\" + display(path.filename());
    ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(path.empty() ? ImGuiCol_TextDisabled : ImGuiCol_Text));
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0, 0.5f));
    const bool field = ImGui::Button((text + "###path").c_str(), {available, 0});
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    if (!path.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", display(path).c_str());
    ImGui::SameLine();
    const bool pressed = ImGui::Button(button, {width, 0});
    ImGui::PopID();
    return pressed || field;
}

} // namespace

void Installer::pick_file(bool folder) {
    if (working_.load() || dialog_open_.exchange(true)) return;
    picking_folder_ = folder;
    const auto picked = [](void* user, const char* const* files, int) {
        auto& self = *static_cast<Installer*>(user);
        std::lock_guard lock(self.mutex_);
        if (!files)
            self.problem_ = SDL_GetError();
        else if (files[0]) {
            if (self.picking_folder_) self.destination_ = utf8_path(files[0]) / "New Moon";
            else self.picked_ = utf8_path(files[0]);
            self.problem_.clear();
        }
        self.dialog_open_.store(false);
    };
    static constexpr SDL_DialogFileFilter filter{"PlayStation 2 disc image", "iso"};
    if (folder) SDL_ShowOpenFolderDialog(picked, this, window_, nullptr, false);
    else SDL_ShowOpenFileDialog(picked, this, window_, &filter, 1, nullptr, false);
}

void Installer::draw(ImGuiHost& host) {
    fs::path source, target;
    std::vector<InstallerStep> steps;
    std::string error;
    bool start = false;
    const bool finished = finished_.load();
    const bool success = finished && succeeded_.load();
    const bool running = !finished && working_.load();
    {
        std::lock_guard lock(mutex_);
        if (destination_.empty()) {
            PWSTR local = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) {
                destination_ = fs::path(local) / "Programs" / "New Moon";
                CoTaskMemFree(local);
            }
        }
        source = picked_;
        target = destination_;
        error = problem_;
        steps = steps_;
        start = picked_ready_;
        picked_ready_ = false;
    }
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("Setup", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                  ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
    const float em = ImGui::GetFontSize();
    const float side = em * 1.65f;
    const auto pixels = static_cast<u32>(side * ImGui::GetIO().DisplayFramebufferScale.x + .5f);
    if (auto* icon = host.icon(pixels)) {
        ImGui::Image(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(icon)), {side, side});
        ImGui::SameLine();
    }
    ImGui::AlignTextToFramePadding();
    heading("New Moon");
    ImGui::SameLine();
    ImGui::TextDisabled("Setup");
    ImGui::Separator();
    ImGui::BeginChild("Content", {0, -em * 2.1f - ImGui::GetStyle().ItemSpacing.y * 2 - 2});
    ImGui::Spacing();
    if (success) {
        heading("New Moon is ready", 1.45f);
        ImGui::TextWrapped("Start the game here or open p3fes.exe in the installation folder.");
        ImGui::Spacing();
        heading("Installed in");
        ImGui::TextWrapped("%s", display(target).c_str());
        ImGui::Spacing();
        ImGui::TextDisabled("Press F1 during play to open Settings.");
    } else if (running) {
        heading(cancel_.load() ? "Cancelling installation" : "Installing New Moon", 1.45f);
        ImGui::Spacing();
        for (const auto& step : steps) {
            const bool active = step.state == InstallerStep::State::Running;
            const bool done = step.state == InstallerStep::State::Done;
            ImGui::TextColored(ImGui::GetStyleColorVec4(done || active ? ImGuiCol_CheckMark : ImGuiCol_TextDisabled),
                               "%s", done ? "Done" : active ? "Now" : "  -");
            ImGui::SameLine(4 * em);
            ImGui::TextUnformatted(step.name.c_str());
        }
        ImGui::Spacing();
        const auto fraction = static_cast<float>(progress_.load());
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImGui::GetStyleColorVec4(ImGuiCol_CheckMark));
        ImGui::ProgressBar(fraction < 0 ? -static_cast<float>(ImGui::GetTime()) : fraction, {-1, 0});
        ImGui::PopStyleColor();
        ImGui::TextDisabled("Compiling can take several minutes. Keep this window open.");
    } else {
        heading("Install New Moon", 1.45f);
        ImGui::TextWrapped("Choose your US Persona 3 FES disc image (SLUS-21621, version 1.00). "
                           "Setup verifies a copy and builds the game on this PC. Your original stays unchanged.");
        ImGui::Spacing();
        ImGui::BeginDisabled(dialog_open_.load());
        if (location("Disc image", source, "Browse...")) pick_file();
        ImGui::Spacing();
        if (location("Install in", target, "Change...")) pick_file(true);
        ImGui::EndDisabled();
        ImGui::TextDisabled("Choose a parent folder with 5 GB free. Setup creates a new folder inside it.");
    }
    if (!error.empty()) {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(.99f, .65f, .56f, 1));
        ImGui::TextWrapped("%s", error.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::EndChild();
    ImGui::Separator();
    const float width = em * 7.2f;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x -
                         (running ? width : width * 2 + ImGui::GetStyle().ItemSpacing.x));
    if (success) {
        const bool folder = ImGui::Button("Open folder", {width, em * 2.1f});
        ImGui::SameLine();
        const bool play = primary("Play", width);
        if (folder || play) {
            const auto path = folder ? target : target / "p3fes.exe";
            if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, target.c_str(), SW_SHOW)) <= 32)
                problem_ = "Windows could not open this location.";
            else if (play) close_window();
        }
    } else if (running) {
        ImGui::BeginDisabled(cancel_.load());
        if (ImGui::Button("Cancel", {width, em * 2.1f})) cancel_.store(true);
        ImGui::EndDisabled();
    } else {
        ImGui::BeginDisabled(dialog_open_.load());
        if (ImGui::Button("Close", {width, em * 2.1f})) close_window();
        ImGui::SameLine();
        ImGui::BeginDisabled(source.empty() || target.empty());
        if (primary(finished ? "Try again" : "Install", width)) start = true;
        ImGui::EndDisabled();
        ImGui::EndDisabled();
    }
    ImGui::End();
    if (start && !running && !success) {
        if (thread_.joinable()) thread_.join();
        for (auto& step : steps_) step.state = InstallerStep::State::Waiting;
        problem_.clear();
        cancel_.store(false);
        finished_.store(false);
        working_.store(true);
        progress_.store(-1);
        thread_ = std::thread([this, source] { worker(source); });
    }
}

} // namespace p3fes::ui
