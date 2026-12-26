#pragma once
// The settings overlay (DESIGN.txt section 11): Dear ImGui over the game, opened with F1 or the controller shortcut
// (the Guide button, or Back + Start + L1 + R1 together). It draws on the render thread, under App's lock, and also
// shows a game stop (a named stop of the guest) and short messages (a capture was written).

#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>

#include <d3d11.h>

#include "common/bytes.h"
#include "ui/achievements.h"
#include "ui/imgui_host.h"

union SDL_Event;

namespace p3fes::ui {

class App;

class Overlay {
public:
    explicit Overlay(App& app) : app_(app) {}
    ~Overlay() { shutdown(); }

    bool is_open() const { return open_.load(); }
    void set_open(bool open) { open_.store(open); }
    void set_stop_visible(bool visible) { stop_visible_.store(visible); }
    enum class RestartStage { None, Stopping, LoadingMods, BuildingMods, Starting };
    void set_restart(RestartStage stage, int percent = 0) {
        build_percent_.store(percent);
        restart_stage_.store(stage);
    }
    RestartStage restart_stage() const { return restart_stage_.load(); }
    bool restarting() const { return restart_stage() != RestartStage::None; }
    void select_tab(int index) {
        selected_tab_.store(index);
    } // the next frame shows this tab (0 Game files ... 9 Advanced)
    // A short message at the top of the window for a few seconds. Any thread.
    void toast(const std::string& text, bool open_cards = false);
    // Something is on screen that needs frames of its own whenever the game shows none (the boot, a load, a stop).
    bool wants_frames() const;

    // Under App's lock. render() draws nothing (and starts nothing) while the overlay has nothing to show.
    void render(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11RenderTargetView* target, u32 width,
                u32 height);
    bool wants_event() const { return is_open() || stop_visible_.load(); }
    bool wants_text() const { return is_open() && typing_.load(); }
    void process_event(const SDL_Event& event);
    void shutdown();

private:
    void draw_settings();
    void title_bar(float height, const char* what);
    void draw_stop();
    void draw_restart(RestartStage stage);
    void draw_toast();
    void draw_achievement();
    void draw_badge(const std::string& url, bool priority);
    void draw_stats();
    void tab_display();
    void tab_system();
    void tab_enhancements();
    void tab_audio();
    void tab_controls();
    void tab_cards();
    void tab_files();
    void tab_advanced();
    void tab_achievements();
    void tab_mods();

    App& app_;
    ImGuiHost host_;
    std::atomic<bool> open_{false}, stop_visible_{false};
    std::atomic<RestartStage> restart_stage_{RestartStage::None};
    std::atomic<int> build_percent_{0};
    std::atomic<int> selected_tab_{-1};
    int current_tab_ = -1; // the tab drawn last, -1 while the settings are closed (render thread)
    std::mutex toast_mutex_;
    std::string toast_;
    bool toast_opens_cards_ = false;
    std::atomic<unsigned long long> toast_until_ms_{0};
    std::atomic<unsigned long long> achievement_until_ms_{0};
    bool preview_achievement_ = false;
    Achievements::Notice notice_;
    std::unordered_map<std::string, Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>> badges_;
    std::atomic<bool> typing_{false};
    bool pad_muted_ = false; // render thread: no gamepad navigation while a button is being bound
    char username_[128]{}, password_[512]{};
    bool remember_ = false, show_earned_ = true;
    std::string confirm_delete_, confirm_name_; // the save Delete asks about: its folder and what the list calls it
    int confirm_slot_ = 0;
};

} // namespace p3fes::ui
