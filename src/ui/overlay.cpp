#include "ui/overlay.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <iterator>
#include <numbers>
#include <utility>

#include <SDL3/SDL.h>

#include "imgui.h"
#include "imgui_internal.h"
#include "install/disc.h"
#include "system/console_clock.h"
#include "ui/app.h"
#include "ui/app_icon.h"

namespace p3fes::ui {

namespace {

// Layout in units of the current font's height, so it follows the font and the display's scale.
float em() { return ImGui::GetFontSize(); }
float badge_size() { return std::round(em() * 3.75f); }
float label_width() { return 10.0f * em(); }

const ImVec4 kGood(0.47f, 0.82f, 0.55f, 1.0f), kBad(0.95f, 0.50f, 0.42f, 1.0f), kNotice(0.95f, 0.82f, 0.45f, 1.0f);

ImVec4 mix(const ImVec4& a, const ImVec4& b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

// A tooltip for the item just drawn, wrapped to a readable width.
void tooltip(const char* tip) {
    if (!tip || !ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) || !ImGui::BeginTooltip()) return;
    ImGui::PushTextWrapPos(24.0f * em());
    ImGui::TextUnformatted(tip);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

// A section's heading: semibold text over a rule.
void section(const char* title) {
    ImGui::Dummy(ImVec2(0, em() * 0.2f));
    ImFont* font = heading_font();
    if (font) ImGui::PushFont(font, 0.0f);
    ImGui::SeparatorText(title);
    if (font) ImGui::PopFont();
}

// A form row: the label in the left column (its tooltip, if any, on hover); the next widget follows in the right one,
// at most 22 em wide.
void row(const char* label, const char* tip = nullptr) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    tooltip(tip);
    ImGui::SameLine(label_width());
    ImGui::SetNextItemWidth(std::min(ImGui::GetContentRegionAvail().x, 22.0f * em()));
}

void text(const std::string& s) { ImGui::TextUnformatted(s.c_str()); }
void muted(const std::string& s) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", s.c_str());
    ImGui::PopStyleColor();
}

// A read-only row: the label and its value.
void value_row(const char* label, const std::string& value) {
    row(label);
    text(value);
}

// A row whose value is good or bad, in colour.
void status_row(const char* label, bool ok, const char* good, const char* bad) {
    row(label);
    ImGui::TextColored(ok ? kGood : kBad, "%s", ok ? good : bad);
}

// A short line in the right column, under the rows it is about.
void note(const std::string& s) {
    ImGui::Indent(label_width());
    muted(s);
    ImGui::Unindent(label_width());
}

// An on/off switch, as tall as a frame; `label`, when given, follows it and is part of what is clicked.
bool toggle(const char* id, bool* value, const char* label = nullptr) {
    const ImGuiStyle& style = ImGui::GetStyle();
    const float frame = ImGui::GetFrameHeight();
    const float height = std::round(frame * 0.72f), width = std::round(height * 1.8f);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float label_w = label ? ImGui::CalcTextSize(label).x : 0.0f;
    const ImGuiID key = ImGui::GetID(id);
    const bool pressed =
        ImGui::InvisibleButton(id, ImVec2(width + (label ? style.ItemInnerSpacing.x + label_w : 0.0f), frame),
                               ImGuiButtonFlags_EnableNav);
    if (pressed) *value = !*value;
    const bool hovered = ImGui::IsItemHovered();
    // The knob slides across in a tenth of a second.
    ImGuiStorage* storage = ImGui::GetStateStorage();
    const float target = *value ? 1.0f : 0.0f;
    float t = storage->GetFloat(key, target);
    const float step = ImGui::GetIO().DeltaTime * 10.0f;
    t = t < target ? std::min(target, t + step) : std::max(target, t - step);
    storage->SetFloat(key, t);

    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 a(pos.x, std::round(pos.y + (frame - height) * 0.5f)), b(a.x + width, a.y + height);
    const ImVec4 off = style.Colors[hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg];
    const ImVec4 on = style.Colors[hovered ? ImGuiCol_SliderGrabActive : ImGuiCol_CheckMark];
    draw->AddRectFilled(a, b, ImGui::GetColorU32(mix(off, on, t)), height * 0.5f);
    const float radius = height * 0.5f - std::max(2.0f, std::round(height * 0.14f));
    const ImVec2 knob(a.x + height * 0.5f + t * (width - height), a.y + height * 0.5f);
    draw->AddCircleFilled(knob, radius,
                          ImGui::GetColorU32(mix(style.Colors[ImGuiCol_TextDisabled], style.Colors[ImGuiCol_Text], t)));
    if (label)
        draw->AddText(ImVec2(b.x + style.ItemInnerSpacing.x, pos.y + (frame - ImGui::GetFontSize()) * 0.5f),
                      ImGui::GetColorU32(ImGuiCol_Text), label);
    return pressed;
}

// A drop-down list with a small chevron in place of ImGui's arrow button.
bool combo(const char* id, int& index, const std::vector<std::string>& items, const char* tip = nullptr) {
    bool changed = false;
    const char* preview =
        index >= 0 && index < static_cast<int>(items.size()) ? items[static_cast<size_t>(index)].c_str() : "";
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float width = ImGui::CalcItemWidth(), frame = ImGui::GetFrameHeight();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const bool open = ImGui::BeginCombo(id, preview, ImGuiComboFlags_NoArrowButton);
    if (!open) tooltip(tip);
    const float s = std::round(em() * 0.24f), dy = open ? -s * 0.5f : s * 0.5f;
    const ImVec2 c(std::round(pos.x + width - frame * 0.55f), std::round(pos.y + frame * 0.5f));
    const ImVec2 chevron[3] = {ImVec2(c.x - s, c.y - dy), ImVec2(c.x, c.y + dy), ImVec2(c.x + s, c.y - dy)};
    draw->AddPolyline(chevron, 3, ImGui::GetColorU32(ImGuiCol_TextDisabled), ImDrawFlags_None,
                      std::max(1.5f, em() * 0.09f));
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

// A 0-100 percentage of a 0-1 value.
bool percent_slider(const char* id, float& value, int max) {
    int percent = static_cast<int>(value * 100.0f + 0.5f);
    if (!ImGui::SliderInt(id, &percent, 0, max, "%d%%", ImGuiSliderFlags_AlwaysClamp)) return false;
    value = static_cast<float>(percent) / 100.0f;
    return true;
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

// A button with no frame until it is hovered, in the muted text colour.
bool quiet_button(const char* label) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    const bool pressed = ImGui::Button(label);
    ImGui::PopStyleColor(2);
    return pressed;
}

// Moves the cursor along this line so that buttons with these labels end at `right_edge`.
void align_right(std::initializer_list<const char*> labels, float right_edge) {
    const ImGuiStyle& style = ImGui::GetStyle();
    float width = style.ItemSpacing.x * static_cast<float>(labels.size() - 1);
    for (const char* label : labels) width += ImGui::CalcTextSize(label, nullptr, true).x + style.FramePadding.x * 2;
    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), right_edge - width));
}

// A confirmation opened with ImGui::OpenPopup(title): the message, the action (in the accent colour) and Cancel. True
// in the frame the action is chosen.
bool confirm(const char* title, const std::string& message, const char* action) {
    bool confirmed = false;
    if (ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        text(message);
        ImGui::Dummy(ImVec2(0, em() * 0.3f));
        if (primary_button(action)) {
            confirmed = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    return confirmed;
}

} // namespace

void Overlay::toast(const std::string& message, bool open_cards) {
    std::lock_guard lock(toast_mutex_);
    toast_ = message;
    toast_opens_cards_ = open_cards;
    toast_until_ms_.store(SDL_GetTicks() + 6000);
}

bool Overlay::wants_frames() const {
    const auto now = SDL_GetTicks();
    // Keep one last frame after expiry to clear the notification even when the game's picture is still.
    return restarting() || open_.load() || stop_visible_.load() || now < toast_until_ms_.load() ||
           achievement_until_ms_.load() != 0 || app_.achievements().has_notice();
}

void Overlay::shutdown() {
    SecureZeroMemory(password_, sizeof(password_));
    badges_.clear();
    host_.shutdown();
}

void Overlay::process_event(const SDL_Event& event) { host_.process_event(event); }

void Overlay::render(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11RenderTargetView* target, u32, u32) {
    if (!open_.load() && current_tab_ != -1) {
        SecureZeroMemory(password_, sizeof(password_));
        current_tab_ = -1;
        typing_ = false;
    }
    // The technical overlay is drawn with each composition but asks for none of its own (wants_frames): it never adds
    // frames to the game's.
    const bool stats = app_.settings().display.stats_overlay;
    if (!wants_frames() && !stats) return;
    if (!host_.ready() && !host_.init(app_.window(), device, context)) return;
    host_.set_scale(SDL_GetWindowDisplayScale(app_.window()) * host_.base_scale()); // the window may be on another display
    // App starts and stops SDL text input on the main thread.
    ImGui::GetPlatformIO().Platform_SetImeDataFn = nullptr;
    // The SDL backend normally shows the cursor every frame, even for stats and notifications.
    if (wants_event())
        ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
    else
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    host_.begin_frame();
    // The press that binds a gamepad button reaches ImGui as well (its backend polls the pad) and would choose the same
    // cell again: no gamepad navigation from the wait for it until every button is let go.
    if (app_.rebinding() >= 0 && !app_.rebinding_keyboard()) {
        pad_muted_ = true;
    } else if (pad_muted_) {
        pad_muted_ = false;
        for (int key = ImGuiKey_GamepadStart; key <= ImGuiKey_GamepadR3; ++key)
            pad_muted_ |= ImGui::IsKeyDown(static_cast<ImGuiKey>(key));
    }
    if (pad_muted_)
        ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;
    else
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    if (const auto stage = restart_stage(); stage != RestartStage::None) {
        draw_restart(stage);
        host_.render(target);
        return;
    }
    if (stats) draw_stats();
    if (open_.load()) draw_settings();
    typing_ = ImGui::GetIO().WantTextInput;
    if (stop_visible_.load()) draw_stop();
    draw_toast();
    draw_achievement();
    host_.render(target);
}

// Reserve the same space while a badge loads so the text and scroll position stay put.
void Overlay::draw_badge(const std::string& url, bool priority) {
    const float side = badge_size();
    const ImVec2 size(side, side);
    if (ImGui::IsRectVisible(size)) {
        auto& view = badges_[url];
        if (!view) {
            if (url.empty()) {
                // The preview has no remote artwork. Keep its texture separate from the smaller title bar icon.
                constexpr u32 pixels = 128;
                view = host_.texture(pixels, pixels, app_icon_rgba(pixels));
            } else if (auto image = app_.achievements().take_badge(url, priority)) {
                view = host_.texture(image->width, image->height, image->rgba);
            }
        }
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 at = ImGui::GetCursorScreenPos(), end(at.x + side, at.y + side);
        const float radius = std::round(side * 0.08f);
        if (view) {
            draw->AddImageRounded(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(view.Get())), at, end,
                                  ImVec2(0, 0), ImVec2(1, 1), ImGui::GetColorU32(IM_COL32_WHITE), radius);
        } else {
            draw->AddRectFilled(at, end, ImGui::GetColorU32(ImGuiCol_FrameBg), radius);
            const ImVec2 center(at.x + side * 0.5f, at.y + side * 0.5f);
            for (int i = 0; i < 10; ++i) {
                const float angle = i * (std::numbers::pi_v<float> / 5.0f);
                const float r = side * (i % 2 ? 0.12f : 0.25f);
                draw->PathLineTo(ImVec2(center.x + std::sin(angle) * r, center.y - std::cos(angle) * r));
            }
            draw->PathStroke(ImGui::GetColorU32(ImGuiCol_TextDisabled), 1.5f, ImDrawFlags_Closed);
        }
        draw->AddRect(at, end, ImGui::GetColorU32(ImGuiCol_Border), radius);
    }
    ImGui::Dummy(size);
    ImGui::SameLine(0, 0.75f * em());
}

void Overlay::draw_achievement() {
    constexpr u64 duration_ms = 5500, fade_ms = 300;
    const u64 now = SDL_GetTicks();
    u64 until = achievement_until_ms_.load();
    if (now >= until) {
        if (std::exchange(preview_achievement_, false)) {
            notice_ = {"Achievement unlocked  |  0 points", "Sound Check",
                       "This is a preview. Your progress is unchanged.", {}, true};
        } else if (!app_.achievements().next_notice(notice_)) {
            if (until) achievement_until_ms_ = 0;
            return;
        }
        until = now + duration_ms;
        achievement_until_ms_ = until;
        if (notice_.unlock) app_.audio().play_unlock_sound();
    }
    const u64 remaining = until - now;
    const float t = static_cast<float>(std::min({remaining, duration_ms - remaining, fade_ms})) / fade_ms;
    const float alpha = ImGui::GetStyle().Alpha * t * t * (3.0f - 2.0f * t);
    const auto display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(display.x - em(), em()), ImGuiCond_Always, ImVec2(1, 0));
    const float width = 23.0f * em() + (notice_.unlock ? badge_size() + 0.75f * em() : 0.0f);
    ImGui::SetNextWindowSize(ImVec2(std::min(width, display.x * 0.9f), 0));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::SetNextWindowBgAlpha(0.96f * alpha);
    ImGui::PushStyleColor(ImGuiCol_Border, ImGui::GetStyleColorVec4(ImGuiCol_CheckMark));
    ImGui::Begin("##achievement", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings);
    // Keep the notification above Settings without taking keyboard or controller focus.
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    if (notice_.unlock) draw_badge(notice_.badge_url, true);
    ImGui::BeginGroup();
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(kNotice, "%s", notice_.heading.c_str());
    ImGui::PopTextWrapPos();
    ImFont* font = heading_font();
    if (font) ImGui::PushFont(font, 0.0f);
    ImGui::TextWrapped("%s", notice_.title.c_str());
    if (font) ImGui::PopFont();
    muted(notice_.detail);
    ImGui::EndGroup();
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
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

// Use host time for the spinner. The guest clock stops and resets during this screen.
void Overlay::draw_restart(RestartStage stage) {
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    const ImVec2 center(std::floor(size.x * 0.5f), std::floor(size.y * 0.5f - em()));
    const float radius = std::round(em() * 1.7f);
    const float thickness = std::max(2.0f, std::round(em() * 0.15f));
    const ImU32 top = IM_COL32(25, 27, 40, 255), bottom = IM_COL32(13, 14, 20, 255);
    draw->AddRectFilledMultiColor(ImVec2(0, 0), size, top, top, bottom, bottom);
    draw->AddCircle(center, radius, IM_COL32(55, 59, 81, 255), 0, thickness);
    const float angle = float(std::fmod(ImGui::GetTime(), 1.0)) * 2.0f * std::numbers::pi_v<float>;
    draw->PathArcTo(center, radius, angle, angle + 1.5f);
    draw->PathStroke(ImGui::GetColorU32(ImGuiCol_CheckMark), thickness);

    const float side = std::round(em() * 2.5f);
    const float scale = ImGui::GetIO().DisplayFramebufferScale.x;
    if (auto* icon = host_.icon(static_cast<u32>(std::round(side * scale)))) {
        const ImVec2 at(std::floor(center.x - side / 2), std::floor(center.y - side / 2));
        draw->AddImage(reinterpret_cast<ImTextureID>(icon), at, ImVec2(at.x + side, at.y + side));
    }
    const auto centered = [&](float y, ImGuiCol color, const char* label) {
        const float x = std::floor(center.x - ImGui::CalcTextSize(label).x * 0.5f);
        draw->AddText(ImVec2(x, y), ImGui::GetColorU32(color), label);
    };
    const float y = center.y + radius + em() * 0.85f;
    ImGui::PushFont(heading_font(), ImGui::GetStyle().FontSizeBase * 1.2f);
    centered(y, ImGuiCol_Text, "Restarting game");
    ImGui::PopFont();
    if (stage == RestartStage::LoadingMods)
        centered(y + em() * 1.6f, ImGuiCol_TextDisabled, "Loading mods");
    if (stage == RestartStage::BuildingMods)
        centered(y + em() * 1.6f, ImGuiCol_TextDisabled,
                 std::format("Building mods | {}%", build_percent_.load()).c_str());
}

void Overlay::draw_stop() {
    const StopInfo& stop = app_.stop_info();
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(io.DisplaySize.x * 0.9f, 40.0f * em()), 0));
    ImGui::SetNextWindowBgAlpha(0.97f);
    ImGui::Begin("The game stopped", nullptr,
                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
    muted("The game reached something this build does not support yet.");
    ImGui::Dummy(ImVec2(0, em() * 0.2f));
    ImFont* heading = heading_font();
    if (heading) ImGui::PushFont(heading, 0.0f);
    ImGui::TextWrapped("%s", stop.reason.c_str());
    if (heading) ImGui::PopFont();
    if (!stop.text.empty()) muted(stop.text);
    if (!stop.function.empty()) muted(stop.function);
    ImGui::Dummy(ImVec2(0, em() * 0.4f));
    if (primary_button("Quit")) app_.request_quit();
    ImGui::SameLine();
    if (ImGui::Button("Restart")) app_.request_restart();
    ImGui::SameLine();
    if (ImGui::Button("Copy details"))
        SDL_SetClipboardText((stop.reason + "\n" + stop.text + "\n" + stop.function).c_str());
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
    // Leave room for the full tab bar while keeping the window inside the game view.
    ImGui::SetNextWindowSize(
        ImVec2(std::min(io.DisplaySize.x * 0.96f, 60.0f * em()), std::min(io.DisplaySize.y * 0.94f, 40.0f * em())));
    bool open = true;
    const Settings before = app_.settings();
    // The title bar is half an em taller than a frame each way, for the icon; its contents are drawn by title_bar().
    const ImVec2 padding = ImGui::GetStyle().FramePadding;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padding.x, em() * 0.5f));
    ImGui::Begin("###settings", &open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    title_bar(em() * 2.0f, "Settings");

    // Each tab, and the section of the settings its Restore defaults puts back (App::restore_defaults; 0 for none).
    struct Tab {
        const char* name;
        int defaults;
        void (Overlay::*body)();
        ImGuiTabItemFlags flags = 0;
    };
    static constexpr Tab kTabs[] = {
        {"Game files", 0, &Overlay::tab_files},
        {"Display", 1, &Overlay::tab_display},
        {"System", 2, &Overlay::tab_system},
        {"Enhancements", 3, &Overlay::tab_enhancements},
        {"Audio", 4, &Overlay::tab_audio},
        {"Controls", 5, &Overlay::tab_controls},
        {"Memory cards", 0, &Overlay::tab_cards},
        {"Achievements", 0, &Overlay::tab_achievements, ImGuiTabItemFlags_Trailing},
        {"Mods", 6, &Overlay::tab_mods, ImGuiTabItemFlags_Trailing},
        {"Advanced", 0, &Overlay::tab_advanced, ImGuiTabItemFlags_Trailing}};

    // The tabs' contents scroll in a region of their own above the footer, which stays at the bottom.
    const float footer = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 2 + 1;
    if (ImGui::BeginTabBar("sections", ImGuiTabBarFlags_FittingPolicyScroll | ImGuiTabBarFlags_TabListPopupButton)) {
        const int selected = selected_tab_.exchange(-1);
        bool open_cards = false;
        if (current_tab_ == -1) {
            std::lock_guard lock(toast_mutex_);
            if (toast_opens_cards_ && SDL_GetTicks() < toast_until_ms_.load()) {
                open_cards = true;
                toast_until_ms_.store(0);
            }
        }
        for (int i = 0; i < static_cast<int>(std::size(kTabs)); ++i) {
            const bool select = open_cards ? kTabs[i].body == &Overlay::tab_cards : selected == i;
            const auto flags = kTabs[i].flags | (select ? ImGuiTabItemFlags_SetSelected : 0);
            if (!ImGui::BeginTabItem(kTabs[i].name, nullptr, flags)) continue;
            if (i != current_tab_) {
                SecureZeroMemory(password_, sizeof(password_));
                app_.cancel_rebind(); // its prompt is on the Controls tab
                current_tab_ = i;
                if (kTabs[i].body == &Overlay::tab_cards) app_.request_refresh_lists();
            }
            ImGui::BeginChild("content", ImVec2(0, -footer), ImGuiChildFlags_None, ImGuiWindowFlags_None);
            ImGui::Dummy(ImVec2(0, em() * 0.1f));
            (this->*kTabs[i].body)();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    ImGui::Separator();
    const float right_edge = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    if (ImGui::Button("Restore defaults")) ImGui::OpenPopup("Restore defaults");
    if (ImGui::BeginPopupModal("Restore defaults", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        const Tab* tab = current_tab_ >= 0 ? &kTabs[current_tab_] : nullptr;
        if (tab && tab->defaults) text(std::format("Restore the {} settings, or every setting, to their defaults?", tab->name));
        else text("Restore every setting to its default, including the controls?");
        ImGui::Dummy(ImVec2(0, em() * 0.3f));
        if (tab && tab->defaults) {
            if (primary_button(std::format("Restore {}", tab->name).c_str())) {
                app_.restore_defaults(tab->defaults);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
        }
        if (tab && tab->defaults ? ImGui::Button("Restore all") : primary_button("Restore all")) {
            app_.restore_defaults(0);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    align_right({"Resume", "Restart", "Quit"}, right_edge);
    if (primary_button("Resume")) open = false;
    tooltip("F1");
    ImGui::SameLine();
    if (ImGui::Button("Restart")) ImGui::OpenPopup("Restart the game?");
    if (confirm("Restart the game?", "Progress since your last save will be lost.", "Restart")) app_.request_restart();
    ImGui::SameLine();
    if (ImGui::Button("Quit")) ImGui::OpenPopup("Quit the game?");
    if (confirm("Quit the game?", "Progress since your last save will be lost.", "Quit")) app_.request_quit();
    ImGui::End();
    if (!(before == app_.settings())) app_.settings_changed();
    if (!open) app_.set_overlay_open(false);
}

void Overlay::tab_mods() {
    const auto& packages = app_.packages();
    const auto& active = app_.active_mods();
    auto& selected = app_.settings().mods;
    const auto mod_name = [](const mods::Package& package, bool selectable) {
        const auto& label = package.folder == "." ? package.name : package.folder;
        bool clicked = false;
        if (selectable) clicked = ImGui::Selectable(label.c_str());
        else ImGui::TextWrapped("%s", label.c_str());
        if (label != package.name) tooltip(package.name.c_str());
        return clicked;
    };
    if (ImGui::Button("Open mods folder")) app_.request_mod_folder();
    tooltip("Add ZIPs or mod folders here, then refresh.");
    ImGui::SameLine();
    if (ImGui::Button("Refresh")) app_.request_refresh_lists();
    if (!selected.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("Disable all")) selected.clear();
    }
    if (selected != active.packages) ImGui::TextColored(kNotice, "Restart to apply changes");
    if (!selected.empty()) {
        section("Priority");
        // The loader applies the highest-priority mod last. Show it first.
        for (size_t i = selected.size(); i-- > 0;) {
            const auto& id = selected[i];
            const auto pkg = std::ranges::find(packages, id, &mods::Package::folder);
            ImGui::PushID(id.c_str());
            bool enabled = true;
            ImGui::Checkbox("##on", &enabled);
            auto arrow = [](const char* label, ImGuiDir dir, bool disabled) {
                ImGui::SameLine();
                ImGui::BeginDisabled(disabled);
                const bool pressed = ImGui::ArrowButton(label, dir);
                ImGui::EndDisabled();
                tooltip(dir == ImGuiDir_Up ? "Higher priority" : "Lower priority");
                return pressed;
            };
            const bool up = arrow("up", ImGuiDir_Up, i + 1 == selected.size());
            const bool down = arrow("down", ImGuiDir_Down, i == 0);
            ImGui::SameLine();
            if (pkg == packages.end()) ImGui::TextColored(kBad, "Missing | %s", id.c_str());
            else mod_name(*pkg, false);
            ImGui::PopID();
            if (!enabled) {
                selected.erase(selected.begin() + i);
                break;
            }
            if (up || down) {
                std::swap(selected[i], selected[up ? i + 1 : i - 1]);
                break;
            }
        }
    }
    if (packages.empty() && selected.empty()) muted("No mods found.");
    bool first = true;
    for (const auto& pkg : packages) {
        if (std::ranges::find(selected, pkg.folder) != selected.end()) continue;
        if (first) section("Available");
        first = false;
        ImGui::PushID(pkg.folder.c_str());
        bool enabled = false;
        if (ImGui::Checkbox("##on", &enabled)) selected.push_back(pkg.folder);
        ImGui::SameLine();
        if (mod_name(pkg, true) && !enabled) selected.push_back(pkg.folder);
        ImGui::PopID();
    }
    if (active.conflicts || !active.warnings.empty()) {
        section("Current session");
        if (active.conflicts)
            ImGui::TextColored(kNotice, "%u conflict%s", active.conflicts, active.conflicts == 1 ? "" : "s");
        for (const auto& message : active.warnings) ImGui::TextWrapped("%s", message.c_str());
    }
}

void Overlay::tab_achievements() {
    using Phase = Achievements::Phase;
    auto& client = app_.achievements();
    const auto status = client.status();
    section("RetroAchievements");
    if (!status.message.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, kBad);
        ImGui::TextWrapped("%s", status.message.c_str());
        ImGui::PopStyleColor();
    }
    if (status.phase == Phase::SignedOut) {
        muted("Sign in to earn achievements in casual mode. RetroAchievements will receive your game activity.");
        row("Username");
        ImGui::InputText("##username", username_, sizeof(username_));
        row("Password");
        const bool submit = ImGui::InputText("##password", password_, sizeof(password_),
            ImGuiInputTextFlags_Password | ImGuiInputTextFlags_NoUndoRedo | ImGuiInputTextFlags_EnterReturnsTrue);
        row("Remember me");
        toggle("##remember", &remember_);
        if (remember_) note("Windows protects the saved login token. Sign out to remove it.");
        const bool valid = username_[0] && password_[0];
        ImGui::Indent(label_width());
        ImGui::BeginDisabled(!valid);
        if ((primary_button("Sign in") || submit) && valid) {
            client.sign_in(username_, password_, remember_);
            SecureZeroMemory(password_, sizeof(password_));
        }
        ImGui::EndDisabled();
        ImGui::Unindent(label_width());
        return;
    }
    if (status.phase == Phase::SigningIn || status.phase == Phase::SigningOut) {
        muted(status.phase == Phase::SigningIn ? "Signing in..." : "Signing out...");
        return;
    }
    if (!status.player.empty()) value_row("Account", status.player + "  |  Casual");
    if (status.phase == Phase::Loading) {
        muted("Identifying the disc and loading your achievements...");
        return;
    }
    if (status.phase == Phase::LoadFailed || status.phase == Phase::SavedLoginFailed) {
        if (primary_button("Try again")) client.retry();
        ImGui::SameLine();
    }
    if (ImGui::Button(status.phase == Phase::SavedLoginFailed ? "Forget login" : "Sign out")) {
        client.sign_out();
        badges_.clear();
        username_[0] = '\0';
        remember_ = false;
        achievement_until_ms_ = 0;
        return;
    }
    if (!status.game) return;
    const auto& game = *status.game;
    section(game.title.c_str());
    if (game.entries.empty()) {
        muted("No achievements are available.");
        return;
    }
    const auto progress = std::format("{} of {} earned     {} of {} points", game.earned, game.entries.size(),
                                      game.points, game.total_points);
    ImGui::ProgressBar(static_cast<float>(game.earned) / static_cast<float>(game.entries.size()),
                       ImVec2(-1, 0), progress.c_str());
    toggle("##show_earned", &show_earned_, "Show earned achievements");
    for (const auto& entry : game.entries) {
        if (entry.earned && !show_earned_) continue;
        ImGui::Separator();
        draw_badge(entry.badge_url, false);
        ImGui::BeginGroup();
        ImGui::TextColored(entry.earned ? kGood : entry.unsupported ? kBad : kNotice, "%s  |  %u points",
                           entry.earned ? "Earned" : entry.unsupported ? "Unavailable" : "Locked", entry.points);
        ImGui::TextWrapped("%s", entry.title.c_str());
        muted(entry.description);
        ImGui::EndGroup();
    }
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
    row("VSync", "Prevents tearing. Limits the frame rate to the display's refresh rate.");
    toggle("##vsync", &d.vsync);

    section("Discord");
    const char* presence_tip = "Show the game and elapsed play time on Discord.";
    row("Rich Presence", presence_tip);
    toggle("##discord", &d.discord_rich_presence);
    tooltip(presence_tip);
    if (d.discord_rich_presence) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", app_.discord_connected() ? "Connected" : "Waiting for Discord");
    }
}

void Overlay::tab_system() {
    SystemSettings& s = app_.settings().system;
    section("Clock");
    row("Time zone");
    // Typing an offset starts from this computer's.
    if (toggle("##tz", &s.time_zone_from_host, "Use this computer's") && !s.time_zone_from_host)
        s.time_zone_minutes = host_time_zone_minutes();
    row("UTC offset");
    ImGui::BeginDisabled(s.time_zone_from_host);
    int minutes = time_zone_minutes(s);
    const std::string shown = utc_offset(minutes);
    if (ImGui::SliderInt("##offset", &minutes, -12 * 60, 14 * 60, shown.c_str(),
                         ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput) &&
        !s.time_zone_from_host)
        s.time_zone_minutes = static_cast<int>(std::lround(minutes / 15.0)) * 15;
    ImGui::EndDisabled();
    int format = static_cast<int>(s.date_format);
    row("Date format");
    if (combo("##date", format, {"Year/Month/Day", "Month/Day/Year", "Day/Month/Year"}))
        s.date_format = static_cast<DateFormat>(format);
    row("24-hour clock");
    toggle("##24h", &s.clock_24h);
    const system::DateTime now = system::date_time_from_unix(system::host_unix_seconds(), time_zone_minutes(s));
    const std::string date =
        s.date_format == DateFormat::YearMonthDay   ? std::format("{:04}/{:02}/{:02}", now.year, now.month, now.day)
        : s.date_format == DateFormat::MonthDayYear ? std::format("{:02}/{:02}/{:04}", now.month, now.day, now.year)
                                                    : std::format("{:02}/{:02}/{:04}", now.day, now.month, now.year);
    const int hour12 = now.hour % 12 == 0 ? 12 : now.hour % 12;
    const std::string clock = s.clock_24h ? std::format("{:02}:{:02}", now.hour, now.minute)
                                          : std::format("{}:{:02} {}", hour12, now.minute, now.hour < 12 ? "AM" : "PM");
    value_row("Preview", date + "   " + clock);
    // The console's configuration is read when the game starts (K-CONFIG).
    note("Takes effect when the game restarts.");
}

void Overlay::tab_enhancements() {
    EnhancementSettings& e = app_.settings().enhancements;
    ImGui::Dummy(ImVec2(0, em() * 0.2f));
    row("Original", "Turn off all enhancements and keep your settings for later.");
    toggle("##original", &e.original, "Every enhancement off");
    ImGui::Dummy(ImVec2(0, em() * 0.1f));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, em() * 0.1f));
    ImGui::BeginDisabled(e.original);
    const char* opening_tip = "On launch or restart, go straight to the title screen after the memory card check.";
    row("Skip opening", opening_tip);
    toggle("##skip_opening", &e.skip_opening);
    tooltip(opening_tip);

    const u32 monitor = app_.monitor_millihz();
    std::vector<std::string> rates;
    int selected = 0;
    for (int hz : kFrameRates) {
        if (hz == e.frame_rate) selected = static_cast<int>(rates.size());
        if (hz == 0) rates.emplace_back("Original (29.97 fps)");
        else if (hz == kMonitorRate)
            rates.push_back(monitor ? std::format("Match monitor ({:.2f} Hz)", monitor / 1000.0)
                                    : std::string("Match monitor (unknown)"));
        else rates.push_back(std::format("{} fps", hz));
    }
    const char* frame_rate_tip = "Motion and drawing run at this rate; game timers and movies keep their original speed. "
                                 "VSync limits it to the display's refresh rate. F3 shows the measured rate.";
    row("Frame rate", frame_rate_tip);
    if (combo("##frame_rate", selected, rates, frame_rate_tip)) e.frame_rate = kFrameRates[selected];

    // The sizes are of the game's 640 x 448 display buffer (R-PRESENT).
    std::vector<std::string> scales;
    for (int s = 1; s <= 8; ++s)
        scales.push_back(s == 1 ? std::string("1x native (640 x 448)") : std::format("{}x ({} x {})", s, 640 * s, 448 * s));
    int index = std::clamp(e.resolution_scale, 1, 8) - 1;
    const char* scale_tip = "Draws 2D and 3D at a multiple of the native resolution. 3x suits a 1080p screen and 5x a 4K "
                            "one; textures stay as they are on the disc.";
    row("Resolution", scale_tip);
    if (combo("##scale", index, scales, scale_tip)) e.resolution_scale = index + 1;

    const char* wide_tip = "Widens the 3D view to 16:9. Corner HUD panels move to the edges; text boxes and menus stay "
                           "centred, and movies keep 4:3.";
    row("Widescreen", wide_tip);
    toggle("##widescreen", &e.widescreen);
    tooltip(wide_tip);

    const auto level = [](const char* label, const char* id, auto& value, const auto& levels, const char* tip) {
        std::vector<std::string> names;
        int selected = 0;
        for (int n : levels) {
            if (n == value) selected = static_cast<int>(names.size());
            names.push_back(n == 1 ? "Off" : std::format("{}x", n));
        }
        row(label, tip);
        if (combo(id, selected, names, tip)) value = levels[selected];
    };
    level("Anisotropic filtering", "##anisotropy", e.filters.anisotropy, render::kAnisotropy,
          "Keeps textures sharp when viewed at an angle, especially on floors and walls.");
    section("Anti-aliasing");
    level("MSAA", "##msaa", e.filters.msaa, render::kMsaa,
          "Smooths the edges of 3D models. Higher levels use more graphics memory, especially at high resolutions.");
    const char* fxaa_tip = "Smooths edges across the finished picture. Can soften text and fine details.";
    row("FXAA", fxaa_tip);
    toggle("##fxaa", &e.filters.fxaa);
    tooltip(fxaa_tip);
    ImGui::EndDisabled();
}

void Overlay::tab_audio() {
    AudioSettings& a = app_.settings().audio;
    section("Output");
    row("Volume");
    percent_slider("##volume", a.volume, 100);
    row("Mute on focus loss");
    toggle("##mute_on_focus_loss", &a.mute_on_focus_loss);
    std::vector<std::string> names{"System default"};
    for (const std::string& n : app_.audio_devices()) names.push_back(n);
    int index = 0;
    for (size_t i = 0; i < app_.audio_devices().size(); ++i)
        if (app_.audio_devices()[i] == a.device) index = static_cast<int>(i) + 1;
    row("Device");
    if (combo("##device", index, names)) a.device = index == 0 ? std::string() : names[static_cast<size_t>(index)];
    if (!app_.audio().is_open()) {
        ImGui::Indent(label_width());
        ImGui::TextColored(kBad, "No audio device: the game is silent.");
        ImGui::Unindent(label_width());
    }
}

void Overlay::tab_controls() {
    ControlSettings& c = app_.settings().controls;
    const bool ps = c.playstation_labels;
    section("Gamepad");
    row("Connected");
    if (app_.input().gamepad_connected()) text(app_.input().gamepad_name());
    else ImGui::TextDisabled("None");
    int labels = ps ? 0 : 1;
    row("Button names");
    if (combo("##names", labels, {"PlayStation (Cross, Circle)", "Positions (South, East)"}))
        c.playstation_labels = labels == 0;
    row("Rumble");
    percent_slider("##rumble", c.rumble, 100);
    row("Stick dead zone");
    percent_slider("##dead", c.dead_zone, 60);

    section("Buttons");
    const int active = app_.rebinding();
    if (active >= 0) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(kNotice, "Press a %s for %s", app_.rebinding_keyboard() ? "key" : "gamepad button or trigger",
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
            const char* key_name = b.key ? SDL_GetScancodeName(static_cast<SDL_Scancode>(b.key)) : "";
            const std::string key_label =
                (key_active ? std::string("Press a key...") : std::string(key_name && *key_name ? key_name : "-")) + "###key";
            if (ImGui::Button(key_label.c_str(), ImVec2(-FLT_MIN, 0))) app_.begin_rebind(control, true);
            ImGui::TableNextColumn();
            if (i < input::kButtonCount) {
                const bool pad_active = active == static_cast<int>(i) && !app_.rebinding_keyboard();
                const std::string pad_name = b.button >= 0         ? std::string(input::button_name(b.button, ps))
                                             : b.trigger_axis >= 0 ? std::string(input::axis_name(b.trigger_axis))
                                                                   : std::string("-");
                if (ImGui::Button(pad_active ? "Press a button...###pad" : (pad_name + "###pad").c_str(),
                                  ImVec2(-FLT_MIN, 0)))
                    app_.begin_rebind(control, false);
            } else {
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("Stick");
            }
            ImGui::TableNextColumn();
            if (quiet_button("Clear")) {
                input::clear_key(c.bindings, control);
                if (i < input::kButtonCount) input::clear_button(c.bindings, control);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

void Overlay::tab_cards() {
    if (!app_.card_message().empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, kNotice);
        ImGui::TextWrapped("%s", app_.card_message().c_str());
        ImGui::PopStyleColor();
    }
    section("Persona 3 transfer");
    const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Original US saves for The Journey (slot 1)");
    ImGui::SameLine();
    align_right({"Import file...", "Import folder..."}, right);
    if (ImGui::Button("Import file...")) app_.post_job({CardJob::Kind::ImportPersona3, 0, {}, {}});
    tooltip("Choose a .psu save or an 8 MB .ps2 card. Select All files to pick a loose BASLUS-21569Save file. "
            "Only original Persona 3 saves will be copied.");
    ImGui::SameLine();
    if (ImGui::Button("Import folder...")) app_.post_job({CardJob::Kind::ImportPersona3Folder, 0, {}, {}});
    tooltip("Choose a BASLUS-21569Save folder or the memory card folder containing it.");

    // Opened from inside a slot's and a save's IDs, shown outside them.
    const ImGuiID delete_popup = ImGui::GetID("Delete this save?");
    for (int slot = 0; slot < static_cast<int>(memcard::kSlots); ++slot) {
        ImGui::PushID(slot);
        const auto& saves = app_.saves(slot);
        u64 used = 0;
        for (const auto& s : saves) used += s.clusters;
        section(std::format("Slot {}", slot + 1).c_str());
        const float right_edge = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", std::format("{} save{}, {} of {} KB used", saves.size(), saves.size() == 1 ? "" : "s",
                                              used, memcard::kAllocatableClusters).c_str());
        ImGui::SameLine();
        align_right({"Import save...", "Import card...", "Export card..."}, right_edge);
        if (ImGui::Button("Import save...")) app_.post_job({CardJob::Kind::Import, slot, {}, {}});
        tooltip("A .psu save (uLaunchELF, mymc).");
        ImGui::SameLine();
        if (ImGui::Button("Import card...")) app_.post_job({CardJob::Kind::ImportImage, slot, {}, {}});
        tooltip("Adds all saves from an 8 MB .ps2 card (PCSX2, mymc). Asks before replacing saves.");
        ImGui::SameLine();
        if (ImGui::Button("Export card...")) app_.post_job({CardJob::Kind::ExportImage, slot, {}, {}});
        tooltip("Writes every save in this slot as an 8 MB .ps2 card.");
        if (saves.empty()) {
            ImGui::TextDisabled("No saves");
        } else if (ImGui::BeginTable("saves", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp |
                                                     ImGuiTableFlags_BordersInnerH)) {
            ImGui::TableSetupColumn("Save");
            ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed);
            for (const memcard::SaveInfo& s : saves) {
                ImGui::PushID(s.folder.c_str());
                const std::string& name = s.title.empty() ? s.folder : s.title;
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                text(name);
                tooltip(s.folder.c_str());
                if (s.carry_over) {
                    ImGui::SameLine();
                    ImGui::TextColored(kNotice, "Persona 3");
                    tooltip("FES reads this save for its carry-over.");
                }
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("%llu KB", static_cast<unsigned long long>(s.clusters));
                ImGui::TableNextColumn();
                if (ImGui::Button("Export...")) app_.post_job({CardJob::Kind::Export, slot, s.folder, {}});
                tooltip("Saves it as a .psu file.");
                ImGui::SameLine();
                if (quiet_button("Delete")) {
                    confirm_delete_ = s.folder;
                    confirm_name_ = name;
                    confirm_slot_ = slot;
                    ImGui::OpenPopup(delete_popup);
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::PopID();
    }
    if (app_.take_card_question()) ImGui::OpenPopup("Replace saves?");
    if (confirm("Replace saves?", app_.card_question().text, "Replace")) app_.post_job(app_.card_question().job);
    if (confirm("Delete this save?",
                std::format("{} will be deleted from slot {}. This cannot be undone.", confirm_name_, confirm_slot_ + 1),
                "Delete"))
        app_.post_job({CardJob::Kind::Delete, confirm_slot_, confirm_delete_, {}});
}

void Overlay::tab_files() {
    const GameStatus& g = app_.game_status();
    section("Game");
    value_row("Title", "Shin Megami Tensei: Persona 3 FES (USA)");
    value_row("Serial", g.serial);
    section("Disc image");
    row("File");
    if (g.iso_found) ImGui::TextWrapped("%s", g.iso_path.c_str());
    else ImGui::TextColored(kBad, "Not found");
    if (g.iso_found) {
        row("Size");
        text(format_size(g.iso_size));
        ImGui::SameLine();
        ImGui::TextColored(g.size_matches ? kGood : kBad, "%s", g.size_matches ? "Supported" : "Not the supported size");
    }
    section("Installation");
    status_row("Game data", g.extracted, "Extracted", "Missing");
    status_row("Game code", g.guest_built, "Built in", "Missing");
}

void Overlay::tab_advanced() {
    section("Overlay");
    row("Stats overlay", "Frame rate and frame times, the time each part of a frame takes, and what the renderer drew.");
    toggle("##stats", &app_.settings().display.stats_overlay);
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("F3");
    ImGui::BeginDisabled(achievement_until_ms_.load() != 0 || app_.achievements().has_notice());
    if (ImGui::Button("Preview achievement notification")) preview_achievement_ = true;
    ImGui::EndDisabled();
    tooltip("Shows a sample badge and plays the unlock sound without changing your progress.");

    section("Captures");
    if (ImGui::Button("Capture frame (F9)")) app_.captures().request_frame();
    ImGui::SameLine();
    if (ImGui::Button("Capture performance (F10)")) app_.captures().request_performance();
    tooltip("Records 5 seconds.");

    system::FramePacer& pacer = app_.pacer();
    const auto span = pacer.span();
    const double seconds = span.last_ns > span.first_ns ? static_cast<double>(span.last_ns - span.first_ns) / 1e9 : 0;
    section("Diagnostics");
    value_row("Vertical blanks", std::format("{}", pacer.vblanks()));
    if (seconds > 1.0)
        value_row("Blank rate", std::format("{:.2f} a second", static_cast<double>(span.last_field - span.first_field) / seconds));
    value_row("Hitches", std::format("{} (worst {:.2f} ms late)", pacer.hitches(), pacer.max_late_ms()));
    value_row("Last frame", std::format("EE {:.2f} ms, render {:.2f} ms", static_cast<double>(pacer.last().ee_ms),
                                        app_.presenter().last_render_ms()));
    value_row("Audio", std::format("{} frames mixed, {} silent", app_.audio().frames_pulled(), app_.audio().frames_silent()));
    value_row("Pad", std::format("{}, {} reads", app_.live_pad().mode.load() == 0x73 ? "Analog" : "Digital",
                                 app_.live_pad().reads.load()));
}

} // namespace p3fes::ui
