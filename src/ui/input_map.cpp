#include "ui/input_map.h"

#include <algorithm>
#include <cmath>

namespace p3fes::input {

namespace {

constexpr size_t index_of(Control c) { return static_cast<size_t>(c); }

} // namespace

Bindings default_bindings() {
    Bindings b;
    const auto set = [&](Control c, int key, int button = -1, int axis = -1) {
        b.controls[index_of(c)] = Binding{key, button, axis};
    };
    // The controller: the DualShock layout on SDL's positions (south is Cross).
    set(Control::Cross, sdl::kX, sdl::kButtonSouth);
    set(Control::Circle, sdl::kV, sdl::kButtonEast);
    set(Control::Square, sdl::kZ, sdl::kButtonWest);
    set(Control::Triangle, sdl::kC, sdl::kButtonNorth);
    set(Control::L1, sdl::kQ, sdl::kButtonLeftShoulder);
    set(Control::R1, sdl::kE, sdl::kButtonRightShoulder);
    set(Control::L2, sdl::kLeftBracket, -1, sdl::kAxisLeftTrigger);
    set(Control::R2, sdl::kRightBracket, -1, sdl::kAxisRightTrigger);
    set(Control::L3, sdl::kF, sdl::kButtonLeftStick);
    set(Control::R3, sdl::kR, sdl::kButtonRightStick);
    set(Control::Start, sdl::kReturn, sdl::kButtonStart);
    set(Control::Select, sdl::kBackspace, sdl::kButtonBack);
    set(Control::Up, sdl::kUp, sdl::kButtonDpadUp);
    set(Control::Down, sdl::kDown, sdl::kButtonDpadDown);
    set(Control::Left, sdl::kLeft, sdl::kButtonDpadLeft);
    set(Control::Right, sdl::kRight, sdl::kButtonDpadRight);
    set(Control::LeftStickUp, sdl::kW);
    set(Control::LeftStickDown, sdl::kS);
    set(Control::LeftStickLeft, sdl::kA);
    set(Control::LeftStickRight, sdl::kD);
    set(Control::RightStickUp, sdl::kI);
    set(Control::RightStickDown, sdl::kK);
    set(Control::RightStickLeft, sdl::kJ);
    set(Control::RightStickRight, sdl::kL);
    return b;
}

namespace {

bool key_down(const Snapshot& s, int key) {
    return key > 0 && key < sdl::kScancodeCount && s.keys.test(static_cast<size_t>(key));
}

bool control_down(const Binding& b, const Snapshot& s) {
    if (key_down(s, b.key)) return true;
    if (s.gamepad) {
        if (b.button >= 0 && b.button < static_cast<int>(s.buttons.size()) &&
            s.buttons.test(static_cast<size_t>(b.button)))
            return true;
        if (b.trigger_axis >= 0 && b.trigger_axis < sdl::kAxisCount &&
            s.axes[static_cast<size_t>(b.trigger_axis)] > kTriggerPull)
            return true;
    }
    return false;
}

// A stick axis pair after a radial dead zone, scaled to 0-255 with 0x80 the centre.
//
// A host stick is a round gate: a full diagonal push reads about (0.707, 0.707), or a little less, so a mapping
// that keeps the circle never lets a diagonal pass 0x26/0xDA. A DualShock 2 reads each axis on its own, its gate
// is square-ish, and a full diagonal reaches (or nearly reaches) 0x00/0xFF on both axes. The game depends on
// that: its field mover (guest 0x001e05b0, knowledge/iop_services.md S-PAD-LIVE) runs only when the length of
// (x - 128, y - 128) is at least 125, which a round-gate diagonal never reaches, so the protagonist walked.
// So after the dead zone the circle is stretched radially onto the square: the magnitude (0 at the dead zone,
// 1 at the full radius) becomes the larger of the two axes' deflections, and the direction is kept. A cardinal
// push is untouched (the factor is 1), a full diagonal gives (1, 1), and along any direction the result grows
// with the magnitude. It is the radial map 1 / max(|cos t|, |sin t|), cheap (one square root and one divide).
//
// A DualShock 2's axes also saturate before the stick meets its gate, and the game runs only from a length of 125
// of 128 (a cardinal byte of 0xFD), so the outer 5% of the host travel reads as full: the magnitude reaches 1 at
// kOuterEdge. A pad that stops a little short of its gate (worn, or a low-travel stick) still runs; a cardinal push
// runs from about 93% of the travel with the default dead zone.
constexpr float kOuterEdge = 0.95f; // above the largest dead zone (0.9)

void stick(float x, float y, float dead_zone, u8& out_x, u8& out_y) {
    const float length = std::sqrt(x * x + y * y);
    if (length <= dead_zone) {
        out_x = out_y = 0x80;
        return;
    }
    const float magnitude = std::min(1.0f, (length - dead_zone) / (kOuterEdge - dead_zone));
    // length * max(|cos t|, |sin t|) is the larger axis, and it is positive because length > dead_zone >= 0.
    const float scaled = magnitude / std::max(std::fabs(x), std::fabs(y));
    const auto to_byte = [](float v) {
        return static_cast<u8>(std::clamp(std::lround(128.0f + v * 128.0f), 0l, 255l));
    };
    out_x = to_byte(x * scaled);
    out_y = to_byte(y * scaled);
}

float axis_value(const Snapshot& s, int axis) {
    const float v = static_cast<float>(s.axes[static_cast<size_t>(axis)]);
    return std::clamp(v >= 0 ? v / 32767.0f : v / 32768.0f, -1.0f, 1.0f);
}

} // namespace

PadFrame compute_frame(const Bindings& bindings, const Snapshot& snapshot, float dead_zone) {
    PadFrame f;
    dead_zone = std::clamp(dead_zone, 0.0f, 0.9f);
    for (size_t i = 0; i < kButtonCount; ++i)
        if (control_down(bindings.controls[i], snapshot)) f.buttons |= static_cast<u16>(1u << i);
    // Pressure: the DualShock 2 reports 0xFF for a button pressed fully (a digital source is always full).
    constexpr Control kPressureOrder[12] = {Control::Right,    Control::Left,   Control::Up,    Control::Down,
                                            Control::Triangle, Control::Circle, Control::Cross, Control::Square,
                                            Control::L1,       Control::R1,     Control::L2,    Control::R2};
    for (size_t i = 0; i < 12; ++i)
        if (f.buttons & (1u << index_of(kPressureOrder[i]))) f.pressure[i] = 0xFF;

    float lx = 0, ly = 0, rx = 0, ry = 0;
    if (snapshot.gamepad) {
        lx = axis_value(snapshot, sdl::kAxisLeftX), ly = axis_value(snapshot, sdl::kAxisLeftY);
        rx = axis_value(snapshot, sdl::kAxisRightX), ry = axis_value(snapshot, sdl::kAxisRightY);
    }
    const auto pressed = [&](Control c) { return key_down(snapshot, bindings.controls[index_of(c)].key); };
    // A key moves a stick all the way (and a gamepad's own deflection counts when it is bigger).
    const auto digital = [&](Control negative, Control positive, float analog) {
        float v = analog;
        if (pressed(negative)) v = -1.0f;
        if (pressed(positive)) v = pressed(negative) ? 0.0f : 1.0f;
        return v;
    };
    lx = digital(Control::LeftStickLeft, Control::LeftStickRight, lx);
    ly = digital(Control::LeftStickUp, Control::LeftStickDown, ly);
    rx = digital(Control::RightStickLeft, Control::RightStickRight, rx);
    ry = digital(Control::RightStickUp, Control::RightStickDown, ry);
    stick(rx, ry, dead_zone, f.axes[0], f.axes[1]);
    stick(lx, ly, dead_zone, f.axes[2], f.axes[3]);
    return f;
}

void withhold_held(PadFrame& f, u16& held) {
    held &= f.buttons;
    f.buttons &= static_cast<u16>(~held);
}

u64 pack_frame(const PadFrame& f) {
    return static_cast<u64>(f.buttons) | static_cast<u64>(f.axes[0]) << 16 | static_cast<u64>(f.axes[1]) << 24 |
           static_cast<u64>(f.axes[2]) << 32 | static_cast<u64>(f.axes[3]) << 40;
}

PadFrame unpack_frame(u64 p) {
    PadFrame f;
    f.buttons = static_cast<u16>(p & 0xFFFF);
    for (size_t i = 0; i < 4; ++i) f.axes[i] = static_cast<u8>((p >> (16 + 8 * i)) & 0xFF);
    constexpr Control kPressureOrder[12] = {Control::Right,    Control::Left,   Control::Up,    Control::Down,
                                            Control::Triangle, Control::Circle, Control::Cross, Control::Square,
                                            Control::L1,       Control::R1,     Control::L2,    Control::R2};
    for (size_t i = 0; i < 12; ++i)
        if (f.buttons & (1u << index_of(kPressureOrder[i]))) f.pressure[i] = 0xFF;
    return f;
}

Control assign_key(Bindings& b, Control control, int scancode) {
    Control taken = Control::Count;
    for (size_t i = 0; i < kControlCount; ++i)
        if (i != index_of(control) && scancode != 0 && b.controls[i].key == scancode) {
            b.controls[i].key = 0;
            taken = static_cast<Control>(i);
        }
    b.controls[index_of(control)].key = scancode;
    return taken;
}

Control assign_button(Bindings& b, Control control, int button) {
    Control taken = Control::Count;
    for (size_t i = 0; i < kControlCount; ++i)
        if (i != index_of(control) && button >= 0 && b.controls[i].button == button) {
            b.controls[i].button = -1;
            taken = static_cast<Control>(i);
        }
    b.controls[index_of(control)].button = button;
    b.controls[index_of(control)].trigger_axis = -1; // a button replaces a trigger
    return taken;
}

Control assign_trigger(Bindings& b, Control control, int axis) {
    Control taken = Control::Count;
    for (size_t i = 0; i < kControlCount; ++i)
        if (i != index_of(control) && axis >= 0 && b.controls[i].trigger_axis == axis) {
            b.controls[i].trigger_axis = -1;
            taken = static_cast<Control>(i);
        }
    b.controls[index_of(control)].trigger_axis = axis;
    b.controls[index_of(control)].button = -1; // a trigger replaces a button
    return taken;
}

bool reserved_key(int scancode) {
    return scancode == sdl::kEscape || scancode == sdl::kF1 || scancode == sdl::kF3 || scancode == sdl::kF9 ||
           scancode == sdl::kF10 || scancode == sdl::kF11;
}

void clear_key(Bindings& b, Control control) { b.controls[index_of(control)].key = 0; }
void clear_button(Bindings& b, Control control) {
    b.controls[index_of(control)].button = -1;
    b.controls[index_of(control)].trigger_axis = -1;
}

std::string_view control_name(Control control, bool ps) {
    static constexpr std::string_view kPlayStation[kControlCount] = {"Select",
                                                                     "L3",
                                                                     "R3",
                                                                     "Start",
                                                                     "Up",
                                                                     "Right",
                                                                     "Down",
                                                                     "Left",
                                                                     "L2",
                                                                     "R2",
                                                                     "L1",
                                                                     "R1",
                                                                     "Triangle",
                                                                     "Circle",
                                                                     "Cross",
                                                                     "Square",
                                                                     "Left stick up",
                                                                     "Left stick down",
                                                                     "Left stick left",
                                                                     "Left stick right",
                                                                     "Right stick up",
                                                                     "Right stick down",
                                                                     "Right stick left",
                                                                     "Right stick right"};
    static constexpr std::string_view kPositional[kControlCount] = {
        "Back",           "Left stick click", "Right stick click", "Start",
        "D-pad up",       "D-pad right",      "D-pad down",        "D-pad left",
        "Left trigger",   "Right trigger",    "Left bumper",       "Right bumper",
        "North face",     "East face",        "South face",        "West face",
        "Left stick up",  "Left stick down",  "Left stick left",   "Left stick right",
        "Right stick up", "Right stick down", "Right stick left",  "Right stick right"};
    const size_t i = index_of(control);
    if (i >= kControlCount) return "?";
    return ps ? kPlayStation[i] : kPositional[i];
}

std::string_view button_name(int button, bool ps) {
    switch (button) {
    case sdl::kButtonSouth: return ps ? "Cross" : "South (A)";
    case sdl::kButtonEast: return ps ? "Circle" : "East (B)";
    case sdl::kButtonWest: return ps ? "Square" : "West (X)";
    case sdl::kButtonNorth: return ps ? "Triangle" : "North (Y)";
    case sdl::kButtonBack: return ps ? "Select" : "Back";
    case sdl::kButtonGuide: return "Guide";
    case sdl::kButtonStart: return "Start";
    case sdl::kButtonLeftStick: return ps ? "L3" : "Left stick click";
    case sdl::kButtonRightStick: return ps ? "R3" : "Right stick click";
    case sdl::kButtonLeftShoulder: return ps ? "L1" : "Left bumper";
    case sdl::kButtonRightShoulder: return ps ? "R1" : "Right bumper";
    case sdl::kButtonDpadUp: return "D-pad up";
    case sdl::kButtonDpadDown: return "D-pad down";
    case sdl::kButtonDpadLeft: return "D-pad left";
    case sdl::kButtonDpadRight: return "D-pad right";
    default: return button < 0 ? "none" : "other";
    }
}

std::string_view axis_name(int axis) {
    switch (axis) {
    case sdl::kAxisLeftTrigger: return "Left trigger";
    case sdl::kAxisRightTrigger: return "Right trigger";
    default: return "none";
    }
}

Rumble rumble_from_actuators(const u8 align[6], const u8 actuator[6], float strength) {
    strength = std::clamp(strength, 0.0f, 1.0f);
    Rumble r;
    for (size_t i = 0; i < 6; ++i) {
        if (align[i] == 0) { // the small motor is on or off: bit 0 of its byte
            if (actuator[i] & 1) r.small_motor = static_cast<u16>(std::lround(65535.0f * strength));
        } else if (align[i] == 1) { // the large motor runs at 0-255
            r.large_motor = static_cast<u16>(std::lround(actuator[i] * 257.0f * strength));
        }
    }
    return r;
}

} // namespace p3fes::input
