#pragma once
// The game executable's application (DESIGN.txt sections 3, 9 to 11): the window and its events on the main thread,
// the EE thread that runs the guest, the render thread (the renderer, with the presenter as its frame sink), the
// audio device, input, settings, memory cards and the overlay. src/play.cpp parses the command line and runs it.

#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "install/install.h"
#include "mods/mods.h"
#include "system/live_pad.h"
#include "system/memcard.h"
#include "system/pacer.h"
#include "ui/achievements.h"
#include "ui/audio_device.h"
#include "ui/capture.h"
#include "ui/discord.h"
#include "ui/input_device.h"
#include "ui/overlay.h"
#include "ui/presenter.h"
#include "ui/settings.h"

struct SDL_Window;
union SDL_Event;

namespace p3fes::ui {

struct StopInfo {
    bool stopped = false;
    bool user_quit = false;   // the player asked to quit: not a stop of the game
    std::string reason, text; // the stop's name and its details
    std::string function;     // the function and caller named, when known
    int exit_code = 0;
};

// What the game files page shows.
struct GameStatus {
    std::string iso_path;
    u64 iso_size = 0;
    bool iso_found = false, size_matches = false, extracted = false, guest_built = false;
    std::string expected_sha256, serial;
};

struct CardJob {
    // Import jobs ask for a source first, then the dialog posts the same job with its path filled in.
    enum class Kind {
        Import, ImportImage, ImportPersona3, ImportPersona3Folder, Export, ExportFile, ExportImage, ExportImageFile,
        Delete, Refresh
    } kind = Kind::Refresh;
    int slot = 0;
    std::string folder;
    fs::path file;
    std::set<std::string> replace = {}; // only the folders the player agreed to replace
};

// An import that would replace saves: the overlay asks `text`, and posts `job` when the player agrees.
struct CardQuestion {
    CardJob job;
    std::string text;
};

struct AppOptions {
    bool install = false;    // --install: the installer's window
    fs::path install_source; // --source: the ISO to install (no file dialog)
    fs::path install_target; // --target: the folder the ISO is copied into (default: the game folder)
    bool install_exit_when_done = false;
    fs::path install_screenshot; // --install-screenshot <png>: with --exit-when-done, a picture of the finished window
    bool install_copy_only = false; // --copy-only: a test of the copy and its progress (no checks, no steps)
    double smoke_seconds = 0;       // --smoke-test <seconds>
    bool mute = false;              // --mute: the audio device runs at volume 0
    bool smoke_captures = false; // --smoke-captures: the smoke test takes an F9 and an F10 capture (it needs 8 seconds
                                 // or more)
    double smoke_captures_at = 1.0; // --smoke-captures-at <seconds>: when the smoke test takes them
    int smoke_overlay_tab = -1;  // --smoke-overlay <tab>: the smoke test opens the settings at that tab for its
                                 // screenshot
    double smoke_restart_at = 0; // --smoke-restart <seconds>: the smoke test restarts the game then (0: never)
    fs::path user_directory;     // --user: data/user (settings, memory cards); default under the project folder
};

class App : private system::VblankHook {
public:
    explicit App(AppOptions options);
    ~App() override;

    // The whole run; returns the process exit code.
    int run();

    // ---- shared state, used under ui_mutex() ----
    std::mutex& ui_mutex() { return mutex_; }
    Settings& settings() { return settings_; }
    void settings_changed() { settings_generation_.fetch_add(1); }
    Overlay& overlay() { return overlay_; }
    Achievements& achievements() { return achievements_; }
    bool discord_connected() const { return discord_.connected(); }
    const std::vector<mods::Package>& packages() const { return packages_; }
    const mods::Result& active_mods() const { return active_mods_; }
    void request_mod_folder() { open_mod_folder_.store(true); }
    Captures& captures() { return captures_; }
    system::FramePacer& pacer() { return pacer_; }
    system::LivePad& live_pad() { return live_pad_; }
    AudioOutput& audio() { return audio_; }
    InputDevice& input() { return input_; }
    Presenter& presenter() { return presenter_; }
    SDL_Window* window() const { return window_; }
    bool vsync() const { return vsync_.load(); }
    // The internal resolution scale the renderer is to draw at (the enhancement; 1 while Original is on). Any thread.
    u32 render_scale() const { return render_scale_.load(); }
    render::Filters render_filters() const { return render_filters_.load(); }
    u32 monitor_millihz() const { return monitor_millihz_.load(); }
    void window_pixel_size(u32& w, u32& h) const {
        w = pixel_w_.load();
        h = pixel_h_.load();
    }
    const StopInfo& stop_info() const { return stop_; }
    bool game_running() const { return ee_running_.load(); }
    const GameStatus& game_status() const { return status_; }
    const std::vector<std::string>& monitors() const { return monitors_; }
    const std::vector<std::string>& audio_devices() const { return audio_devices_; }
    const std::vector<memcard::SaveInfo>& saves(int slot) const { return saves_[static_cast<size_t>(slot)]; }
    const std::string& card_message() const { return card_message_; }
    // True once for each question; it stays in card_question().
    bool take_card_question() { return std::exchange(card_question_new_, false); }
    const CardQuestion& card_question() const { return card_question_; }
    fs::path memcards_directory() const { return user_ / "memcards"; }
    fs::path settings_file() const { return user_ / "settings.json"; }
    const fs::path& root() const { return paths_.root; }

    // ---- requests from the overlay (any thread; the main loop carries them out) ----
    void post_job(CardJob job);
    void request_quit() { quit_.store(true); }
    void request_restart() { restart_.store(true); }
    void request_refresh_lists() { refresh_lists_.store(true); }
    void restore_defaults(int section); // 0 all, 1 display, 2 system, 3 enhancements, 4 audio, 5 controls, 6 mods
    // Remapping: the next key (or gamepad button) pressed is bound to `control`.
    void begin_rebind(input::Control control, bool keyboard) {
        rebind_control_.store(static_cast<int>(control));
        rebind_keyboard_.store(keyboard);
    }
    void cancel_rebind() { rebind_control_.store(-1); }
    int rebinding() const { return rebind_control_.load(); }
    bool rebinding_keyboard() const { return rebind_keyboard_.load(); }
    void set_overlay_open(bool open);
    void toast(const std::string& text) { overlay_.toast(text); }

private:
    friend class Installer;
    void vblank(u64 field) override;
    bool frame_late(u64 field, u32 step, u32 steps) const override;
    bool create_window();
    void apply_display();
    void update_frame_rate();
    void apply_volume(const AudioSettings& audio);
    void apply_audio();
    void refresh_lists();
    void process_jobs();
    void handle_event(const SDL_Event& event, bool& quit);
    void update_cursor();
    void update_input();
    void start_game();
    void ee_main();
    void request_game_stop();
    void stop_game();
    void restart_game();
    int run_game_loop();
    int run_installer();
    void check_game_files();
    void save_settings_if_changed();
    // What the smoke test saw while the overlay was open (--smoke-overlay) and after a restart (--smoke-restart).
    struct OverlayCheck {
        double seconds = 0;
        u64 vblanks = 0, presents = 0, composed = 0;
    };
    struct RestartCheck {
        double at = -1;     // host seconds into the test (-1: no restart)
        u64 presents = 0;   // the game's presents before it
        double first_frame_ms = -1;
    };
    void write_smoke_report(int code, const std::string& screenshot, double rate, double seconds, double stop_ms,
                            const OverlayCheck& overlay, const RestartCheck& restart);

    AppOptions options_;
    Paths paths_;
    fs::path user_;
    std::mutex mutex_;
    Settings settings_, saved_settings_;
    bool settings_unread_ = false; // settings.json could not be read: it is set aside before the first save
    std::vector<mods::Package> packages_;
    mods::Result active_mods_;
    fs::path mod_module_;
    std::atomic<bool> open_mod_folder_{false};
    std::atomic<u32> settings_generation_{0};
    u32 applied_generation_ = 0;
    DisplaySettings applied_display_;
    bool display_applied_ = false;
    SDL_Window* window_ = nullptr;
    u64 last_mouse_activity_ms_ = 0;
    bool pad_neutral_ = false; // the last frame stored was the neutral one of the settings
    u16 pad_held_ = 0;         // what was down when they closed (input::withhold_held)
    std::atomic<u32> pixel_w_{0}, pixel_h_{0};
    std::atomic<bool> vsync_{true};
    std::atomic<u32> render_scale_{1};
    std::atomic<render::Filters> render_filters_{};
    std::atomic<u32> monitor_millihz_{0}, fps_millihz_{0};
    std::atomic<bool> quit_{false}, refresh_lists_{false}, restart_{false};
    std::atomic<int> rebind_control_{-1};
    std::atomic<bool> rebind_keyboard_{true};

    system::LivePad live_pad_;
    system::FramePacer pacer_;
    AudioOutput audio_;
    InputDevice input_;
    Captures captures_;
    Achievements achievements_;
    DiscordPresence discord_;
    Overlay overlay_;
    Presenter presenter_;

    std::thread ee_;
    void* next_device_ = nullptr; // the window's device for the next run's renderer (a restart); set before ee_ starts
    std::atomic<bool> ee_running_{false}, ee_done_{false};
    StopInfo stop_;
    GameStatus status_;
    std::vector<std::string> monitors_, audio_devices_;
    std::array<std::vector<memcard::SaveInfo>, memcard::kSlots> saves_;
    std::string card_message_;
    CardQuestion card_question_;
    bool card_question_new_ = false;
    std::mutex jobs_mutex_;
    std::deque<CardJob> jobs_;
    bool audio_ok_ = false;
};

} // namespace p3fes::ui
