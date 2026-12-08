#pragma once
// Scripted input for `p3fes-tool run --input <file>` (DESIGN.txt section 8): port 1's DualShock 2 follows a small text
// script, so a headless run can get past the title screen. One command per line; `#` starts a comment; frames count
// the presents (frame N is the frame the Nth present shows, so a command at frame 1 is seen by the game's first reads).
//
//   <frame> press <button> [<button>...] [for <N> [frames]]   the buttons are down for N frames (default 3)
//   <frame> hold <button> [<button>...]                       down until a `release`
//   <frame> release <button> [<button>...]                    (or `release all`)
//   <frame> stick <lx|ly|rx|ry> <0-255>                       an analog axis from that frame on (0x80 is the centre)
//   <frame> stick <left|right> <x> <y>                        both axes of a stick
//
// Buttons: up down left right cross circle square triangle l1 l2 l3 r1 r2 r3 start select (any case).

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "common/bytes.h"

namespace p3fes::system {

// libpad's button word (PS2SDK libpad: PAD_SELECT 0x0001 ... PAD_SQUARE 0x8000), a 1 for a button that is down.
namespace pad_button {
constexpr u16 Select = 0x0001, L3 = 0x0002, R3 = 0x0004, Start = 0x0008, Up = 0x0010, Right = 0x0020, Down = 0x0040,
              Left = 0x0080, L2 = 0x0100, R2 = 0x0200, L1 = 0x0400, R1 = 0x0800, Triangle = 0x1000, Circle = 0x2000,
              Cross = 0x4000, Square = 0x8000;
}

class InputScript {
public:
    // Parses the script's text. On an error returns an empty script and sets `error` (line number and reason).
    static InputScript parse(std::string_view text, std::string& error);

    // The buttons down at `frame` (a bit set per button in libpad's word) and the four analog axes
    // {right X, right Y, left X, left Y} (the order of the bytes of a pad frame from byte 4 on).
    u16 buttons(u64 frame) const;
    std::array<u8, 4> sticks(u64 frame) const;
    bool empty() const { return events_.empty(); }
    size_t size() const { return events_.size(); }
    u64 last_frame() const;

private:
    enum class Op : u8 { Press, Hold, Release, Axis };
    struct Event {
        u64 frame = 0;
        Op op = Op::Press;
        u16 mask = 0;              // the buttons (Press, Hold, Release)
        u64 duration = 0;          // Press: frames
        u8 axis = 0, value = 0x80; // Axis: 0 rx, 1 ry, 2 lx, 3 ly
    };
    std::vector<Event> events_; // sorted by frame, in file order for ties
};

} // namespace p3fes::system
