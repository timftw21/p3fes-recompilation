#include "ui/overlay.h"

#include <algorithm>
#include <cfloat>
#include <format>

#include <SDL3/SDL.h>

#include "imgui.h"
#include "install/disc.h"
#include "system/console_clock.h"
#include "ui/app.h"

namespace p3fes::ui {

namespace {

bool combo(const char* label, int& index, const std::vector<std::string>& items) {
    bool changed = false;
    const char* preview =
        index >= 0 && index < static_cast<int>(items.size()) ? items[static_cast<size_t>(index)].c_str() : "";
    if (ImGui::BeginCombo(label, preview)) {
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

void yes_no(const char* label, bool value) {
    ImGui::Text("%s", label);
    ImGui::SameLine(ImGui::GetWindowWidth() * 0.45f);
    ImGui::TextColored(value ? ImVec4(0.4f, 0.9f, 0.4f, 1) : ImVec4(0.95f, 0.45f, 0.35f, 1), "%s",
                       value ? "yes" : "no");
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
    if (!wants_frames()) return;
    if (!host_.ready() && !host_.init(app_.window(), device, context)) return;
    host_.begin_frame();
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
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, 12.0f), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.85f);
    ImGui::Begin("##toast", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings);
    text(message);
    ImGui::End();
}

void Overlay::draw_stop() {
    const StopInfo& stop = app_.stop_info();
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(io.DisplaySize.x * 0.9f, 900.0f * ImGui::GetStyle().FontScaleMain), 0));
    ImGui::SetNextWindowBgAlpha(0.96f);
    ImGui::Begin("The game stopped", nullptr,
                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
    wrapped("The recompiled game stopped on purpose at a point this build does not support yet. Nothing crashed; the "
            "reason is below, and the same text is in data/local/reports.");
    ImGui::Separator();
    text("Stop: " + stop.reason);
    if (!stop.text.empty()) wrapped(stop.text);
    if (!stop.function.empty()) wrapped(stop.function);
    ImGui::Separator();
    if (ImGui::Button("Quit")) app_.request_quit();
    ImGui::SameLine();
    if (ImGui::Button("Copy the stop to the clipboard"))
        SDL_SetClipboardText((stop.reason + "\n" + stop.text + "\n" + stop.function).c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("F1 opens the settings");
    ImGui::End();
}

void Overlay::draw_settings() {
    ImGuiIO& io = ImGui::GetIO();
    const float scale = ImGui::GetStyle().FontScaleMain;
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(
        ImVec2(std::min(io.DisplaySize.x * 0.94f, 980.0f * scale), std::min(io.DisplaySize.y * 0.9f, 640.0f * scale)));
    bool open = true;
    const Settings before = app_.settings();
    ImGui::Begin("New Moon: settings", &open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    if (ImGui::BeginTabBar("sections", ImGuiTabBarFlags_FittingPolicyScroll)) {
        const int selected = selected_tab_.exchange(-1);
        const auto flags = [&](int index) {
            return selected == index ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        };
        if (ImGui::BeginTabItem("Display", nullptr, flags(0))) {
            tab_display();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("System", nullptr, flags(1))) {
            tab_system();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Enhancements", nullptr, flags(2))) {
            tab_enhancements();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Audio", nullptr, flags(3))) {
            tab_audio();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Controls", nullptr, flags(4))) {
            tab_controls();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Memory cards", nullptr, flags(5))) {
            tab_cards();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Game files", nullptr, flags(6))) {
            tab_files();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Advanced", nullptr, flags(7))) {
            tab_advanced();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::Separator();
    if (ImGui::Button("Restore all defaults")) ImGui::OpenPopup("Restore all defaults?");
    if (ImGui::BeginPopupModal("Restore all defaults?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        text("Every setting goes back to its default, including the controls.");
        if (ImGui::Button("Restore")) {
            app_.restore_defaults(0);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Resume (F1)")) open = false;
    ImGui::SameLine();
    if (ImGui::Button("Quit the game")) app_.request_quit();
    ImGui::SameLine();
    ImGui::TextDisabled("The game is paused while this is open.");
    ImGui::End();
    if (!(before == app_.settings())) app_.settings_changed();
    if (!open) app_.set_overlay_open(false);
}

void Overlay::tab_display() {
    DisplaySettings& d = app_.settings().display;
    int mode = static_cast<int>(d.mode);
    if (combo("Window mode", mode, {"Windowed", "Borderless fullscreen", "Fullscreen"}))
        d.mode = static_cast<WindowMode>(mode);
    const auto& monitors = app_.monitors();
    if (!monitors.empty()) {
        d.monitor = std::clamp(d.monitor, 0, static_cast<int>(monitors.size()) - 1);
        combo("Monitor", d.monitor, monitors);
    }
    const int scale = effective_resolution_scale(app_.settings().enhancements);
    text(std::format("Internal resolution: {}x{}", scale,
                     scale == 1 ? " (native, the reference)" : " (an enhancement: see the Enhancements tab)"));
    ImGui::TextDisabled(effective_widescreen(app_.settings().enhancements) ? "The game is shown at 16:9 (widescreen)."
                                                                              : "The game is shown at 4:3, pillarboxed.");
    ImGui::Checkbox("VSync", &d.vsync);
    ImGui::TextDisabled("The game's own pace is 59.94 frames a second on any monitor; VSync only decides tearing.");
    u32 w = 0, h = 0;
    app_.window_pixel_size(w, h);
    text(std::format("Window: {} x {} pixels", w, h));
    if (ImGui::Button("Restore display defaults")) app_.restore_defaults(1);
}

void Overlay::tab_system() {
    SystemSettings& s = app_.settings().system;
    ImGui::Checkbox("Use this computer's time zone", &s.time_zone_from_host);
    if (s.time_zone_from_host) {
        const int m = host_time_zone_minutes();
        text(std::format("UTC{}{:02}:{:02}", m < 0 ? '-' : '+', std::abs(m) / 60, std::abs(m) % 60));
    } else {
        ImGui::SliderInt("Offset from UTC (minutes)", &s.time_zone_minutes, -12 * 60, 14 * 60);
        const int m = s.time_zone_minutes;
        text(std::format("UTC{}{:02}:{:02}", m < 0 ? '-' : '+', std::abs(m) / 60, std::abs(m) % 60));
    }
    int format = static_cast<int>(s.date_format);
    if (combo("Date format", format, {"Year/Month/Day", "Month/Day/Year", "Day/Month/Year"}))
        s.date_format = static_cast<DateFormat>(format);
    ImGui::Checkbox("24-hour clock", &s.clock_24h);
    const system::DateTime now = system::date_time_from_unix(system::host_unix_seconds(), time_zone_minutes(s));
    const std::string date =
        s.date_format == DateFormat::YearMonthDay   ? std::format("{:04}/{:02}/{:02}", now.year, now.month, now.day)
        : s.date_format == DateFormat::MonthDayYear ? std::format("{:02}/{:02}/{:04}", now.month, now.day, now.year)
                                                    : std::format("{:02}/{:02}/{:04}", now.day, now.month, now.year);
    const int hour12 = now.hour % 12 == 0 ? 12 : now.hour % 12;
    const std::string clock = s.clock_24h ? std::format("{:02}:{:02}", now.hour, now.minute)
                                          : std::format("{}:{:02} {}", hour12, now.minute, now.hour < 12 ? "AM" : "PM");
    text("The console would show: " + date + "  " + clock);
    ImGui::Separator();
    text("Language: English.   Screen: 4:3.");
    ImGui::TextDisabled(
        "The console answers these as its system configuration. They are read when the game starts, so a change");
    ImGui::TextDisabled(
        "takes effect the next time you start it. The time on memory card entries uses the host's clock.");
    if (ImGui::Button("Restore system defaults")) app_.restore_defaults(2);
}

void Overlay::tab_enhancements() {
    EnhancementSettings& e = app_.settings().enhancements;
    ImGui::Checkbox("Original (every enhancement off)", &e.original);
    wrapped("Each enhancement is off by default and behind this one switch, which keeps their settings for when it is "
            "turned off again. The accuracy checks always run with them off.");
    ImGui::Separator();
    ImGui::BeginDisabled(e.original);
    // The sizes shown are for the game's 640 x 448 display buffer (R-PRESENT).
    std::vector<std::string> scales;
    for (int s = 1; s <= 8; ++s)
        scales.push_back(s == 1 ? std::string("1x native, 640 x 448 (the reference)")
                                : std::format("{}x, {} x {}", s, 640 * s, 448 * s));
    int index = std::clamp(e.resolution_scale, 1, 8) - 1;
    if (combo("Internal resolution", index, scales)) e.resolution_scale = index + 1;
    ImGui::EndDisabled();
    wrapped("Draws the game's 2D and 3D at a multiple of its native resolution: sharper edges and geometry. Textures stay "
            "as the disc has them, and the picture is averaged down to the window when it is larger. 3x suits a 1080p "
            "screen and 5x a 4K one; each step costs the graphics card the square of the scale. It takes effect at the "
            "next frame.");
    ImGui::Separator();
    ImGui::BeginDisabled(e.original);
    ImGui::Checkbox("Widescreen (16:9)", &e.widescreen);
    ImGui::EndDisabled();
    wrapped("Widens the game's 3D cameras to 16:9, so more of each scene is drawn at the sides. HUD panels at the "
            "corners move out to the screen's edges; text boxes, menus and full-screen pictures stay in the middle, "
            "and movies keep their 4:3 shape with black bars. It takes effect at the next frame.");
    if (ImGui::Button("Restore enhancement defaults")) app_.restore_defaults(3);
}

void Overlay::tab_audio() {
    AudioSettings& a = app_.settings().audio;
    int percent = static_cast<int>(a.volume * 100.0f + 0.5f);
    if (ImGui::SliderInt("Volume", &percent, 0, 100, "%d%%")) a.volume = static_cast<float>(percent) / 100.0f;
    std::vector<std::string> names{"System default"};
    for (const std::string& n : app_.audio_devices()) names.push_back(n);
    int index = 0;
    for (size_t i = 0; i < app_.audio_devices().size(); ++i)
        if (app_.audio_devices()[i] == a.device) index = static_cast<int>(i) + 1;
    if (combo("Output device", index, names)) a.device = index == 0 ? std::string() : names[static_cast<size_t>(index)];
    text(std::format("Playing on: {}", app_.audio().is_open()
                                           ? app_.audio().device_name()
                                           : std::string("no device (the game runs without sound)")));
    ImGui::TextDisabled("Audio pauses with this window. The mixer is not connected yet: the device plays silence.");
    if (ImGui::Button("Restore audio defaults")) app_.restore_defaults(4);
}

void Overlay::tab_controls() {
    ControlSettings& c = app_.settings().controls;
    const bool ps = c.playstation_labels;
    int labels = ps ? 0 : 1;
    if (combo("Names", labels, {"PlayStation labels (Cross, Circle ...)", "Positions (South, East ...)"}))
        c.playstation_labels = labels == 0;
    int rumble = static_cast<int>(c.rumble * 100.0f + 0.5f);
    if (ImGui::SliderInt("Rumble strength", &rumble, 0, 100, "%d%%")) c.rumble = static_cast<float>(rumble) / 100.0f;
    int dead = static_cast<int>(c.dead_zone * 100.0f + 0.5f);
    if (ImGui::SliderInt("Stick dead zone", &dead, 0, 60, "%d%%")) c.dead_zone = static_cast<float>(dead) / 100.0f;
    text(app_.input().gamepad_connected() ? "Gamepad: " + app_.input().gamepad_name()
                                          : std::string("Gamepad: none (the keyboard drives the pad)"));
    text(std::format("The game has the pad in {} mode.", app_.live_pad().mode.load() == 0x73 ? "analog" : "digital"));
    ImGui::Separator();
    const int active = app_.rebinding();
    if (active >= 0) {
        text(std::format("Press a {} for {} ... (Escape cancels)", app_.rebinding_keyboard() ? "key" : "gamepad button",
                         input::control_name(static_cast<input::Control>(active), ps)));
        if (ImGui::Button("Cancel")) app_.cancel_rebind();
    }
    if (ImGui::BeginTable("bindings", 4,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp,
                          ImVec2(0, ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * 2.2f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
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
                ImGui::TextDisabled("the stick");
            }
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("Clear")) {
                input::clear_key(c.bindings, control);
                if (i < input::kButtonCount) input::clear_button(c.bindings, control);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (ImGui::Button("Restore control defaults")) app_.restore_defaults(5);
}

void Overlay::tab_cards() {
    wrapped(
        "Each slot is a folder in data/user/memcards; each save is a folder in it. Import and export use .psu files "
        "(uLaunchELF and mymc). A Persona 3 save (BASLUS-21569Save...) imported here is the one FES reads for its "
        "carry-over.");
    if (!app_.card_message().empty())
        ImGui::TextColored(ImVec4(0.95f, 0.85f, 0.4f, 1), "%s", app_.card_message().c_str());
    for (int slot = 0; slot < static_cast<int>(memcard::kSlots); ++slot) {
        ImGui::PushID(slot);
        ImGui::Separator();
        const auto& saves = app_.saves(slot);
        u64 used = 0;
        for (const auto& s : saves) used += s.clusters;
        text(std::format("Slot {}: {} saves, about {} KB of {} KB used", slot + 1, saves.size(), used,
                         memcard::kAllocatableClusters));
        if (ImGui::SmallButton("Import a .psu save...")) app_.post_job({CardJob::Kind::Import, slot, {}, {}});
        ImGui::SameLine();
        if (ImGui::SmallButton("Import a card image...")) app_.post_job({CardJob::Kind::ImportImage, slot, {}, {}});
        ImGui::SameLine();
        if (ImGui::SmallButton("Export as a card image...")) app_.post_job({CardJob::Kind::ExportImage, slot, {}, {}});
        ImGui::SameLine();
        if (ImGui::SmallButton("Refresh")) app_.request_refresh_lists();
        if (saves.empty()) ImGui::TextDisabled("  no saves");
        for (const memcard::SaveInfo& s : saves) {
            ImGui::PushID(s.folder.c_str());
            std::string line = s.folder;
            if (!s.title.empty()) line += "   " + s.title;
            if (s.carry_over) line += "   (Persona 3 carry-over)";
            text("  " + line);
            ImGui::SameLine();
            ImGui::TextDisabled("%u files, %llu bytes", s.files, static_cast<unsigned long long>(s.bytes));
            ImGui::SameLine();
            if (ImGui::SmallButton("Export .psu...")) app_.post_job({CardJob::Kind::Export, slot, s.folder, {}});
            ImGui::SameLine();
            if (ImGui::SmallButton("Delete")) {
                confirm_delete_ = s.folder;
                confirm_slot_ = slot;
                ImGui::OpenPopup("Delete this save?");
            }
            ImGui::PopID();
        }
        ImGui::PopID();
    }
    if (ImGui::BeginPopupModal("Delete this save?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        text(std::format("{} in slot {} will be deleted. This cannot be undone.", confirm_delete_, confirm_slot_ + 1));
        if (ImGui::Button("Delete")) {
            app_.post_job({CardJob::Kind::Delete, confirm_slot_, confirm_delete_, {}});
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Keep it")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::Separator();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    wrapped("Card images are whole 8 MB .ps2 cards (PCSX2 and mymc). Importing one adds its saves to the slot and "
            "replaces saves of the same name; exporting writes every save of the slot.");
    ImGui::PopStyleColor();
}

void Overlay::tab_files() {
    const GameStatus& g = app_.game_status();
    text("Game: Shin Megami Tensei: Persona 3 FES (USA), " + g.serial);
    text("Disc image: " + (g.iso_found ? g.iso_path : std::string("not found")));
    if (g.iso_found)
        text(std::format("Size: {} ({})", format_size(g.iso_size),
                         g.size_matches ? "as expected" : "NOT the supported size"));
    yes_no("Disc image found", g.iso_found);
    yes_no("Disc image has the supported size", g.size_matches);
    yes_no("Executable and disc index extracted", g.extracted);
    yes_no("Recompiled game code built into this program", g.guest_built);
    ImGui::Separator();
    text("Supported disc SHA-256 (Redump 4125):");
    ImGui::TextDisabled("%s", g.expected_sha256.c_str());
    wrapped("The full hash check runs in the installer (Install.cmd, or p3fes --install), which also explains a wrong "
            "region, "
            "a different game or a bad dump in plain words. The ISO is only ever read.");
}

void Overlay::tab_advanced() {
    system::FramePacer& pacer = app_.pacer();
    const auto span = pacer.span();
    const double seconds = span.last_ns > span.first_ns ? static_cast<double>(span.last_ns - span.first_ns) / 1e9 : 0;
    text(std::format("Blanks delivered: {}   hitches: {}   worst lateness: {:.2f} ms", pacer.vblanks(), pacer.hitches(),
                     pacer.max_late_ms()));
    if (seconds > 1.0)
        text(std::format("Measured rate: {:.2f} blanks a second (the display runs at 59.94)",
                         static_cast<double>(span.last_field - span.first_field) / seconds));
    text(std::format("EE time of the last frame: {:.2f} ms   render thread: {:.2f} ms",
                     static_cast<double>(pacer.last().ee_ms), app_.presenter().last_render_ms()));
    text(std::format("Audio: {} frames pulled from the mixer, {} of silence", app_.audio().frames_pulled(),
                     app_.audio().frames_silent()));
    text(std::format("Controller reads by the game: {}", app_.live_pad().reads.load()));
    ImGui::Separator();
    if (ImGui::Button("Capture the next frame (F9)")) app_.captures().request_frame();
    ImGui::SameLine();
    if (ImGui::Button("Capture 5 seconds of performance (F10)")) app_.captures().request_performance();
    text("Captures go to data/local/debug. The game runs while one is taken, so close this window first.");
}

} // namespace p3fes::ui
