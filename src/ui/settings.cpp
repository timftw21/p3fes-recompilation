#include "ui/settings.h"

#include <algorithm>
#include <cmath>

#include "common/json.h"
#include "common/json_read.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace p3fes::ui {

std::string_view window_mode_name(WindowMode m) {
    return m == WindowMode::Borderless ? "borderless" : m == WindowMode::Fullscreen ? "fullscreen" : "windowed";
}

std::string_view date_format_name(DateFormat f) {
    return f == DateFormat::MonthDayYear ? "mdy" : f == DateFormat::DayMonthYear ? "dmy" : "ymd";
}

namespace {

constexpr std::string_view kControlKeys[input::kControlCount] = {"select",
                                                                 "l3",
                                                                 "r3",
                                                                 "start",
                                                                 "up",
                                                                 "right",
                                                                 "down",
                                                                 "left",
                                                                 "l2",
                                                                 "r2",
                                                                 "l1",
                                                                 "r1",
                                                                 "triangle",
                                                                 "circle",
                                                                 "cross",
                                                                 "square",
                                                                 "left_stick_up",
                                                                 "left_stick_down",
                                                                 "left_stick_left",
                                                                 "left_stick_right",
                                                                 "right_stick_up",
                                                                 "right_stick_down",
                                                                 "right_stick_left",
                                                                 "right_stick_right"};

template <class T>
T clamp_to(double v, T lo, T hi) {
    return static_cast<T>(std::clamp(v, static_cast<double>(lo), static_cast<double>(hi)));
}

} // namespace

std::string settings_to_json(const Settings& s) {
    JsonWriter j;
    j.begin_object();
    j.field("version", kSettingsVersion);
    j.key("display").begin_object();
    j.field("mode", window_mode_name(s.display.mode)).field("monitor", s.display.monitor);
    j.field("vsync", s.display.vsync).field("stats_overlay", s.display.stats_overlay);
    j.field("window_width", s.display.window_width).field("window_height", s.display.window_height);
    j.end_object();
    j.key("system").begin_object();
    j.field("time_zone_from_host", s.system.time_zone_from_host).field("time_zone_minutes", s.system.time_zone_minutes);
    j.field("date_format", date_format_name(s.system.date_format)).field("clock_24h", s.system.clock_24h);
    j.end_object();
    j.key("enhancements").begin_object().field("original", s.enhancements.original);
    j.field("skip_opening", s.enhancements.skip_opening);
    j.field("frame_rate", s.enhancements.frame_rate);
    j.field("resolution_scale", s.enhancements.resolution_scale).field("widescreen", s.enhancements.widescreen);
    const auto filters = s.enhancements.filters();
    j.field("anisotropy", filters.anisotropy).field("msaa", filters.msaa).field("fxaa", filters.fxaa).end_object();
    j.key("audio").begin_object();
    j.field("volume", static_cast<double>(s.audio.volume)).field("device", s.audio.device);
    j.field("mute_on_focus_loss", s.audio.mute_on_focus_loss);
    j.end_object();
    j.field("discord_rich_presence", s.display.discord_rich_presence);
    j.key("mods").begin_array();
    for (const auto& id : s.mods) j.value(id);
    j.end_array();
    j.key("controls").begin_object();
    j.field("labels", s.controls.playstation_labels ? "playstation" : "positional");
    j.field("rumble", static_cast<double>(s.controls.rumble))
        .field("dead_zone", static_cast<double>(s.controls.dead_zone));
    j.key("bindings").begin_object();
    for (size_t i = 0; i < input::kControlCount; ++i) {
        const input::Binding& b = s.controls.bindings.controls[i];
        j.key(kControlKeys[i]).begin_object();
        j.field("key", b.key).field("button", b.button).field("trigger_axis", b.trigger_axis);
        j.end_object();
    }
    j.end_object();
    j.end_object();
    j.end_object();
    return j.text();
}

bool settings_from_json(std::string_view text, Settings& s, std::string& error) {
    s = Settings{};
    JsonValue root;
    if (!json_parse(text, root, error)) return false;
    if (!root.is_object()) {
        error = "the settings file is not a JSON object";
        return false;
    }
    if (const JsonValue* d = root.find("display"); d && d->is_object()) {
        const std::string mode = d->string_or("mode", "windowed");
        s.display.mode = mode == "borderless"   ? WindowMode::Borderless
                         : mode == "fullscreen" ? WindowMode::Fullscreen
                                                : WindowMode::Windowed;
        s.display.monitor = clamp_to(d->number_or("monitor", 0), 0, 15);
        s.display.vsync = d->bool_or("vsync", true);
        s.display.stats_overlay = d->bool_or("stats_overlay", false);
        s.display.window_width = clamp_to(d->number_or("window_width", 1280), 320, 16384);
        s.display.window_height = clamp_to(d->number_or("window_height", 960), 240, 16384);
    }
    if (const JsonValue* d = root.find("system"); d && d->is_object()) {
        s.system.time_zone_from_host = d->bool_or("time_zone_from_host", true);
        s.system.time_zone_minutes = clamp_to(d->number_or("time_zone_minutes", 0), -12 * 60, 14 * 60);
        const std::string f = d->string_or("date_format", "ymd");
        s.system.date_format = f == "mdy"   ? DateFormat::MonthDayYear
                               : f == "dmy" ? DateFormat::DayMonthYear
                                            : DateFormat::YearMonthDay;
        s.system.clock_24h = d->bool_or("clock_24h", true);
    }
    if (const JsonValue* d = root.find("enhancements"); d && d->is_object()) {
        auto& e = s.enhancements;
        e.original = d->bool_or("original", true);
        e.skip_opening = d->bool_or("skip_opening", false);
        e.resolution_scale = clamp_to(d->number_or("resolution_scale", 1), 1, 8);
        e.widescreen = d->bool_or("widescreen", false);
        const double af = d->number_or("anisotropy", 1), msaa = d->number_or("msaa", 1);
        if (std::ranges::contains(render::kAnisotropy, af)) e.anisotropy = static_cast<u16>(af);
        // Older settings could enable both. Keep the selected MSAA level in that case.
        if (msaa == 4) e.anti_aliasing = AntiAliasing::Msaa4x;
        else if (msaa == 8) e.anti_aliasing = AntiAliasing::Msaa8x;
        else if (d->bool_or("fxaa", false)) e.anti_aliasing = AntiAliasing::Fxaa;
        const double fps = d->number_or("frame_rate", 0);
        if (std::ranges::contains(kFrameRates, fps)) e.frame_rate = static_cast<int>(fps);
    }
    if (const JsonValue* d = root.find("audio"); d && d->is_object()) {
        s.audio.volume = clamp_to(d->number_or("volume", 0.8), 0.0f, 1.0f);
        s.audio.device = d->string_or("device");
        s.audio.mute_on_focus_loss = d->bool_or("mute_on_focus_loss", false);
    }
    s.display.discord_rich_presence = root.bool_or("discord_rich_presence", false);
    if (const auto* list = root.find("mods"); list && list->is_array()) {
        for (const auto& id : list->array)
            if (id.is_string() && !id.string.empty() && std::ranges::find(s.mods, id.string) == s.mods.end())
                s.mods.push_back(id.string);
    }
    if (const JsonValue* d = root.find("controls"); d && d->is_object()) {
        s.controls.playstation_labels = d->string_or("labels", "playstation") != "positional";
        s.controls.rumble = clamp_to(d->number_or("rumble", 1.0), 0.0f, 1.0f);
        s.controls.dead_zone = clamp_to(d->number_or("dead_zone", 0.2), 0.0f, 0.9f);
        if (const JsonValue* b = d->find("bindings"); b && b->is_object())
            for (size_t i = 0; i < input::kControlCount; ++i)
                if (const JsonValue* one = b->find(kControlKeys[i]); one && one->is_object()) {
                    input::Binding& to = s.controls.bindings.controls[i];
                    to.key = clamp_to(one->number_or("key", to.key), 0, input::sdl::kScancodeCount - 1);
                    to.button = clamp_to(one->number_or("button", to.button), -1, input::sdl::kButtonCount - 1);
                    to.trigger_axis =
                        clamp_to(one->number_or("trigger_axis", to.trigger_axis), -1, input::sdl::kAxisCount - 1);
                }
    }
    return true;
}

bool load_settings(const fs::path& path, Settings& settings, std::string& error) {
    settings = Settings{};
    std::error_code ec;
    if (!fs::exists(path, ec)) return true;
    try {
        const std::vector<u8> bytes = read_file(path);
        return settings_from_json(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), settings,
                                  error);
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
}

bool save_settings(const fs::path& path, const Settings& settings, std::string& error) {
    try {
        fs::create_directories(path.parent_path());
        fs::path temporary = path;
        temporary += ".tmp";
        write_text(temporary, settings_to_json(settings));
        std::error_code ec;
        fs::rename(temporary, path, ec);
        if (ec) {
            error = ec.message();
            return false;
        }
        return true;
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
}

bool set_aside_settings(const fs::path& path, std::string& error) {
    fs::path aside = path;
    aside += ".bad";
    std::error_code ec, ignored;
    fs::rename(path, aside, ec);
    if (ec && fs::exists(path, ignored)) {
        error = ec.message();
        return false;
    }
    return true;
}

int host_time_zone_minutes() {
#ifdef _WIN32
    TIME_ZONE_INFORMATION tz{};
    const DWORD id = GetTimeZoneInformation(&tz);
    long bias = tz.Bias;
    if (id == TIME_ZONE_ID_DAYLIGHT)
        bias += tz.DaylightBias;
    else if (id == TIME_ZONE_ID_STANDARD)
        bias += tz.StandardBias;
    return static_cast<int>(-bias);
#else
    return 0;
#endif
}

int time_zone_minutes(const SystemSettings& system) {
    return system.time_zone_from_host ? host_time_zone_minutes() : system.time_zone_minutes;
}

} // namespace p3fes::ui
