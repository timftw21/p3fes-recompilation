#pragma once
// The player's settings (DESIGN.txt section 11), kept in data/user/settings.json. Pure code: no SDL. A missing
// file gives the defaults; a value out of range is clamped; unknown keys are ignored so that an older build reads a
// newer file.

#include <array>
#include <string>
#include <vector>

#include "common/file.h"
#include "render/filters.h"
#include "ui/input_map.h"

namespace p3fes::ui {

enum class WindowMode : u8 { Windowed, Borderless, Fullscreen };
enum class DateFormat : u8 { YearMonthDay, MonthDayYear, DayMonthYear };
enum class AntiAliasing : u8 { Off, Fxaa, Msaa4x, Msaa8x };

struct DisplaySettings {
    WindowMode mode = WindowMode::Windowed;
    int monitor = 0; // the index SDL lists the displays in
    bool vsync = true;
    bool stats_overlay = false; // the technical overlay over the game (F3)
    bool discord_rich_presence = false;
    int window_width = 1280, window_height = 960; // the windowed size
    bool operator==(const DisplaySettings&) const = default;
};

struct SystemSettings {
    bool time_zone_from_host = true; // the host's current time zone, else time_zone_minutes east of UTC
    int time_zone_minutes = 0;
    DateFormat date_format = DateFormat::YearMonthDay;
    bool clock_24h = true;
    bool operator==(const SystemSettings&) const = default;
};

// Zero keeps the disc cadence. Save the monitor choice itself, so moving the window follows the new display.
inline constexpr int kMonitorRate = -1;
inline constexpr std::array kFrameRates{0, kMonitorRate, 40, 50, 60, 72, 75, 90, 100, 120, 144, 165, 180, 200, 240, 360};

// DESIGN.txt section 12: each enhancement is off by default and the Original switch turns all of them off at once
// (their own values are kept for when it is turned off again).
struct EnhancementSettings {
    bool original = true;     // the one switch that turns every enhancement off
    bool skip_opening = false;
    int resolution_scale = 1; // the internal resolution scale, 1 to 8 (knowledge/render_rules.md R-SCALE); 1 is the reference
    bool widescreen = false;  // 16:9 (render_rules.md R-WIDE, graphics_bindings.md G-WIDE); 4:3 is the reference
    int frame_rate = 0;
    u16 anisotropy = 1;
    AntiAliasing anti_aliasing = AntiAliasing::Off;
    render::Filters filters() const {
        render::Filters result{.anisotropy = anisotropy};
        switch (anti_aliasing) {
        case AntiAliasing::Off: break;
        case AntiAliasing::Fxaa: result.fxaa = true; break;
        case AntiAliasing::Msaa4x: result.msaa = 4; break;
        case AntiAliasing::Msaa8x: result.msaa = 8; break;
        }
        return result;
    }
    bool operator==(const EnhancementSettings&) const = default;
};

inline bool effective_skip_opening(const EnhancementSettings& e) { return !e.original && e.skip_opening; }
// The internal resolution scale the renderer draws at: 1 while the Original switch is on.
inline int effective_resolution_scale(const EnhancementSettings& e) { return e.original ? 1 : e.resolution_scale; }
// Whether the game is drawn at 16:9: never while the Original switch is on.
inline bool effective_widescreen(const EnhancementSettings& e) { return !e.original && e.widescreen; }
inline render::Filters effective_filters(const EnhancementSettings& e) { return e.original ? render::Filters{} : e.filters(); }

struct AudioSettings {
    float volume = 0.8f;
    std::string device; // an output device's name; empty: the system default
    bool mute_on_focus_loss = false;
    bool operator==(const AudioSettings&) const = default;
};

struct ControlSettings {
    bool playstation_labels = true;
    float rumble = 1.0f; // strength 0 to 1
    float dead_zone = 0.2f;
    input::Bindings bindings = input::default_bindings();
    bool operator==(const ControlSettings&) const = default;
};

struct Settings {
    DisplaySettings display;
    SystemSettings system;
    EnhancementSettings enhancements;
    AudioSettings audio;
    ControlSettings controls;
    std::vector<std::string> mods; // enabled folders and ZIP filenames, lowest priority first
    bool operator==(const Settings&) const = default;
};

inline constexpr int kSettingsVersion = 1;

std::string settings_to_json(const Settings& settings);
// Parses the text over the defaults. False with a message when the text is not valid JSON (the settings are then the
// defaults).
bool settings_from_json(std::string_view text, Settings& settings, std::string& error);

// data/user/settings.json: a missing file is not an error. Saving writes a temporary file and renames it. A file that
// could not be read is set aside as settings.json.bad before the first save, so what it held is not lost.
bool load_settings(const fs::path& path, Settings& settings, std::string& error);
bool save_settings(const fs::path& path, const Settings& settings, std::string& error);
bool set_aside_settings(const fs::path& path, std::string& error);

// The time zone offset, minutes east of UTC, the settings give (the host's when asked for).
int time_zone_minutes(const SystemSettings& system);
int host_time_zone_minutes();

std::string_view window_mode_name(WindowMode mode);
std::string_view date_format_name(DateFormat format);

} // namespace p3fes::ui
