#pragma once
// The pure part of input (DESIGN.txt section 11): the DualShock 2's controls, the bindings of keyboard keys and
// gamepad buttons to them, remapping, and how a snapshot of the host's keyboard and gamepad becomes the pad frame
// libpad hands the game. Nothing here includes SDL: the numbers are SDL3's own (scancodes, gamepad buttons and axes),
// which the SDL side of src/ui/ asserts, so `run --selftest input` checks all of it without a window.

#include <array>
#include <bitset>
#include <string>
#include <string_view>

#include "common/bytes.h"

namespace p3fes::input {

// The 24 controls a binding can drive. The first 16 are libpad's button word in order (bit n of the word).
enum class Control : u8 {
    Select,
    L3,
    R3,
    Start,
    Up,
    Right,
    Down,
    Left,
    L2,
    R2,
    L1,
    R1,
    Triangle,
    Circle,
    Cross,
    Square,
    LeftStickUp,
    LeftStickDown,
    LeftStickLeft,
    LeftStickRight,
    RightStickUp,
    RightStickDown,
    RightStickLeft,
    RightStickRight,
    Count
};
inline constexpr size_t kControlCount = static_cast<size_t>(Control::Count);
inline constexpr size_t kButtonCount = 16;

// SDL3's numbers (SDL_GamepadButton, SDL_GamepadAxis and the scancodes the defaults use).
namespace sdl {
inline constexpr int kButtonSouth = 0, kButtonEast = 1, kButtonWest = 2, kButtonNorth = 3, kButtonBack = 4,
                     kButtonGuide = 5, kButtonStart = 6, kButtonLeftStick = 7, kButtonRightStick = 8,
                     kButtonLeftShoulder = 9, kButtonRightShoulder = 10, kButtonDpadUp = 11, kButtonDpadDown = 12,
                     kButtonDpadLeft = 13, kButtonDpadRight = 14, kButtonCount = 26;
inline constexpr int kAxisLeftX = 0, kAxisLeftY = 1, kAxisRightX = 2, kAxisRightY = 3, kAxisLeftTrigger = 4,
                     kAxisRightTrigger = 5, kAxisCount = 6;
inline constexpr int kScancodeCount = 512;
inline constexpr int kA = 4, kD = 7, kE = 8, kQ = 20, kS = 22, kW = 26, kC = 6, kX = 27, kZ = 29, kV = 25, kReturn = 40,
                     kSpace = 44, kRightShift = 229, kLeftShift = 225, kBackspace = 42, kTab = 43, kRight = 79,
                     kLeft = 80, kDown = 81, kUp = 82, kI = 12, kJ = 13, kK = 14, kL = 15, kU = 24, kO = 18, kF = 9,
                     kR = 21, kLeftBracket = 47, kRightBracket = 48, kEscape = 41, kF1 = 58, kF3 = 60, kF9 = 66,
                     kF10 = 67, kF11 = 68;
} // namespace sdl

// How far a trigger is pulled before it counts as pressed: half its travel.
inline constexpr int kTriggerPull = 16384;

// What drives one control. A key or a button of 0 / -1 means none; a trigger axis is for L2 and R2 on a gamepad.
struct Binding {
    int key = 0;           // an SDL scancode
    int button = -1;       // an SDL gamepad button
    int trigger_axis = -1; // an SDL gamepad axis read as a button (past half travel)
    bool operator==(const Binding&) const = default;
};

struct Bindings {
    std::array<Binding, kControlCount> controls{};
    bool operator==(const Bindings&) const = default;
};

Bindings default_bindings();

// What the host has down right now. Gamepad axes are SDL's: sticks -32768..32767, triggers 0..32767.
struct Snapshot {
    std::bitset<sdl::kScancodeCount> keys;
    std::bitset<32> buttons;
    std::array<s16, sdl::kAxisCount> axes{};
    bool gamepad = false;
};

// One frame of a DualShock 2: libpad's button word (a 1 for a button that is down) and the four axes in the order
// libpad reports them from byte 4 on: right X, right Y, left X, left Y (0x80 is the centre). The pressure bytes are
// the DualShock 2's pressure-sensitive buttons (right, left, up, down, triangle, circle, cross, square, L1, R1, L2,
// R2), 0xFF for a pressed button and 0 for a released one.
struct PadFrame {
    u16 buttons = 0;
    std::array<u8, 4> axes = {0x80, 0x80, 0x80, 0x80};
    std::array<u8, 12> pressure{};
    bool operator==(const PadFrame&) const = default;
};

// The stick radius below which a gamepad stick reads as centred (0 to 0.9 of full travel). Beyond it the deflection
// is rescaled to 0-1 (full from 95% of the travel) and the round host gate is stretched onto a DualShock 2's square one, so that a full diagonal
// reaches 0x00 / 0xFF on both axes (the game runs only from a stick length of 125 of 128; input_map.cpp, stick()).
PadFrame compute_frame(const Bindings& bindings, const Snapshot& snapshot, float dead_zone = 0.2f);

// The buttons that were down when the settings gave the pad back stay up for the game until each is let go, so the
// press that chose Resume is not one of the game's. `held` is what was down then, and loses each button at its release.
void withhold_held(PadFrame& frame, u16& held);

// The word and axes packed into one 64-bit value for the atomic the EE thread reads: buttons (a 1 for down) in
// bits 0-15, the four axes in bits 16-47.
u64 pack_frame(const PadFrame& frame);
PadFrame unpack_frame(u64 packed);
inline constexpr u64 kIdleFrame = 0x8080'8080ull << 16;

// ---- remapping ----
// Binds a key to a control; the key leaves any other control that had it. Returns that control, or Count.
Control assign_key(Bindings& bindings, Control control, int scancode);
Control assign_button(Bindings& bindings, Control control, int gamepad_button);
Control assign_trigger(Bindings& bindings, Control control, int gamepad_axis); // pulled past half its travel
// A key the program keeps for itself (Esc cancels a rebind; the others are the shortcuts of README.md, "Controls").
bool reserved_key(int scancode);
void clear_key(Bindings& bindings, Control control);
void clear_button(Bindings& bindings, Control control);

// ---- names ----
// Labels: PlayStation names ("Cross") or the position of the control on the pad ("South").
std::string_view control_name(Control control, bool playstation_labels);
std::string_view button_name(int gamepad_button, bool playstation_labels);
std::string_view axis_name(int gamepad_axis);

// The motors of a rumble request: libpad's actuator bytes with the alignment the game set (0 is the small motor,
// 1 the large one, 0xFF none), as the strengths the host's motors get (0 to 0xFFFF each) at a strength setting 0-1.
struct Rumble {
    u16 small_motor = 0, large_motor = 0;
    bool operator==(const Rumble&) const = default;
};
Rumble rumble_from_actuators(const u8 align[6], const u8 actuator[6], float strength);

} // namespace p3fes::input
