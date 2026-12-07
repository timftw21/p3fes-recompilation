#pragma once
// The host's keyboard and gamepad as SDL3 reports them (DESIGN.txt section 11), turned into the pure `input::Snapshot`
// the mapping code in input_map.h understands. SDL thread only.

#include <string>

#include "ui/input_map.h"

union SDL_Event;
struct SDL_Gamepad;

namespace p3fes::ui {

class InputDevice {
public:
    ~InputDevice() { shutdown(); }
    void init();
    void shutdown();
    // Key and gamepad events; false for any other.
    bool handle_event(const SDL_Event& event);
    void clear_keys() { keys_.reset(); }

    input::Snapshot snapshot() const;
    bool gamepad_connected() const { return gamepad_ != nullptr; }
    const std::string& gamepad_name() const { return name_; }

    // Drives the rumble motors (strengths 0-0xFFFF as the game asked, already scaled by the player's strength).
    void set_rumble(input::Rumble rumble);
    // The controller shortcut for the overlay: the Guide button, or Back + Start + L1 + R1 together (for pads
    // without a Guide button). True once per press.
    bool overlay_shortcut();

private:
    void open_first();
    SDL_Gamepad* gamepad_ = nullptr;
    std::string name_;
    std::bitset<input::sdl::kScancodeCount> keys_;
    input::Rumble rumble_{};
    unsigned long long rumble_sent_ms_ = 0;
    bool chord_held_ = false, guide_pressed_ = false;
};

} // namespace p3fes::ui
