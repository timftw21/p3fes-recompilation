#include "ui/app.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <future>
#include <map>
#include <optional>
#include <print>
#include <utility>

#include <SDL3/SDL.h>
#include <windows.h>
#include <shellapi.h>

#include "common/json.h"
#include "cpu/runtime.h"
#include "cpu/stop.h"
#include "install/disc.h"
#include "recompiler/recompile.h"
#include "render/renderer.h"
#include "setup/compiler.h"
#include "setup/module.h"
#include "system/console_clock.h"
#include "system/graphics.h"
#include "system/program.h"
#include "ui/installer.h"

#if P3FES_HAVE_GUEST
#include "functions.h"
#endif

namespace p3fes::ui {

namespace {

double seconds_since(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
}

fs::path path_from_utf8(const char* text) { return fs::path(std::u8string(reinterpret_cast<const char8_t*>(text))); }

void choose_import(App& app, const CardJob& job) {
    struct Dialog {
        App& app;
        CardJob job;
    };
    const auto chosen = [](void* user, const char* const* list, int) {
        std::unique_ptr<Dialog> dialog(static_cast<Dialog*>(user));
        if (list && list[0]) {
            dialog->job.file = path_from_utf8(list[0]);
            dialog->app.post_job(std::move(dialog->job));
        }
    };
    auto* dialog = new Dialog{app, job};
    if (job.kind == CardJob::Kind::ImportPersona3Folder) {
        SDL_ShowOpenFolderDialog(chosen, dialog, app.window(), nullptr, false);
        return;
    }
    static const SDL_DialogFileFilter save[] = {{"PS2 save files (.psu)", "psu"}, {"All files", "*"}};
    static const SDL_DialogFileFilter image[] = {{"PS2 memory card images (.ps2)", "ps2;mc2;bin"}, {"All files", "*"}};
    static const SDL_DialogFileFilter original[] = {{"Persona 3 saves and memory cards", "psu;ps2;mc2;bin"},
                                                     {"All files", "*"}};
    const auto* filters = original;
    if (job.kind == CardJob::Kind::Import) filters = save;
    if (job.kind == CardJob::Kind::ImportImage) filters = image;
    SDL_ShowOpenFileDialog(chosen, dialog, app.window(), filters, 2, nullptr, false);
}

std::string replace_question(const std::vector<std::string>& names, int slot) {
    if (names.size() == 1)
        return std::format("{} in slot {} will be replaced. This cannot be undone.", names[0], slot + 1);
    constexpr size_t kShown = 8;
    std::string text = std::format("{} saves in slot {} will be replaced. This cannot be undone.\n", names.size(), slot + 1);
    for (size_t i = 0; i < std::min(names.size(), kShown); ++i) text += "\n" + names[i];
    if (names.size() > kShown) text += std::format("\nand {} more", names.size() - kShown);
    return text;
}

// Only ask about the saves that passed the import filter. If the source changes while the question is
// open, a new destination still needs its own approval.
std::optional<CardQuestion> confirm_replacements(const CardJob& job, const fs::path& card,
                                                const std::vector<memcard::PsuSave>& incoming) {
    std::map<std::string, std::string> titles;
    for (const auto& s : memcard::list_saves(card))
        titles.emplace(lower(s.folder), s.title.empty() ? s.folder : s.title);
    CardQuestion question{job, {}};
    std::vector<std::string> names;
    for (const auto& save : incoming) {
        const auto existing = titles.find(lower(save.folder));
        if (existing == titles.end() || job.replace.contains(save.folder)) continue;
        question.job.replace.insert(save.folder);
        names.push_back(existing->second);
    }
    if (names.empty()) return std::nullopt;
    question.text = replace_question(names, job.slot);
    return question;
}

// Asks in a box of the system's own: without a graphics device the window can show nothing.
bool ask_restart(SDL_Window* window, const std::string& why) {
    const std::string text =
        std::format("The game stopped because {}. Restart it? Progress since your last save is lost.", why);
    static constexpr SDL_MessageBoxButtonData buttons[] = {{SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Restart"},
                                                           {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Quit"}};
    const SDL_MessageBoxData box{SDL_MESSAGEBOX_ERROR, window, "New Moon", text.c_str(), 2, buttons, nullptr};
    int chosen = 0;
    return SDL_ShowMessageBox(&box, &chosen) && chosen == 1;
}

} // namespace

App::App(AppOptions options)
    : options_(std::move(options)), paths_(default_paths()),
      user_(options_.user_directory.empty() ? paths_.root / "data" / "user" : options_.user_directory),
      captures_(paths_.local / "debug", pacer_), overlay_(*this), presenter_(*this) {
    std::string error;
    if (!load_settings(settings_file(), settings_, error)) {
        std::println(stderr, "settings: {} (the defaults are used)", error);
        settings_unread_ = true;
    }
    saved_settings_ = settings_;
    if (options_.smoke_seconds > 0) {
        // A smoke test never goes fullscreen and never keeps what it did.
        settings_.display.mode = WindowMode::Windowed;
        settings_.display.window_width = 960, settings_.display.window_height = 720;
    }
    vsync_.store(settings_.display.vsync);
}

App::~App() {
    stop_game();
    overlay_.shutdown();
    if (window_) SDL_DestroyWindow(window_);
    audio_.close();
    input_.shutdown();
    SDL_Quit();
}

bool App::create_window() {
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    // ImGui's backend turns this off and captures the mouse itself in its new frame, which SDL refuses outside this
    // thread. With SDL's own capture a drag in the settings goes on past the window's edge.
    SDL_SetHintWithPriority(SDL_HINT_MOUSE_AUTO_CAPTURE, "1", SDL_HINT_OVERRIDE);
    const auto flags = SDL_INIT_VIDEO | SDL_INIT_EVENTS | (options_.install ? 0 : SDL_INIT_AUDIO | SDL_INIT_GAMEPAD);
    if (!SDL_Init(flags)) {
        std::println(stderr, "SDL could not start: {}", SDL_GetError());
        return false;
    }
#ifdef P3FES_PLAYER
    if (options_.install) {
        const float scale = std::max(1.f, SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay()));
        window_ = SDL_CreateWindow("New Moon Setup", static_cast<int>(760 * scale), static_cast<int>(510 * scale),
                                   SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
        if (window_) SDL_SetWindowMinimumSize(window_, 560, 420);
        return window_ != nullptr;
    }
#endif
    window_ = SDL_CreateWindow("New Moon", settings_.display.window_width, settings_.display.window_height,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window_) {
        std::println(stderr, "The window could not be created: {}", SDL_GetError());
        return false;
    }
    SDL_SetWindowMinimumSize(window_, 320, 240);
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window_, &w, &h);
    pixel_w_.store(static_cast<u32>(w)), pixel_h_.store(static_cast<u32>(h));
    return true;
}

void App::check_game_files() {
    status_ = GameStatus{};
    status_.serial = std::string(supported::kSerial);
    status_.expected_sha256 = std::string(supported::kIsoSha256);
    try {
        const fs::path iso = find_iso(paths_.root);
        status_.iso_found = true;
        status_.iso_path = display(iso);
        std::error_code ec;
        status_.iso_size = fs::file_size(iso, ec);
        status_.size_matches = status_.iso_size == supported::kIsoSize;
        paths_.iso = iso;
    } catch (const std::exception&) {
    }
    std::error_code ec;
    status_.extracted = fs::exists(paths_.executable(), ec);
#if P3FES_HAVE_GUEST
    status_.guest_built = true;
#elif P3FES_PLAYER
    status_.guest_built = fs::is_regular_file(paths_.root / "p3fes-guest.dll", ec);
#endif
}

void App::refresh_lists() {
    std::vector<mods::Package> packages;
    try {
        packages = mods::discover(paths_.root / "mods");
    } catch (const std::exception& e) {
        overlay_.toast(std::format("Could not read the mods folder | {}", e.what()));
    }
    std::vector<std::string> monitors, devices;
    int count = 0;
    SDL_DisplayID* displays = SDL_GetDisplays(&count);
    for (int i = 0; displays && i < count; ++i) {
        const char* n = SDL_GetDisplayName(displays[i]);
        monitors.push_back(std::format("{}: {}", i + 1, n ? n : "display"));
    }
    SDL_free(displays);
    devices = AudioOutput::devices();
    std::array<std::vector<memcard::SaveInfo>, memcard::kSlots> saves;
    try {
        std::lock_guard cards(live_pad_.cards); // not halfway through a save the game is writing
        for (size_t slot = 0; slot < memcard::kSlots; ++slot)
            saves[slot] = memcard::list_saves(memcards_directory() / std::format("slot{}", slot + 1));
    } catch (const std::exception& e) {
        overlay_.toast(std::format("Could not read the memory cards | {}", e.what()));
    }
    std::lock_guard lock(mutex_);
    // Older settings listed individual subfolders. Merge a complete selection
    // at its original position without silently enabling unselected siblings.
    auto& enabled = settings_.mods;
    for (const auto& package : packages) {
        if (package.parts.size() == 1 && package.parts.front().id == package.folder) continue;
        const auto selected = [&](const auto& part) { return std::ranges::contains(enabled, part.id); };
        if (!std::ranges::contains(enabled, package.folder) && !std::ranges::all_of(package.parts, selected)) continue;
        const auto belongs = [&](const auto& id) {
            return id == package.folder || std::ranges::contains(package.parts, id, &mods::Package::Part::id);
        };
        const auto first = std::ranges::find_if(enabled, belongs);
        *first = package.folder;
        enabled.erase(std::remove_if(first + 1, enabled.end(), belongs), enabled.end());
    }
    packages_ = std::move(packages);
    monitors_ = std::move(monitors);
    audio_devices_ = std::move(devices);
    saves_ = std::move(saves);
}

void App::post_job(CardJob job) {
    std::lock_guard lock(jobs_mutex_);
    jobs_.push_back(std::move(job));
}

void App::process_jobs() {
    if (open_mod_folder_.exchange(false)) {
        const auto folder = paths_.root / "mods";
        std::error_code ec;
        fs::create_directories(folder, ec);
        if (ec || reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOW)) <= 32)
            overlay_.toast("Could not open the mods folder.");
    }
    std::deque<CardJob> jobs;
    {
        std::lock_guard lock(jobs_mutex_);
        jobs.swap(jobs_);
    }
    if (jobs.empty() && !refresh_lists_.exchange(false)) return;
    for (const CardJob& job : jobs) {
        const fs::path card = memcards_directory() / std::format("slot{}", job.slot + 1);
        std::string error, message;
        // The game runs on while the overlay is open: its card commands wait for this job, and it sees the changed card
        // (cards_changed) as a card taken out and put back between two of them (S-MC2-PERSISTENT).
        std::lock_guard cards(live_pad_.cards);
        switch (job.kind) {
        case CardJob::Kind::Import:
        case CardJob::Kind::ImportImage:
        case CardJob::Kind::ImportPersona3:
        case CardJob::Kind::ImportPersona3Folder: {
            if (job.file.empty()) {
                choose_import(*this, job);
                continue;
            }
            memcard::CardImageContents incoming;
            const bool single = job.kind == CardJob::Kind::Import;
            const bool image = job.kind == CardJob::Kind::ImportImage;
            const bool ok = single ? memcard::read_psu(job.file, incoming.saves.emplace_back(), error)
                          : image  ? memcard::read_card_image(job.file, incoming, error)
                                   : memcard::read_persona3_saves(job.file, incoming.saves, error);
            if (!ok) {
                message = "The import failed: " + error;
                break;
            }
            if (auto question = confirm_replacements(job, card, incoming.saves)) {
                std::lock_guard lock(mutex_);
                card_question_ = std::move(*question), card_question_new_ = true;
                card_message_.clear();
                continue;
            }
            size_t imported = 0;
            for (const auto& save : incoming.saves) {
                if (!memcard::write_save(card, save, job.replace.contains(save.folder), error)) {
                    message = std::format("Could not import {}. {}", save.folder, error);
                    if (imported) message += std::format(" Imported {} before the failure.", imported);
                    break;
                }
                ++imported;
            }
            if (imported) live_pad_.cards_changed.fetch_or(1u << job.slot);
            if (message.empty()) {
                if (single) message = std::format("Imported {} into slot {}.", incoming.saves.front().folder, job.slot + 1);
                else if (image)
                    message = std::format("Imported {} save{} from {} into slot {}.", imported, imported == 1 ? "" : "s",
                                          display(job.file), job.slot + 1);
                else
                    message = std::format("Imported {} Persona 3 save{} into slot {}. Select your save in The Journey.",
                                          imported, imported == 1 ? "" : "s", job.slot + 1);
            }
            if (!incoming.skipped.empty()) {
                message += " Left out:";
                for (const std::string& s : incoming.skipped) message += " " + s + ";";
                message.back() = '.';
            }
            break;
        }
        case CardJob::Kind::Export: {
            static const SDL_DialogFileFilter filters[] = {{"PS2 save files (.psu)", "psu"}};
            struct Ctx {
                App* app;
                int slot;
                std::string folder;
            };
            const std::string suggested = job.folder + ".psu";
            SDL_ShowSaveFileDialog(
                [](void* user, const char* const* list, int) {
                    auto* c = static_cast<Ctx*>(user);
                    if (list && list[0])
                        c->app->post_job({CardJob::Kind::ExportFile, c->slot, c->folder, path_from_utf8(list[0])});
                    delete c;
                },
                new Ctx{this, job.slot, job.folder}, window_, filters, 1, suggested.c_str());
            continue;
        }
        case CardJob::Kind::ExportImage: {
            static const SDL_DialogFileFilter filters[] = {{"PS2 memory card images (.ps2)", "ps2"}};
            const std::string suggested = std::format("slot{}.ps2", job.slot + 1);
            SDL_ShowSaveFileDialog(
                [](void* user, const char* const* list, int) {
                    auto* self = static_cast<std::pair<App*, int>*>(user);
                    if (list && list[0])
                        self->first->post_job(
                            {CardJob::Kind::ExportImageFile, self->second, {}, path_from_utf8(list[0])});
                    delete self;
                },
                new std::pair<App*, int>(this, job.slot), window_, filters, 1, suggested.c_str());
            continue;
        }
        case CardJob::Kind::ExportImageFile: {
            fs::path file = job.file;
            if (file.extension().empty()) file += ".ps2";
            if (memcard::export_card_image(card, file, error))
                message = std::format("Exported slot {} to {}.", job.slot + 1, display(file));
            else
                message = "The export failed: " + error;
            break;
        }
        case CardJob::Kind::ExportFile: {
            fs::path file = job.file;
            if (file.extension() != ".psu") file += ".psu";
            if (memcard::export_psu(card, job.folder, file, error))
                message = std::format("Exported {} to {}.", job.folder, display(file));
            else
                message = "The export failed: " + error;
            break;
        }
        case CardJob::Kind::Delete:
            if (memcard::delete_save(card, job.folder, error))
                message = std::format("Deleted {} from slot {}.", job.folder, job.slot + 1);
            else
                message = "The delete failed: " + error;
            live_pad_.cards_changed.fetch_or(1u << job.slot); // a delete that failed may have removed some of the files
            break;
        case CardJob::Kind::Refresh: break;
        }
        std::lock_guard lock(mutex_);
        card_message_ = message;
    }
    refresh_lists();
}

void App::restore_defaults(int section) {
    // Called from the overlay, which already holds the lock.
    Settings defaults;
    switch (section) {
    case 0: settings_ = defaults; break;
    case 1: settings_.display = defaults.display; break;
    case 2: settings_.system = defaults.system; break;
    case 3: settings_.enhancements = defaults.enhancements; break;
    case 4: settings_.audio = defaults.audio; break;
    case 5: settings_.controls = defaults.controls; break;
    case 6: settings_.mods.clear(); break;
    }
    settings_changed();
}

void App::update_frame_rate() {
    // Query the window's actual display on the SDL thread. A window can be dragged off the monitor
    // selected in Settings, and a desktop mode change can alter its rate without resizing it.
    double hz = 0;
    if (const auto* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window_))) {
        hz = mode->refresh_rate;
        if (mode->refresh_rate_numerator > 0 && mode->refresh_rate_denominator > 0)
            hz = static_cast<double>(mode->refresh_rate_numerator) / mode->refresh_rate_denominator;
    }
    const u32 monitor = hz >= 30 && hz <= 1000 ? static_cast<u32>(std::round(hz * 1000)) : 0;
    monitor_millihz_.store(monitor);
    std::lock_guard lock(mutex_);
    const auto& e = settings_.enhancements;
    u32 target = e.frame_rate == kMonitorRate ? monitor : static_cast<u32>(e.frame_rate) * 1000;
    if (settings_.display.vsync && monitor) target = std::min(target, monitor);
    fps_millihz_.store(e.original ? 0 : target);
}

void App::apply_display() {
    DisplaySettings d;
    {
        std::lock_guard lock(mutex_);
        d = settings_.display;
        render_scale_.store(static_cast<u32>(effective_resolution_scale(settings_.enhancements)));
        render_filters_.store(effective_filters(settings_.enhancements));
        system::request_widescreen(effective_widescreen(settings_.enhancements)); // the game takes it at its next present
    }
    vsync_.store(d.vsync);
    update_frame_rate();
    // Only a change of the window itself moves or resizes it (a volume slider must not re-centre the window).
    if (display_applied_ && applied_display_.mode == d.mode && applied_display_.monitor == d.monitor &&
        applied_display_.window_width == d.window_width && applied_display_.window_height == d.window_height)
        return;
    applied_display_ = d;
    display_applied_ = true;
    int count = 0;
    SDL_DisplayID* displays = SDL_GetDisplays(&count);
    SDL_DisplayID display = count > 0 ? displays[std::clamp(d.monitor, 0, count - 1)] : SDL_GetPrimaryDisplay();
    SDL_free(displays);
    const bool fullscreen = (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0;
    switch (d.mode) {
    case WindowMode::Windowed:
        if (fullscreen) SDL_SetWindowFullscreen(window_, false);
        SDL_SyncWindow(window_);
        SDL_SetWindowSize(window_, d.window_width, d.window_height);
        SDL_SetWindowPosition(window_, SDL_WINDOWPOS_CENTERED_DISPLAY(display),
                              SDL_WINDOWPOS_CENTERED_DISPLAY(display));
        break;
    case WindowMode::Borderless:
    case WindowMode::Fullscreen: {
        SDL_Rect bounds{};
        if (SDL_GetDisplayBounds(display, &bounds)) SDL_SetWindowPosition(window_, bounds.x, bounds.y);
        if (d.mode == WindowMode::Borderless) {
            SDL_SetWindowFullscreenMode(window_, nullptr); // the desktop mode: no mode change
        } else if (const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(display)) {
            SDL_SetWindowFullscreenMode(window_, mode);
        }
        SDL_SetWindowFullscreen(window_, true);
        break;
    }
    }
    SDL_SyncWindow(window_);
    update_frame_rate();
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window_, &w, &h);
    pixel_w_.store(static_cast<u32>(w)), pixel_h_.store(static_cast<u32>(h));
    presenter_.request_redraw();
}

void App::apply_volume(const AudioSettings& audio) {
    const bool muted = options_.mute || (audio.mute_on_focus_loss && SDL_GetKeyboardFocus() != window_);
    audio_.set_volume(muted ? 0.0f : audio.volume);
}

void App::apply_audio() {
    AudioSettings a;
    {
        std::lock_guard lock(mutex_);
        a = settings_.audio;
    }
    apply_volume(a);
    if (audio_.outdated(a.device)) {
        std::string error;
        audio_ok_ = audio_.open(a.device, error);
        if (!audio_ok_)
            std::println(stderr, "audio: {} (the game runs without sound)", error);
        else
            audio_.set_paused(false); // a device opens paused; the game's sound goes on through the new one at once
    }
}

void App::set_overlay_open(bool open) {
    if (open && overlay_.restarting()) return;
    if (overlay_.is_open() == open) return;
    overlay_.set_open(open);
    if (open) {
        live_pad_.store_frame({});
        input_.set_rumble({});
        refresh_lists_.store(true);
    } else {
        cancel_rebind(); // a control still waiting for its key would take the game's next one
    }
    // The game runs on underneath (K-PAUSE): its pad reads neutral while the overlay has the keyboard and gamepad
    // (update_input), and its pictures and sound go on.
    presenter_.request_redraw();
}

void App::update_cursor() {
    constexpr u64 kCursorTimeoutMs = 3000;
    const u64 now = SDL_GetTicks();
    if (overlay_.wants_event() || SDL_GetMouseFocus() != window_ || SDL_GetKeyboardFocus() != window_)
        last_mouse_activity_ms_ = now;
    const bool visible = now - last_mouse_activity_ms_ < kCursorTimeoutMs;
    if (visible == SDL_CursorVisible()) return;
    if (visible)
        SDL_ShowCursor();
    else
        SDL_HideCursor();
}

void App::update_input() {
    if (overlay_.is_open() || overlay_.restarting() || rebind_control_.load() >= 0) {
        live_pad_.store_frame({});
        input_.set_rumble({});
        pad_neutral_ = true;
        return;
    }
    const input::Snapshot snapshot = input_.snapshot();
    input::PadFrame frame;
    float rumble_strength;
    {
        std::lock_guard lock(mutex_);
        frame = input::compute_frame(settings_.controls.bindings, snapshot, settings_.controls.dead_zone);
        rumble_strength = settings_.controls.rumble;
    }
    if (std::exchange(pad_neutral_, false)) pad_held_ = frame.buttons;
    input::withhold_held(frame, pad_held_);
    live_pad_.store_frame(frame);
    const input::Rumble r = live_pad_.load_rumble();
    input_.set_rumble({static_cast<u16>(static_cast<float>(r.small_motor) * rumble_strength),
                       static_cast<u16>(static_cast<float>(r.large_motor) * rumble_strength)});
}

void App::handle_event(const SDL_Event& e, bool& quit) {
    switch (e.type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED: quit = true; break;
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL:
    case SDL_EVENT_WINDOW_MOUSE_ENTER:
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        last_mouse_activity_ms_ = SDL_GetTicks();
        break;
    case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
    case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
        update_frame_rate();
        break;
    case SDL_EVENT_AUDIO_DEVICE_ADDED:
    case SDL_EVENT_AUDIO_DEVICE_REMOVED:
        if (!e.adevice.recording) apply_audio(); // the chosen device was unplugged, or is back
        break;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_RESTORED:
    case SDL_EVENT_WINDOW_MINIMIZED:
    case SDL_EVENT_WINDOW_EXPOSED: {
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(window_, &w, &h);
        pixel_w_.store(static_cast<u32>(w)), pixel_h_.store(static_cast<u32>(h));
        if (e.type == SDL_EVENT_WINDOW_RESIZED && !(SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) &&
            !(SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED)) {
            std::lock_guard lock(mutex_);
            if (settings_.display.mode == WindowMode::Windowed && options_.smoke_seconds <= 0) {
                settings_.display.window_width = e.window.data1, settings_.display.window_height = e.window.data2;
                applied_display_.window_width = e.window.data1, applied_display_.window_height = e.window.data2;
                settings_changed();
            }
        }
        presenter_.request_redraw();
        break;
    }
    default: break;
    }

    // Remapping: the next key or gamepad button goes to the control being rebound.
    const int rebind = rebind_control_.load();
    if (rebind >= 0) {
        if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && rebind_keyboard_.load()) {
            if (!input::reserved_key(static_cast<int>(e.key.scancode))) {
                std::lock_guard lock(mutex_);
                const input::Control taken = input::assign_key(
                    settings_.controls.bindings, static_cast<input::Control>(rebind), static_cast<int>(e.key.scancode));
                settings_changed();
                if (taken != input::Control::Count)
                    overlay_.toast(std::format("{} had that key; it is now unbound.",
                                               input::control_name(taken, settings_.controls.playstation_labels)));
            }
            if (e.key.scancode == SDL_SCANCODE_ESCAPE || !input::reserved_key(static_cast<int>(e.key.scancode)))
                rebind_control_.store(-1);
            else
                overlay_.toast(std::format("{} is one of New Moon's own keys.", SDL_GetScancodeName(e.key.scancode)));
            return;
        }
        if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && !rebind_keyboard_.load()) {
            if (e.gbutton.button != SDL_GAMEPAD_BUTTON_GUIDE && rebind < static_cast<int>(input::kButtonCount)) {
                std::lock_guard lock(mutex_);
                input::assign_button(settings_.controls.bindings, static_cast<input::Control>(rebind),
                                     e.gbutton.button);
                settings_changed();
            }
            rebind_control_.store(-1);
            return;
        }
        if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && !rebind_keyboard_.load() && e.gaxis.value > input::kTriggerPull &&
            (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || e.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)) {
            if (rebind < static_cast<int>(input::kButtonCount)) {
                std::lock_guard lock(mutex_);
                input::assign_trigger(settings_.controls.bindings, static_cast<input::Control>(rebind), e.gaxis.axis);
                settings_changed();
            }
            rebind_control_.store(-1);
            return;
        }
    }

    if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
        switch (e.key.scancode) {
        case SDL_SCANCODE_F1: set_overlay_open(!overlay_.is_open()); return;
        case SDL_SCANCODE_F3: {
            std::lock_guard lock(mutex_);
            settings_.display.stats_overlay = !settings_.display.stats_overlay;
            settings_changed();
            return;
        }
        case SDL_SCANCODE_F9:
            captures_.request_frame();
            overlay_.toast("Capturing the next frame ...");
            return;
        case SDL_SCANCODE_F10:
            captures_.request_performance();
            overlay_.toast("Capturing 5 seconds of performance ...");
            return;
        case SDL_SCANCODE_F11:
        case SDL_SCANCODE_RETURN:
            if (e.type == SDL_EVENT_KEY_DOWN && (e.key.scancode == SDL_SCANCODE_F11 || (e.key.mod & SDL_KMOD_ALT))) {
                std::lock_guard lock(mutex_);
                settings_.display.mode =
                    settings_.display.mode == WindowMode::Windowed ? WindowMode::Borderless : WindowMode::Windowed;
                settings_changed();
                return;
            }
            break;
        default: break;
        }
    }
    // While the settings are closed ImGui still has to hear what ends (a key or button let go, the focus) and which
    // gamepads there are, or it opens again with a key held down or without the pad.
    const bool pads_changed = e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED;
    const bool focus_changed = e.type == SDL_EVENT_WINDOW_FOCUS_GAINED || e.type == SDL_EVENT_WINDOW_FOCUS_LOST;
    if (overlay_.wants_event() || pads_changed || focus_changed || e.type == SDL_EVENT_KEY_UP ||
        e.type == SDL_EVENT_MOUSE_BUTTON_UP) {
        std::lock_guard lock(mutex_);
        if (focus_changed) apply_volume(settings_.audio);
        overlay_.process_event(e);
    }
    std::unique_lock lock(mutex_, std::defer_lock);
    if (pads_changed) lock.lock(); // the Controls tab shows the gamepad's name
    input_.handle_event(e);
}

void App::save_settings_if_changed() {
    if (options_.smoke_seconds > 0) return;
    Settings copy;
    {
        std::lock_guard lock(mutex_);
        if (settings_ == saved_settings_) return;
        copy = settings_;
    }
    std::string error;
    if ((!settings_unread_ || set_aside_settings(settings_file(), error)) && save_settings(settings_file(), copy, error))
        saved_settings_ = copy, settings_unread_ = false;
    else
        overlay_.toast("The settings could not be saved: " + error);
}

void App::request_game_stop() {
    discord_.clear();
    cpu::request_stop();
    pacer_.shutdown();
}

void App::stop_game() {
    if (!ee_.joinable()) return;
    request_game_stop();
    ee_.join();
}

void App::vblank(u64 field) {
    // Run the blank part of every boot on the virtual clock. Start live audio and
    // pacing together once the EE submits a picture, even if the window is minimised.
    auto& run = system::services();
    if (run.frame_rate.outputs) {
        if (!run.options.live_audio) run.start_live_audio();
        pacer_.vblank(field);
    }
    achievements_.frame(field == 1);
}

bool App::frame_late(u64 field, u32 step, u32 steps) const {
    return pacer_.frame_late(field, step, steps);
}

void App::ee_main() {
    try {
#if P3FES_HAVE_GUEST || P3FES_PLAYER
        const EeImage image = load_executable(paths_);
        system::ProgramOptions program;
        program.real_seconds = 0; // no watchdog: the host clock is the player's
        Settings settings;
        {
            std::lock_guard lock(mutex_);
            settings = settings_;
        }
        const int offset = time_zone_minutes(settings.system);
        program.kernel.timezone_offset_minutes = static_cast<u32>(offset);
        program.kernel.date_format = static_cast<u32>(settings.system.date_format);
        program.kernel.clock_24h = settings.system.clock_24h;
        program.kernel.vblank_hook = this;
        program.services.iso = paths_.iso.empty() ? find_iso(paths_.root) : paths_.iso;
        program.services.packages = &active_mods_;
        program.services.knowledge = paths_.knowledge;
        program.services.skip_opening = effective_skip_opening(settings.enhancements);
        program.services.render = true;
        program.services.render_sink = &presenter_;
        program.services.render_device = next_device_;
        program.services.render_scale = static_cast<u32>(effective_resolution_scale(settings.enhancements));
        program.services.render_filters = effective_filters(settings.enhancements);
        program.services.render_widescreen = effective_widescreen(settings.enhancements);
        program.services.live_fps = &fps_millihz_;
        program.services.live_pad = &live_pad_;
        program.services.persistent_cards = true;
        program.services.card_directory = memcards_directory();
        program.services.host_clock = true;
        program.services.clock_offset_minutes = offset;
        setup::Module module{};
        if (!mod_module_.empty()) module = setup::load_module(mod_module_);
#if P3FES_PLAYER
        else module = setup::load_module(paths_.root);
#else
        else module = {guest::kFunctionTable, guest::kFunctionTableSize, guest::f_00100008};
#endif
        system::ProgramOutcome outcome = system::run_program(image, module.table, module.count, module.entry, program);
        const system::RunResult& r = outcome.result;
        stop_.stopped = true;
        if (r.stop) {
            stop_.reason = cpu::stop_reason_name(r.stop->reason);
            stop_.text = std::string(r.stop->text);
            if (r.stop->reason == cpu::StopReason::TimeLimit ||
                (r.stop->reason == cpu::StopReason::Exit && r.stop->arg0 == 0))
                stop_.user_quit = true;
            if (r.stop->pc) stop_.function = std::format("At guest address 0x{:08x}", r.stop->pc);
            else if (r.stop->function) stop_.function = std::format("In guest function 0x{:08x}", r.stop->function);
            if (r.stop->caller) {
                if (!stop_.function.empty()) stop_.function += ", ";
                stop_.function += std::format("return address 0x{:08x}", r.stop->caller);
            }
            try {
                write_text(paths_.local / "reports" / "p3fes_stop.json",
                           cpu::stop_report_json(*r.stop, r.context ? &*r.context : nullptr));
            } catch (const std::exception&) {
            }
        } else {
            stop_.reason = "no_stop";
        }
        stop_.exit_code = stop_.user_quit ? 0 : 1;
#else
        stop_.stopped = true;
        stop_.reason = "guest_not_built";
        stop_.text = "The game's code is not built into this program yet. Run Install.cmd (it translates the game and "
                     "builds it), then start the game again.";
        stop_.exit_code = 1;
#endif
    } catch (const std::exception& e) {
        stop_.stopped = true;
        stop_.reason = "could_not_start";
        stop_.text = e.what();
        stop_.exit_code = 1;
    }
    ee_running_.store(false);
    ee_done_.store(true);
}

// The previous run has stopped and released the renderer, mixer and cards.
// Keep the window's device available to the status screen during mod preparation.
void App::restart_game() {
    presenter_.compose_standalone();
    {
        std::lock_guard lock(mutex_);
        stop_ = StopInfo{};
    }
    ee_done_.store(false);
    pacer_.reset();
    live_pad_.store_frame({});
    live_pad_.store_rumble({});
    live_pad_.mode.store(0x41); // digital until the game selects analog again
    input_.set_rumble({});
    start_game();
}

void App::start_game() {
    const bool restarting = overlay_.restarting();
    std::vector<std::string> selected;
    {
        std::lock_guard lock(mutex_);
        if (options_.smoke_seconds <= 0) selected = settings_.mods;
        active_mods_ = {};
    }
    mods::Result loaded;
    mod_module_.clear();
    try {
        if (!selected.empty()) {
            // Large texture packs and source scripts can take time too. Keep
            // pumping window events throughout preparation, before the EE starts.
            std::atomic<double> progress{-1};
            auto build = std::async(std::launch::async, [&]() -> fs::path {
                loaded = mods::load_packages(paths_.iso, paths_.root / "mods", &selected);
                if (!loaded.patches.code || quit_.load()) return {};
                progress.store(0);
                return setup::build_mods(paths_, loaded.patches, quit_, progress);
            });
            int last_percent = -2;
            while (build.wait_for(std::chrono::milliseconds(restarting ? 16 : 50)) != std::future_status::ready) {
                bool quit = false;
                SDL_Event event;
                while (SDL_PollEvent(&event)) handle_event(event, quit);
                if (quit) request_quit();
                const int percent = int(progress.load() * 100);
                if (restarting) {
                    overlay_.set_restart(percent < 0 ? Overlay::RestartStage::LoadingMods : Overlay::RestartStage::BuildingMods,
                                         percent);
                    presenter_.compose_standalone();
                }
                if (percent == last_percent) continue;
                last_percent = percent;
                SDL_SetWindowTitle(window_, percent < 0 ? "New Moon | Loading mods" :
                                   std::format("New Moon | Building mods {}%", percent).c_str());
            }
            SDL_SetWindowTitle(window_, "New Moon");
            mod_module_ = build.get();
        }
    } catch (const std::exception& e) {
        loaded = {};
        loaded.warnings.push_back(std::format("Mods disabled for this session | {}", e.what()));
    }
    if (quit_.load()) return;
    if (!loaded.warnings.empty()) overlay_.toast("Some mods need attention. Check Settings | Mods.");
    {
        std::lock_guard lock(mutex_);
        active_mods_ = std::move(loaded);
    }
    if (restarting) {
        overlay_.set_restart(Overlay::RestartStage::Starting);
        next_device_ = presenter_.lend_device();
    }
    cpu::clear_stop_request();
    ee_running_.store(true);
    ee_ = std::thread([this] { ee_main(); });
}

void App::write_smoke_report(int code, const std::string& screenshot, double rate, double seconds, double stop_ms,
                             const OverlayCheck& overlay, const RestartCheck& restart) {
    JsonWriter j;
    j.begin_object();
    j.field("ok", code == 0)
        .field("exit_code", code)
        .field("requested_seconds", options_.smoke_seconds)
        .field("first_frame_ms", presenter_.first_frame_ms())
        .field("host_seconds", seconds)
        .field("stop_ms", stop_ms);
    j.field("resolution_scale", render_scale_.load()).field("widescreen", system::widescreen_requested());
    const auto filters = render_filters();
    j.field("anisotropy", filters.anisotropy).field("msaa", filters.msaa).field("fxaa", filters.fxaa);
    j.field("monitor_hz", monitor_millihz_.load() / 1000.0).field("frame_rate_hz", fps_millihz_.load() / 1000.0);
    j.key("pacing").begin_object();
    j.field("first_field", pacer_.span().first_field);
    j.field("vblanks", pacer_.vblanks()).field("vblanks_per_host_second", rate).field("target", 59.94);
    j.field("hitches", pacer_.hitches()).field("max_late_ms", pacer_.max_late_ms());
    j.end_object();
    if (options_.smoke_overlay_tab >= 0)
        j.key("overlay")
            .begin_object()
            .field("open_seconds", overlay.seconds)
            .field("blanks_while_open", overlay.vblanks)
            .field("blanks_per_host_second_while_open",
                   overlay.seconds > 0 ? static_cast<double>(overlay.vblanks) / overlay.seconds : 0.0)
            .field("game_presents_while_open", overlay.presents)
            .field("compositions_per_host_second_while_open",
                   overlay.seconds > 0 ? static_cast<double>(overlay.composed) / overlay.seconds : 0.0)
            .end_object();
    if (restart.at >= 0)
        j.key("restart")
            .begin_object()
            .field("at_seconds", restart.at)
            .field("first_frame_ms", restart.first_frame_ms)
            .field("game_presents_after", presenter_.game_presents() - restart.presents)
            .end_object();
    j.field("game_presents", presenter_.game_presents()).field("frames_composed", presenter_.frames_composed());
    j.field("frames_skipped", presenter_.frames_skipped()).field("render_ms_last", presenter_.last_render_ms());
    j.field("controller_reads", live_pad_.reads.load());
    j.field("audio_device", audio_.is_open() ? audio_.device_name() : std::string("none"));
    j.field("audio_frames_silent", audio_.frames_silent()).field("audio_frames_mixed", audio_.frames_pulled());
    j.field("screenshot", screenshot);
    if (!presenter_.error().empty()) j.field("presenter_error", presenter_.error());
    j.key("stop")
        .begin_object()
        .field("stopped", stop_.stopped)
        .field("reason", stop_.reason)
        .field("text", stop_.text);
    j.field("by_player", stop_.user_quit).end_object();
    j.end_object();
    try {
        write_text(paths_.local / "reports" / "p3fes_smoke_test.json", j.text());
    } catch (const std::exception& e) {
        std::println(stderr, "the report could not be written: {}", e.what());
    }
    std::println("{}", j.text());
}

int App::run_game_loop() {
    refresh_lists();
    input_.init();
    apply_audio();
    apply_display();
    applied_generation_ = settings_generation_.load();
    if (options_.smoke_seconds <= 0)
        achievements_.start(paths_.iso, user_, paths_.local / "cache" / "retroachievements");
    start_game();
    if (settings_unread_)
        overlay_.toast("The settings could not be read, so the defaults are used. The file is kept as settings.json.bad.");

    const auto started = std::chrono::steady_clock::now();
    const s64 session_start = system::host_unix_seconds();
    const auto share_activity = [this] {
        std::lock_guard lock(mutex_);
        return options_.smoke_seconds <= 0 && settings_.display.discord_rich_presence;
    };
    bool sharing = share_activity();
    auto next_presence = started;
    last_mouse_activity_ms_ = SDL_GetTicks();
    auto last_save_check = started, last_idle = started;
    bool quit = false, stop_shown = false, smoke_done = false;
    std::string screenshot;
    double rate = 0, smoke_seconds = 0;
    bool smoke_captured = false;
    OverlayCheck overlay_check;
    RestartCheck restart_check;
    double overlay_opened_at = 0;
    while (!quit) {
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, 4)) {
            handle_event(e, quit);
            while (SDL_PollEvent(&e)) handle_event(e, quit);
        }
        if (quit_.load()) quit = true;
        if (presenter_.device_lost() && !quit) {
            // Nothing the window draws can be seen any more, and what the game had on the device is gone. A restart makes
            // a new device (Presenter::lend_device).
            stop_game();
            set_overlay_open(false);
            overlay_.set_stop_visible(false);
            if (options_.smoke_seconds <= 0 && (overlay_.restart_stage() == Overlay::RestartStage::Stopping ||
                                                ask_restart(window_, presenter_.error()))) {
                overlay_.set_restart(Overlay::RestartStage::Stopping);
                stop_shown = false;
            } else {
                quit = true;
            }
        }
        if (options_.smoke_restart_at > 0 && restart_check.at < 0 && seconds_since(started) >= options_.smoke_restart_at)
            request_restart(), restart_check.at = seconds_since(started);
        if (restart_.exchange(false) && !quit && !overlay_.restarting()) {
            // Keep pumping events and presenting while the old run drains.
            overlay_.set_restart(Overlay::RestartStage::Stopping);
            overlay_.set_stop_visible(false);
            set_overlay_open(false);
            cancel_rebind();
            presenter_.request_redraw();
            request_game_stop();
            stop_shown = false;
        }
        if (restart_check.at >= 0 && restart_check.first_frame_ms < 0 && !overlay_.restarting() &&
            presenter_.game_presents() > restart_check.presents)
            restart_check.first_frame_ms = (seconds_since(started) - restart_check.at) * 1000;
        if (input_.overlay_shortcut()) set_overlay_open(!overlay_.is_open());
        // The overlay is composed on the render thread. SDL text input belongs to this thread.
        const bool typing = overlay_.wants_text();
        if (typing != SDL_TextInputActive(window_)) {
            if (typing) SDL_StartTextInput(window_);
            else SDL_StopTextInput(window_);
        }
        update_cursor();
        update_input();
        process_jobs();
        if (live_pad_.offer_transfer.exchange(false) && !overlay_.is_open() && !overlay_.restarting())
            overlay_.toast("Press F1 to import your Persona 3 save.", true);
        if (const std::string message = captures_.poll(); !message.empty()) overlay_.toast(message);
        if (settings_generation_.load() != applied_generation_) {
            applied_generation_ = settings_generation_.load();
            apply_display();
            apply_audio();
            sharing = share_activity();
            if (!sharing) discord_.clear();
        }
        if (sharing && ee_running_.load() && !overlay_.restarting() && std::chrono::steady_clock::now() >= next_presence) {
            next_presence = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
            discord_.update(session_start);
        }
        if (seconds_since(last_save_check) > 1.0) {
            last_save_check = std::chrono::steady_clock::now();
            save_settings_if_changed();
        }
        if (ee_done_.load() && !stop_shown) {
            discord_.clear();
            if (ee_.joinable()) ee_.join();
            live_pad_.store_rumble({}); // a motor the game left on would run on under the stop window
            presenter_.run_ended();
            presenter_.request_redraw();
            if (overlay_.restart_stage() == Overlay::RestartStage::Stopping && !quit) {
                restart_check.presents = presenter_.game_presents();
                restart_game();
                continue;
            }
            overlay_.set_restart(Overlay::RestartStage::None);
            stop_shown = true;
            if (stop_.user_quit) {
                quit = true;
            } else if (!presenter_.has_device() && options_.smoke_seconds <= 0) {
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "New Moon",
                                         (stop_.reason + ": " + stop_.text).c_str(), window_);
                quit = true;
            } else {
                overlay_.set_stop_visible(true);
                std::lock_guard lock(mutex_);
                set_overlay_open(false);
            }
        }
        if (!presenter_.renderer_alive()) presenter_.compose_standalone();
        if (!ee_running_.load() && seconds_since(last_idle) > 1.0) {
            last_idle = std::chrono::steady_clock::now();
            achievements_.idle(); // pending unlocks go on syncing while no blank calls frame()
        }

        if (options_.smoke_captures && !smoke_captured && seconds_since(started) >= options_.smoke_captures_at) {
            smoke_captured = true;
            captures_.request_frame();
            captures_.request_performance();
        }
        if (options_.smoke_overlay_tab >= 0 && !overlay_.is_open() && !smoke_done && seconds_since(started) >= 1.0 &&
            seconds_since(started) < 1.5) {
            overlay_.select_tab(options_.smoke_overlay_tab);
            set_overlay_open(true);
            overlay_opened_at = seconds_since(started);
            overlay_check.vblanks = pacer_.vblanks();
            overlay_check.presents = presenter_.game_presents();
            overlay_check.composed = presenter_.frames_composed();
        }
        if (options_.smoke_seconds > 0 && !smoke_done && seconds_since(started) >= options_.smoke_seconds) {
            smoke_done = true;
            smoke_seconds = seconds_since(started);
            const auto span = pacer_.span();
            const double elapsed =
                span.last_ns > span.first_ns ? static_cast<double>(span.last_ns - span.first_ns) / 1e9 : 0;
            rate = elapsed > 0 ? static_cast<double>(span.last_field - span.first_field) / elapsed : 0;
            // The back buffer the window last showed.
            presenter_.request_capture();
            std::vector<u8> rgba;
            u32 w = 0, h = 0;
            for (int i = 0; i < 300 && !presenter_.take_capture(rgba, w, h); ++i) {
                if (!presenter_.renderer_alive()) presenter_.compose_standalone();
                SDL_Delay(10);
            }
            if (!rgba.empty()) {
                const fs::path shot =
                    paths_.local / "screenshots" /
                    (options_.smoke_overlay_tab >= 0 ? std::format("play_smoke_tab{}.png", options_.smoke_overlay_tab)
                                                     : std::string("play_smoke.png"));
                std::string error;
                if (render::write_png(shot, w, h, rgba.data(), error))
                    screenshot = display(shot);
                else
                    std::println(stderr, "the screenshot could not be written: {}", error);
            }
            if (options_.smoke_overlay_tab >= 0 && overlay_.is_open()) {
                // The game continues running at its normal cadence under the overlay.
                overlay_check.seconds = seconds_since(started) - overlay_opened_at;
                overlay_check.vblanks = pacer_.vblanks() - overlay_check.vblanks;
                overlay_check.presents = presenter_.game_presents() - overlay_check.presents;
                overlay_check.composed = presenter_.frames_composed() - overlay_check.composed;
                // It stays open: quitting with the settings open is how the player does it.
            }
            quit = true;
        }
    }

    const auto stopping = std::chrono::steady_clock::now();
    stop_game();
    const double stop_ms = seconds_since(stopping) * 1000;
    int code = stop_.stopped && !stop_.user_quit ? stop_.exit_code : 0;
    if (options_.smoke_seconds > 0) {
        // The game may have stopped on its own in the time (a named stop): that is the exit code. A window that never
        // showed a picture, or could not go on showing them, is a failure too.
        if (!code && (presenter_.first_frame_ms() < 0 || !presenter_.error().empty())) code = 1;
        write_smoke_report(code, screenshot, rate, smoke_seconds, stop_ms, overlay_check, restart_check);
    }
    save_settings_if_changed();
    return code;
}

int App::run_installer() {
    InstallerOptions io;
    io.root = paths_.root;
#ifdef P3FES_PLAYER
    if (options_.install_copy_only || (options_.install_exit_when_done && options_.install_source.empty())) return 2;
    if (!options_.install_target.empty()) io.target_folder = fs::absolute(options_.install_target);
    if (!options_.install_source.empty()) io.source = fs::absolute(options_.install_source);
    io.exit_when_done = options_.install_exit_when_done;
#else
    io.target_folder = options_.install_target.empty() ? paths_.root / supported::kGameFolder : options_.install_target;
    io.source = options_.install_source;
    // An image of the supported size already in the game folder is checked and used without asking.
    if (io.source.empty() && options_.install_target.empty() && status_.iso_found && status_.size_matches)
        io.source = paths_.iso;
    io.exit_when_done = options_.install_exit_when_done;
    io.screenshot = options_.install_screenshot;
    io.run_steps = options_.install_target.empty();
    io.copy_only = options_.install_copy_only;
    if (!options_.install) {
        io.reason = !status_.iso_found   ? "The game's disc image is not in the game folder yet."
                    : !status_.extracted ? "The game files have not been unpacked yet."
                                         : "The game's code has not been translated yet.";
    }
#endif
    Installer installer(window_, io);
    return installer.run();
}

int App::run() {
    if (!create_window()) return 3;
    check_game_files();
    if (options_.install) return run_installer();
#if P3FES_PLAYER
    if (!status_.iso_found || !status_.extracted || !status_.guest_built) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "New Moon",
                                 "Game files are missing. Run New Moon Setup again.", window_);
        return 1;
    }
#else
    if (!status_.iso_found || !status_.extracted) return run_installer();
    if (!status_.guest_built) {
        SDL_ShowSimpleMessageBox(
            SDL_MESSAGEBOX_ERROR, "New Moon",
            "The game's translated code is not built into this program yet. Run Install.cmd, which translates the "
            "game and builds it.",
            window_);
        return 1;
    }
#endif
    return run_game_loop();
}

} // namespace p3fes::ui
