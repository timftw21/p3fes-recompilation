#include "ui/overlay.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <format>

#include <SDL3/SDL.h>

#include "imgui.h"
#include "install/disc.h"
#include "system/console_clock.h"
#include "ui/app.h"

namespace p3fes::ui {

namespace {

// Layout in units of the current font's height, so it follows the font and the display's scale.
float em() { return ImGui::GetFontSize(); }
float label_width() { return 11.0f * em(); }

const ImVec4 kGood(0.47f, 0.82f, 0.55f, 1.0f), kBad(0.95f, 0.50f, 0.42f, 1.0f), kNotice(0.95f, 0.82f, 0.45f, 1.0f);

// A section's heading: semibold text over a rule.
void section(const char* title) {
    ImGui::Dummy(ImVec2(0, em() * 0.2f));
    ImFont* font = heading_font();
    if (font) ImGui::PushFont(font, 0.0f);
    ImGui::SeparatorText(title);
    if (font) ImGui::PopFont();
}

// A form row: the label in the left column; the next widget follows in the right one, at most 22 em wide.
void row(const char* label) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(label_width());
    ImGui::SetNextItemWidth(std::min(ImGui::GetContentRegionAvail().x, 22.0f * em()));
}

// A read-only row: the label and its value.
void value_row(const char* label, const std::string& value) {
    row(label);
    ImGui::TextUnformatted(value.c_str());
}

// Help text under a field, in the right column.
void note(const std::string& s) {
    ImGui::Indent(label_width());
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", s.c_str());
    ImGui::PopStyleColor();
    ImGui::Unindent(label_width());
}

// The button that puts a tab's settings back, at the end of the tab.
bool restore_button(const char* label) {
    ImGui::Dummy(ImVec2(0, em() * 0.4f));
    return ImGui::Button(label);
}

bool combo(const char* id, int& index, const std::vector<std::string>& items) {
    bool changed = false;
    const char* preview =
        index >= 0 && index < static_cast<int>(items.size()) ? items[static_cast<size_t>(index)].c_str() : "";
    // The arrow sits on the field's own colour rather than a button's.
    ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGui::GetStyleColorVec4(ImGuiCol_FrameBgHovered));
    const bool open = ImGui::BeginCombo(id, preview);
    ImGui::PopStyleColor(2);
    if (open) {
        for (int i = 0; i < static_cast<int>(items.size()); ++i) {
            const bool selected = i == index;
            if (ImGui::Selectable(items[static_cast<size_t>(i)].c_str(), selected)) {
                index = i;
                changed = true;
            }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    return changed;
}

void text(const std::string& s) { ImGui::TextUnformatted(s.c_str()); }
void wrapped(const std::string& s) { ImGui::TextWrapped("%s", s.c_str()); }
void muted(const std::string& s) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", s.c_str());
    ImGui::PopStyleColor();
}

void yes_no(const char* label, bool value) {
    row(label);
    ImGui::TextColored(value ? kGood : kBad, "%s", value ? "Yes" : "No");
}

std::string utc_offset(int minutes) {
    return std::format("UTC{}{:02}:{:02}", minutes < 0 ? '-' : '+', std::abs(minutes) / 60, std::abs(minutes) % 60);
}

// The main action of a row of buttons: in the accent colour.
bool primary_button(const char* label) {
    const ImVec4 accent = ImGui::GetStyleColorVec4(ImGuiCol_CheckMark);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(accent.x * 0.75f, accent.y * 0.75f, accent.z * 0.75f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, accent);
    const bool pressed = ImGui::Button(label);
    ImGui::PopStyleColor(2);
    return pressed;
}

} // namespace

void Overlay::toast(const std::string& message) {
    {
        std::lock_guard lock(toast_mutex_);
        toast_ = message;
    }
    toast_until_ms_.store(SDL_GetTicks() + 6000);
}

bool Overlay::wants_frames() const {
    return open_.load() || stop_visible_.load() || SDL_GetTicks() < toast_until_ms_.load();
}

void Overlay::shutdown() { host_.shutdown(); }

void Overlay::process_event(const SDL_Event& event) { host_.process_event(event); }

void Overlay::render(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11RenderTargetView* target, u32, u32) {
    // The technical overlay is drawn with each composition but asks for none of its own (wants_frames): it never adds
    // frames to the game's.
    const bool stats = app_.settings().display.stats_overlay;
    if (!wants_frames() && !stats) return;
    if (!host_.ready() && !host_.init(app_.window(), device, context)) return;
    // The SDL backend normally shows the cursor every frame, even for stats and notifications.
    if (wants_event())
        ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
    else
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    host_.begin_frame();
    if (stats) draw_stats();
    if (open_.load()) draw_settings();
    if (stop_visible_.load()) draw_stop();
    draw_toast();
    host_.render(target);
}

void Overlay::draw_toast() {
    if (SDL_GetTicks() >= toast_until_ms_.load()) return;
    std::string message;
    {
        std::lock_guard lock(toast_mutex_);
        message = toast_;
    }
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, 16.0f), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.92f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14, 10));
    ImGui::Begin("##toast", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings);
    text(message);
    ImGui::End();
    ImGui::PopStyleVar();
}

// The technical overlay (F3): the game's frame rate and frame times, the time each part of a frame took, what the
// renderer drew and at what size, the display's pace. Top left, over the game; it takes no input and the game keeps
// running.
void Overlay::draw_stats() {
    const LiveStats& s = app_.presenter().live_stats();
    system::FramePacer& pacer = app_.pacer();
    ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.72f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 8));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, 2));
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.82f);
    ImGui::Begin("##stats", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    // Measured from frames handed to the presenter, including the higher-rate game frames.
    double sum = 0, worst = 0;
    size_t n = 0;
    for (size_t i = s.count; i > 0 && sum < 1000.0; --i, ++n) {
        sum += s.interval_ms[i - 1];
        worst = std::max(worst, static_cast<double>(s.interval_ms[i - 1]));
    }
    const double avg = n ? sum / static_cast<double>(n) : 0;
    ImFont* heading = heading_font();
    if (heading) ImGui::PushFont(heading, 0.0f);
    if (avg > 0) ImGui::Text("%.2f fps", 1000.0 / avg);
    else ImGui::TextUnformatted("-- fps");
    if (heading) ImGui::PopFont();
    if (avg > 0) {
        ImGui::SameLine();
        ImGui::TextDisabled("%.1f ms a frame, worst %.1f", avg, worst);
    }
    if (s.count > 1)
        ImGui::PlotLines("##frames", s.interval_ms.data(), static_cast<int>(s.count), 0, nullptr, 0.0f, 66.7f,
                         ImVec2(17.0f * em(), 2.4f * em()));
    const float column = 5.2f * em();
    const auto line = [&](const char* label, const std::string& value) {
        ImGui::TextDisabled("%s", label);
        ImGui::SameLine(column);
        ImGui::TextUnformatted(value.c_str());
    };
    line("EE", std::format("{:.2f} ms a blank", pacer.last().ee_ms));
    line("Render", s.gpu_ms >= 0 ? std::format("{:.2f} ms CPU, {:.2f} ms GPU", s.render_ms, s.gpu_ms)
                                 : std::format("{:.2f} ms CPU", s.render_ms));
    line("Draws", std::format("{} ({} meshes), {}", s.draws, s.mesh_draws,
                              s.vertices < 10000 ? std::format("{} vertices", s.vertices)
                                                 : std::format("{:.1f}k vertices", static_cast<double>(s.vertices) / 1000.0)));
    line("State", std::format("{} changes, {} targets, {} uploads", s.state_changes, s.target_switches, s.texture_uploads));
    const auto span = pacer.span();
    const double seconds = span.last_ns > span.first_ns ? static_cast<double>(span.last_ns - span.first_ns) / 1e9 : 0;
    line("Display", seconds > 1.0 ? std::format("{:.2f} blanks/s, {} hitches",
                                                static_cast<double>(span.last_field - span.first_field) / seconds, pacer.hitches())
                                  : std::format("{} hitches", pacer.hitches()));
    line("Picture", s.image_w ? std::format("{} x {}, {}x, {}", s.image_w, s.image_h, s.scale, s.widescreen ? "16:9" : "4:3")
                              : std::string("--"));
    line("GPU", s.adapter.empty() ? std::string("--")
                                  : s.adapter + (s.warp ? " (WARP)" : "") +
                                        (s.video_memory ? std::format(", {:.0f} MB", static_cast<double>(s.video_memory) / (1 << 20)) : ""));
    ImGui::End();
    ImGui::PopFont();
    ImGui::PopStyleVar(2);
}

void Overlay::draw_stop() {
    const StopInfo& stop = app_.stop_info();
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(io.DisplaySize.x * 0.9f, 46.0f * em()), 0));
    ImGui::SetNextWindowBgAlpha(0.97f);
    ImGui::Begin("The game stopped", nullptr,
                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
    wrapped("The recompiled game stopped on purpose at a point this build does not support yet. Nothing crashed; the "
            "reason is below, and the same text is in data/local/reports.");
    section("Stop");
    text(stop.reason);
    if (!stop.text.empty()) muted(stop.text);
    if (!stop.function.empty()) muted(stop.function);
    ImGui::Dummy(ImVec2(0, em() * 0.4f));
    if (primary_button("Quit")) app_.request_quit();
    ImGui::SameLine();
    if (ImGui::Button("Copy the stop to the clipboard"))
        SDL_SetClipboardText((stop.reason + "\n" + stop.text + "\n" + stop.function).c_str());
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("F1 opens the settings");
    ImGui::End();
}

// A window's title bar, drawn over ImGui's own (which has an empty title): the project icon, as a native window shows its
// icon, the name in the headings' font and what the window is, muted. `height` is the bar's height.
void Overlay::title_bar(float height, const char* what) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetWindowPos();
    draw->PushClipRect(pos, ImVec2(pos.x + ImGui::GetWindowWidth(), pos.y + height), false);
    float x = pos.x + ImGui::GetStyle().FramePadding.x;
    // The icon's texture is made at the size it is drawn in pixels, so each texel is one pixel.
    const float framebuffer = std::max(ImGui::GetIO().DisplayFramebufferScale.x, 1e-3f);
    const u32 pixels = static_cast<u32>(std::lround(em() * 1.4f * framebuffer));
    if (ID3D11ShaderResourceView* icon = host_.icon(pixels)) {
        const float side = static_cast<float>(pixels) / framebuffer;
        const ImVec2 at(std::floor(x), std::floor(pos.y + (height - side) * 0.5f));
        draw->AddImage(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(icon)), at, ImVec2(at.x + side, at.y + side));
        x += side + em() * 0.45f;
    }
    const auto label = [&](ImFont* font, const char* text, ImU32 colour) {
        if (font) ImGui::PushFont(font, 0.0f);
        const ImVec2 size = ImGui::CalcTextSize(text);
        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(x, std::floor(pos.y + (height - size.y) * 0.5f)),
                      colour, text);
        x += size.x;
        if (font) ImGui::PopFont();
    };
    label(heading_font(), "New Moon", ImGui::GetColorU32(ImGuiCol_Text));
    x += em() * 0.5f;
    label(nullptr, what, ImGui::GetColorU32(ImGuiCol_TextDisabled));
    draw->PopClipRect();
}

void Overlay::draw_settings() {
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(
        ImVec2(std::min(io.DisplaySize.x * 0.94f, 50.0f * em()), std::min(io.DisplaySize.y * 0.9f, 36.0f * em())));
    bool open = true;
    const Settings before = app_.settings();
    // The title bar is half an em taller than a frame each way, for the icon; its contents are drawn by title_bar().
    const ImVec2 padding = ImGui::GetStyle().FramePadding;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padding.x, em() * 0.5f));
    ImGui::Begin("###settings", &open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    title_bar(em() * 2.0f, "Settings");
    // The tabs' contents scroll in a region of their own above the footer, which stays at the bottom.
    const float footer = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 2 + 1;
    if (ImGui::BeginTabBar("sections", ImGuiTabBarFlags_FittingPolicyScroll)) {
        const int selected = selected_tab_.exchange(-1);
        const auto tab = [&](const char* name, int index, void (Overlay::*body)()) {
            if (!ImGui::BeginTabItem(name, nullptr, selected == index ? ImGuiTabItemFlags_SetSelected : 0)) return;
            ImGui::BeginChild("content", ImVec2(0, -footer), ImGuiChildFlags_None, ImGuiWindowFlags_None);
            ImGui::Dummy(ImVec2(0, em() * 0.1f));
            (this->*body)();
            ImGui::EndChild();
            ImGui::EndTabItem();
        };
        tab("Display", 0, &Overlay::tab_display);
        tab("System", 1, &Overlay::tab_system);
        tab("Enhancements", 2, &Overlay::tab_enhancements);
        tab("Audio", 3, &Overlay::tab_audio);
        tab("Controls", 4, &Overlay::tab_controls);
        tab("Memory cards", 5, &Overlay::tab_cards);
        tab("Game files", 6, &Overlay::tab_files);
        tab("Advanced", 7, &Overlay::tab_advanced);
        ImGui::EndTabBar();
    }
    ImGui::Separator();
    const float right_edge = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    if (ImGui::Button("Restore all defaults")) ImGui::OpenPopup("Restore all defaults?");
    if (ImGui::BeginPopupModal("Restore all defaults?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        text("Every setting goes back to its default, including the controls.");
        ImGui::Dummy(ImVec2(0, em() * 0.3f));
        if (primary_button("Restore")) {
            app_.restore_defaults(0);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    // Restart, Quit and Resume at the right.
    const ImGuiStyle& style = ImGui::GetStyle();
    const auto button_width = [&](const char* label) { return ImGui::CalcTextSize(label).x + style.FramePadding.x * 2; };
    const float buttons = button_width("Restart game") + button_width("Quit the game") + button_width("Resume (F1)") +
                          style.ItemSpacing.x * 2;
    ImGui::SameLine();
    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), right_edge - buttons));
    if (ImGui::Button("Restart game")) ImGui::OpenPopup("Restart the game?");
    if (ImGui::BeginPopupModal("Restart the game?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        text("The game starts again from the beginning. Progress since your last save is lost.");
        ImGui::Dummy(ImVec2(0, em() * 0.3f));
        if (primary_button("Restart")) {
            app_.request_restart();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Quit the game")) app_.request_quit();
    ImGui::SameLine();
    if (primary_button("Resume (F1)")) open = false;
    ImGui::End();
    if (!(before == app_.settings())) app_.settings_changed();
    if (!open) app_.set_overlay_open(false);
}

void Overlay::tab_display() {
    DisplaySettings& d = app_.settings().display;
    section("Window");
    int mode = static_cast<int>(d.mode);
    row("Mode");
    if (combo("##mode", mode, {"Windowed", "Borderless fullscreen", "Fullscreen"})) d.mode = static_cast<WindowMode>(mode);
    const auto& monitors = app_.monitors();
    if (!monitors.empty()) {
        d.monitor = std::clamp(d.monitor, 0, static_cast<int>(monitors.size()) - 1);
        row("Monitor");
        combo("##monitor", d.monitor, monitors);
    }
    row("VSync");
    ImGui::Checkbox("##vsync", &d.vsync);
    note("VSync reduces tearing and limits the frame rate to the display's refresh rate. "
         "Change the target under Enhancements.");
    u32 w = 0, h = 0;
    app_.window_pixel_size(w, h);
    value_row("Size", std::format("{} x {} pixels", w, h));

    section("Picture");
    const int scale = effective_resolution_scale(app_.settings().enhancements);
    value_row("Internal resolution", scale == 1 ? std::string("1x (native, the reference)") : std::format("{}x", scale));
    value_row("Aspect", effective_widescreen(app_.settings().enhancements) ? "16:9 (widescreen)" : "4:3, pillarboxed");
    note("Both are enhancements: see the Enhancements tab.");
    if (restore_button("Restore display defaults")) app_.restore_defaults(1);
}

void Overlay::tab_system() {
    SystemSettings& s = app_.settings().system;
    section("Clock");
    row("Time zone");
    ImGui::Checkbox("Use this computer's##tz", &s.time_zone_from_host);
    if (s.time_zone_from_host) {
        value_row("Offset", utc_offset(host_time_zone_minutes()));
    } else {
        row("Offset (minutes)");
        ImGui::SliderInt("##offset", &s.time_zone_minutes, -12 * 60, 14 * 60);
        note(utc_offset(s.time_zone_minutes));
    }
    int format = static_cast<int>(s.date_format);
    row("Date format");
    if (combo("##date", format, {"Year/Month/Day", "Month/Day/Year", "Day/Month/Year"}))
        s.date_format = static_cast<DateFormat>(format);
    row("24-hour clock");
    ImGui::Checkbox("##24h", &s.clock_24h);
    const system::DateTime now = system::date_time_from_unix(system::host_unix_seconds(), time_zone_minutes(s));
    const std::string date =
        s.date_format == DateFormat::YearMonthDay   ? std::format("{:04}/{:02}/{:02}", now.year, now.month, now.day)
        : s.date_format == DateFormat::MonthDayYear ? std::format("{:02}/{:02}/{:04}", now.month, now.day, now.year)
                                                    : std::format("{:02}/{:02}/{:04}", now.day, now.month, now.year);
    const int hour12 = now.hour % 12 == 0 ? 12 : now.hour % 12;
    const std::string clock = s.clock_24h ? std::format("{:02}:{:02}", now.hour, now.minute)
                                          : std::format("{}:{:02} {}", hour12, now.minute, now.hour < 12 ? "AM" : "PM");
    value_row("The console shows", date + "   " + clock);

    section("Console");
    value_row("Language", "English");
    value_row("Screen", "4:3");
    note("The console answers these as its system configuration. They are read when the game starts, so a change takes "
         "effect when the game restarts (Restart game, below). The time on memory card entries uses this computer's "
         "clock.");
    if (restore_button("Restore system defaults")) app_.restore_defaults(2);
}

void Overlay::tab_enhancements() {
    EnhancementSettings& e = app_.settings().enhancements;
    row("Original");
    ImGui::Checkbox("Every enhancement off##original", &e.original);
    note("Each enhancement is off by default and behind this one switch, which keeps their settings for when it is "
         "turned off again. The accuracy checks always run with them off.");

    section("Frame rate");
    ImGui::BeginDisabled(e.original);
    const u32 monitor = app_.monitor_millihz();
    std::vector<std::string> rates;
    int selected = 0;
    for (int hz : kFrameRates) {
        if (hz == e.frame_rate) selected = static_cast<int>(rates.size());
        if (hz == 0) rates.emplace_back("Original (29.97 fps)");
        else if (hz == kMonitorRate)
            rates.push_back(monitor ? std::format("Match monitor ({:.2f} Hz)", monitor / 1000.0)
                                    : std::string("Match monitor (unknown, using original)"));
        else rates.push_back(std::format("{} fps", hz));
    }
    row("Target");
    if (combo("##frame_rate", selected, rates)) e.frame_rate = kFrameRates[selected];
    ImGui::EndDisabled();
    note("Runs motion and drawing more often. Game timers and movies keep their original speed. "
         "VSync limits the target to your display's refresh rate. Press F3 to see the measured rate.");

    section("Internal resolution");
    ImGui::BeginDisabled(e.original);
    // The sizes shown are for the game's 640 x 448 display buffer (R-PRESENT).
    std::vector<std::string> scales;
    for (int s = 1; s <= 8; ++s)
        scales.push_back(s == 1 ? std::string("1x native, 640 x 448 (the reference)")
                                : std::format("{}x, {} x {}", s, 640 * s, 448 * s));
    int index = std::clamp(e.resolution_scale, 1, 8) - 1;
    row("Scale");
    if (combo("##scale", index, scales)) e.resolution_scale = index + 1;
    ImGui::EndDisabled();
    note("Draws the game's 2D and 3D at a multiple of its native resolution: sharper edges and geometry. Textures stay as "
         "the disc has them, and the picture is averaged down to the window when it is larger. 3x suits a 1080p screen "
         "and 5x a 4K one; each step costs the graphics card the square of the scale.");

    section("Widescreen");
    ImGui::BeginDisabled(e.original);
    row("16:9");
    ImGui::Checkbox("##widescreen", &e.widescreen);
    ImGui::EndDisabled();
    note("Widens the game's 3D cameras to 16:9, so more of each scene is drawn at the sides. HUD panels at the corners "
         "move out to the screen's edges; text boxes, menus and full-screen pictures stay in the middle, and movies keep "
         "their 4:3 shape with black bars.");
    ImGui::Dummy(ImVec2(0, em() * 0.2f));
    muted("Changes take effect at the next frame.");
    if (restore_button("Restore enhancement defaults")) app_.restore_defaults(3);
}

void Overlay::tab_audio() {
    AudioSettings& a = app_.settings().audio;
    section("Output");
    int percent = static_cast<int>(a.volume * 100.0f + 0.5f);
    row("Volume");
    if (ImGui::SliderInt("##volume", &percent, 0, 100, "%d%%")) a.volume = static_cast<float>(percent) / 100.0f;
    std::vector<std::string> names{"System default"};
    for (const std::string& n : app_.audio_devices()) names.push_back(n);
    int index = 0;
    for (size_t i = 0; i < app_.audio_devices().size(); ++i)
        if (app_.audio_devices()[i] == a.device) index = static_cast<int>(i) + 1;
    row("Device");
    if (combo("##device", index, names)) a.device = index == 0 ? std::string() : names[static_cast<size_t>(index)];
    value_row("Playing on", app_.audio().is_open() ? app_.audio().device_name()
                                                   : std::string("no device (the game runs without sound)"));
    note("Changes are heard at once.");
    if (restore_button("Restore audio defaults")) app_.restore_defaults(4);
}

void Overlay::tab_controls() {
    ControlSettings& c = app_.settings().controls;
    const bool ps = c.playstation_labels;
    section("Pad");
    int labels = ps ? 0 : 1;
    row("Button names");
    if (combo("##names", labels, {"PlayStation (Cross, Circle ...)", "Positions (South, East ...)"}))
        c.playstation_labels = labels == 0;
    int rumble = static_cast<int>(c.rumble * 100.0f + 0.5f);
    row("Rumble strength");
    if (ImGui::SliderInt("##rumble", &rumble, 0, 100, "%d%%")) c.rumble = static_cast<float>(rumble) / 100.0f;
    int dead = static_cast<int>(c.dead_zone * 100.0f + 0.5f);
    row("Stick dead zone");
    if (ImGui::SliderInt("##dead", &dead, 0, 60, "%d%%")) c.dead_zone = static_cast<float>(dead) / 100.0f;
    value_row("Gamepad", app_.input().gamepad_connected() ? app_.input().gamepad_name()
                                                          : std::string("none (the keyboard drives the pad)"));
    value_row("Pad mode", app_.live_pad().mode.load() == 0x73 ? "analog (the game set it)" : "digital (the game set it)");

    section("Buttons");
    const int active = app_.rebinding();
    if (active >= 0) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(kNotice, "Press a %s for %s ... (Escape cancels)",
                           app_.rebinding_keyboard() ? "key" : "gamepad button",
                           std::string(input::control_name(static_cast<input::Control>(active), ps)).c_str());
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) app_.cancel_rebind();
    }
    // The whole tab scrolls; the table has no scrolling of its own.
    if (ImGui::BeginTable("bindings", 4,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn("Control");
        ImGui::TableSetupColumn("Keyboard");
        ImGui::TableSetupColumn("Gamepad");
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < input::kControlCount; ++i) {
            const auto control = static_cast<input::Control>(i);
            input::Binding& b = c.bindings.controls[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            text(std::string(input::control_name(control, ps)));
            ImGui::TableNextColumn();
            const bool key_active = active == static_cast<int>(i) && app_.rebinding_keyboard();
            const char* key_name = b.key ? SDL_GetScancodeName(static_cast<SDL_Scancode>(b.key)) : "none";
            if (ImGui::Button(key_active ? "press a key..." : (key_name && *key_name ? key_name : "?"),
                              ImVec2(-FLT_MIN, 0)))
                app_.begin_rebind(control, true);
            ImGui::TableNextColumn();
            if (i < input::kButtonCount) {
                const bool pad_active = active == static_cast<int>(i) && !app_.rebinding_keyboard();
                std::string pad_name = b.button >= 0         ? std::string(input::button_name(b.button, ps))
                                       : b.trigger_axis >= 0 ? std::string(input::axis_name(b.trigger_axis))
                                                             : std::string("none");
                if (ImGui::Button(pad_active ? "press a button..." : (pad_name + "###pad").c_str(),
                                  ImVec2(-FLT_MIN, 0)))
                    app_.begin_rebind(control, false);
            } else {
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("the stick");
            }
            ImGui::TableNextColumn();
            if (ImGui::Button("Clear")) {
                input::clear_key(c.bindings, control);
                if (i < input::kButtonCount) input::clear_button(c.bindings, control);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (restore_button("Restore control defaults")) app_.restore_defaults(5);
}

void Overlay::tab_cards() {
    muted("Each slot is a folder in data/user/memcards; each save is a folder in it. Import and export use .psu files "
          "(uLaunchELF and mymc). A Persona 3 save (BASLUS-21569Save...) imported here is the one FES reads for its "
          "carry-over.");
    if (!app_.card_message().empty()) ImGui::TextColored(kNotice, "%s", app_.card_message().c_str());
    for (int slot = 0; slot < static_cast<int>(memcard::kSlots); ++slot) {
        ImGui::PushID(slot);
        const auto& saves = app_.saves(slot);
        u64 used = 0;
        for (const auto& s : saves) used += s.clusters;
        section(std::format("Slot {}", slot + 1).c_str());
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", std::format("{} save{}, about {} KB of {} KB used", saves.size(),
                                              saves.size() == 1 ? "" : "s", used, memcard::kAllocatableClusters).c_str());
        if (ImGui::Button("Import a .psu save...")) app_.post_job({CardJob::Kind::Import, slot, {}, {}});
        ImGui::SameLine();
        if (ImGui::Button("Import a card image...")) app_.post_job({CardJob::Kind::ImportImage, slot, {}, {}});
        ImGui::SameLine();
        if (ImGui::Button("Export as a card image...")) app_.post_job({CardJob::Kind::ExportImage, slot, {}, {}});
        ImGui::SameLine();
        if (ImGui::Button("Refresh")) app_.request_refresh_lists();
        if (!saves.empty() &&
            ImGui::BeginTable("saves", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH)) {
            ImGui::TableSetupColumn("Save");
            ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed);
            for (const memcard::SaveInfo& s : saves) {
                ImGui::PushID(s.folder.c_str());
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                text(s.title.empty() ? s.folder : s.title);
                ImGui::SameLine();
                ImGui::TextDisabled("%s%s", s.title.empty() ? "" : s.folder.c_str(), s.carry_over ? "   Persona 3 carry-over" : "");
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("%u files, %llu bytes", s.files, static_cast<unsigned long long>(s.bytes));
                ImGui::TableNextColumn();
                if (ImGui::Button("Export .psu...")) app_.post_job({CardJob::Kind::Export, slot, s.folder, {}});
                ImGui::SameLine();
                if (ImGui::Button("Delete")) {
                    confirm_delete_ = s.folder;
                    confirm_slot_ = slot;
                    ImGui::OpenPopup("Delete this save?");
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (saves.empty()) ImGui::TextDisabled("No saves.");
        ImGui::PopID();
    }
    if (ImGui::BeginPopupModal("Delete this save?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        text(std::format("{} in slot {} will be deleted. This cannot be undone.", confirm_delete_, confirm_slot_ + 1));
        ImGui::Dummy(ImVec2(0, em() * 0.3f));
        if (primary_button("Delete")) {
            app_.post_job({CardJob::Kind::Delete, confirm_slot_, confirm_delete_, {}});
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Keep it")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::Dummy(ImVec2(0, em() * 0.3f));
    muted("Card images are whole 8 MB .ps2 cards (PCSX2 and mymc). Importing one adds its saves to the slot and replaces "
          "saves of the same name; exporting writes every save of the slot.");
}

void Overlay::tab_files() {
    const GameStatus& g = app_.game_status();
    section("Game");
    value_row("Title", "Shin Megami Tensei: Persona 3 FES (USA)");
    value_row("Serial", g.serial);
    section("Disc image");
    value_row("File", g.iso_found ? g.iso_path : std::string("not found"));
    if (g.iso_found)
        value_row("Size", std::format("{} ({})", format_size(g.iso_size), g.size_matches ? "as expected" : "NOT the supported size"));
    section("Checks");
    yes_no("Disc image found", g.iso_found);
    yes_no("Supported size", g.size_matches);
    yes_no("Executable and index extracted", g.extracted);
    yes_no("Game code built in", g.guest_built);
    row("Supported SHA-256");
    ImGui::TextDisabled("%s", g.expected_sha256.c_str());
    note("Redump 4125. The full hash check runs in the installer (Install.cmd, or p3fes --install), which also explains a "
         "wrong region, a different game or a bad dump in plain words. The ISO is only ever read.");
}

void Overlay::tab_advanced() {
    system::FramePacer& pacer = app_.pacer();
    const auto span = pacer.span();
    const double seconds = span.last_ns > span.first_ns ? static_cast<double>(span.last_ns - span.first_ns) / 1e9 : 0;
    section("Pacing");
    value_row("Blanks delivered", std::format("{}", pacer.vblanks()));
    value_row("Hitches", std::format("{}   (worst lateness {:.2f} ms)", pacer.hitches(), pacer.max_late_ms()));
    if (seconds > 1.0)
        value_row("Measured rate", std::format("{:.2f} blanks a second (the display runs at 59.94)",
                                               static_cast<double>(span.last_field - span.first_field) / seconds));
    value_row("Last frame", std::format("EE {:.2f} ms, render thread {:.2f} ms", static_cast<double>(pacer.last().ee_ms),
                                        app_.presenter().last_render_ms()));
    value_row("Audio", std::format("{} frames from the mixer, {} of silence", app_.audio().frames_pulled(),
                                   app_.audio().frames_silent()));
    value_row("Pad reads", std::format("{}", app_.live_pad().reads.load()));
    section("Overlay");
    row("Technical overlay");
    ImGui::Checkbox("Show over the game (F3)##stats", &app_.settings().display.stats_overlay);
    note("Frame rate and frame times, the time each part of a frame takes, what the renderer drew and at what size.");
    section("Captures");
    if (ImGui::Button("Capture the next frame (F9)")) app_.captures().request_frame();
    ImGui::SameLine();
    if (ImGui::Button("Capture 5 seconds of performance (F10)")) app_.captures().request_performance();
    muted("Captures go to data/local/debug. They record the game's own frames, without this window, so it can stay open.");
}

} // namespace p3fes::ui
