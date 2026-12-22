#include "ui/input_device.h"

#include <SDL3/SDL.h>

namespace p3fes::ui {

// The numbers input_map.h uses are SDL3's own.
static_assert(SDL_GAMEPAD_BUTTON_SOUTH == input::sdl::kButtonSouth &&
              SDL_GAMEPAD_BUTTON_EAST == input::sdl::kButtonEast &&
              SDL_GAMEPAD_BUTTON_WEST == input::sdl::kButtonWest &&
              SDL_GAMEPAD_BUTTON_NORTH == input::sdl::kButtonNorth);
static_assert(SDL_GAMEPAD_BUTTON_BACK == input::sdl::kButtonBack &&
              SDL_GAMEPAD_BUTTON_GUIDE == input::sdl::kButtonGuide &&
              SDL_GAMEPAD_BUTTON_START == input::sdl::kButtonStart &&
              SDL_GAMEPAD_BUTTON_LEFT_STICK == input::sdl::kButtonLeftStick &&
              SDL_GAMEPAD_BUTTON_RIGHT_STICK == input::sdl::kButtonRightStick);
static_assert(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER == input::sdl::kButtonLeftShoulder &&
              SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER == input::sdl::kButtonRightShoulder &&
              SDL_GAMEPAD_BUTTON_DPAD_UP == input::sdl::kButtonDpadUp &&
              SDL_GAMEPAD_BUTTON_DPAD_DOWN == input::sdl::kButtonDpadDown &&
              SDL_GAMEPAD_BUTTON_DPAD_LEFT == input::sdl::kButtonDpadLeft &&
              SDL_GAMEPAD_BUTTON_DPAD_RIGHT == input::sdl::kButtonDpadRight);
static_assert(SDL_GAMEPAD_BUTTON_COUNT == input::sdl::kButtonCount && SDL_GAMEPAD_BUTTON_COUNT <= 32);
static_assert(SDL_GAMEPAD_AXIS_LEFTX == input::sdl::kAxisLeftX && SDL_GAMEPAD_AXIS_LEFTY == input::sdl::kAxisLeftY &&
              SDL_GAMEPAD_AXIS_RIGHTX == input::sdl::kAxisRightX &&
              SDL_GAMEPAD_AXIS_RIGHTY == input::sdl::kAxisRightY &&
              SDL_GAMEPAD_AXIS_LEFT_TRIGGER == input::sdl::kAxisLeftTrigger &&
              SDL_GAMEPAD_AXIS_RIGHT_TRIGGER == input::sdl::kAxisRightTrigger &&
              SDL_GAMEPAD_AXIS_COUNT == input::sdl::kAxisCount);
static_assert(SDL_SCANCODE_COUNT == input::sdl::kScancodeCount);
static_assert(SDL_SCANCODE_A == input::sdl::kA && SDL_SCANCODE_W == input::sdl::kW &&
              SDL_SCANCODE_X == input::sdl::kX && SDL_SCANCODE_RETURN == input::sdl::kReturn &&
              SDL_SCANCODE_BACKSPACE == input::sdl::kBackspace && SDL_SCANCODE_UP == input::sdl::kUp &&
              SDL_SCANCODE_LEFT == input::sdl::kLeft && SDL_SCANCODE_DOWN == input::sdl::kDown &&
              SDL_SCANCODE_RIGHT == input::sdl::kRight && SDL_SCANCODE_LEFTBRACKET == input::sdl::kLeftBracket &&
              SDL_SCANCODE_RIGHTBRACKET == input::sdl::kRightBracket && SDL_SCANCODE_I == input::sdl::kI &&
              SDL_SCANCODE_J == input::sdl::kJ && SDL_SCANCODE_K == input::sdl::kK &&
              SDL_SCANCODE_L == input::sdl::kL && SDL_SCANCODE_Q == input::sdl::kQ &&
              SDL_SCANCODE_E == input::sdl::kE && SDL_SCANCODE_C == input::sdl::kC &&
              SDL_SCANCODE_V == input::sdl::kV && SDL_SCANCODE_Z == input::sdl::kZ &&
              SDL_SCANCODE_F == input::sdl::kF && SDL_SCANCODE_R == input::sdl::kR &&
              SDL_SCANCODE_D == input::sdl::kD && SDL_SCANCODE_S == input::sdl::kS &&
              SDL_SCANCODE_SPACE == input::sdl::kSpace);
static_assert(SDL_SCANCODE_ESCAPE == input::sdl::kEscape && SDL_SCANCODE_F1 == input::sdl::kF1 &&
              SDL_SCANCODE_F3 == input::sdl::kF3 && SDL_SCANCODE_F9 == input::sdl::kF9 &&
              SDL_SCANCODE_F10 == input::sdl::kF10 && SDL_SCANCODE_F11 == input::sdl::kF11);

void InputDevice::init() { open_first(); }

void InputDevice::shutdown() {
    if (gamepad_) {
        SDL_RumbleGamepad(gamepad_, 0, 0, 0);
        SDL_CloseGamepad(gamepad_);
        gamepad_ = nullptr;
    }
}

void InputDevice::open_first() {
    if (gamepad_) return;
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    for (int i = 0; ids && i < count && !gamepad_; ++i) {
        gamepad_ = SDL_OpenGamepad(ids[i]);
        if (gamepad_) {
            const char* n = SDL_GetGamepadName(gamepad_);
            name_ = n ? n : "gamepad";
        }
    }
    SDL_free(ids);
}

bool InputDevice::handle_event(const SDL_Event& e) {
    switch (e.type) {
    case SDL_EVENT_KEY_DOWN:
        if (!e.key.repeat && e.key.scancode < SDL_SCANCODE_COUNT) keys_.set(static_cast<size_t>(e.key.scancode));
        return true;
    case SDL_EVENT_KEY_UP:
        if (e.key.scancode < SDL_SCANCODE_COUNT) keys_.reset(static_cast<size_t>(e.key.scancode));
        return true;
    case SDL_EVENT_WINDOW_FOCUS_LOST: keys_.reset(); return false;
    case SDL_EVENT_GAMEPAD_ADDED: open_first(); return true;
    case SDL_EVENT_GAMEPAD_REMOVED:
        if (gamepad_ && SDL_GetGamepadID(gamepad_) == e.gdevice.which) {
            SDL_CloseGamepad(gamepad_);
            gamepad_ = nullptr;
            name_.clear();
            open_first();
        }
        return true;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        if (e.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) guide_pressed_ = true;
        return true;
    default: return false;
    }
}

input::Snapshot InputDevice::snapshot() const {
    input::Snapshot s;
    s.keys = keys_;
    if (gamepad_) {
        s.gamepad = true;
        for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT; ++i)
            if (SDL_GetGamepadButton(gamepad_, static_cast<SDL_GamepadButton>(i)))
                s.buttons.set(static_cast<size_t>(i));
        for (int i = 0; i < SDL_GAMEPAD_AXIS_COUNT; ++i)
            s.axes[static_cast<size_t>(i)] = SDL_GetGamepadAxis(gamepad_, static_cast<SDL_GamepadAxis>(i));
    }
    return s;
}

void InputDevice::set_rumble(input::Rumble r) {
    if (!gamepad_) return;
    const unsigned long long now = SDL_GetTicks();
    // Resend while it runs (the effect has a duration) and when it changes.
    if (r == rumble_ && (r.small_motor == 0 && r.large_motor == 0 ? true : now - rumble_sent_ms_ < 150)) return;
    rumble_ = r;
    rumble_sent_ms_ = now;
    SDL_RumbleGamepad(gamepad_, r.large_motor, r.small_motor, 300);
}

bool InputDevice::overlay_shortcut() {
    bool fire = guide_pressed_;
    guide_pressed_ = false;
    if (gamepad_) {
        const bool chord = SDL_GetGamepadButton(gamepad_, SDL_GAMEPAD_BUTTON_BACK) &&
                           SDL_GetGamepadButton(gamepad_, SDL_GAMEPAD_BUTTON_START) &&
                           SDL_GetGamepadButton(gamepad_, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) &&
                           SDL_GetGamepadButton(gamepad_, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
        if (chord && !chord_held_) fire = true;
        chord_held_ = chord;
    }
    return fire;
}

} // namespace p3fes::ui
