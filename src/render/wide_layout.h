#pragma once
// Widescreen's placement of the game's 2D (knowledge/render_rules.md R-WIDE) as a pure function: the renderer collects
// each run of 2D draws into a display buffer and asks where each draw goes; `run --selftest render` checks it on layouts
// taken from the game's own frames (the dormitory, Tartarus, the title, a battle).
//
// The game draws its HUD, menus and text boxes as runs of 2D draws, a run ended by a clear, 3D, a present or a draw into
// another target. In a run:
//  - Visible untextured draws are grouped among themselves first. A group that spans the display width (the game's dims, tiled
//    80 x 64 at a time, a fade) or is wider than a quarter of it (a text bar's band) is a backdrop: it stays in the 4:3
//    area's middle and never joins the HUD elements drawn over it.
//  - Every other draw joins those whose boxes touch (kSlack apart at most), directly or through others, into an element:
//    a text box's frame pieces, its glyphs and icons, a party panel.
//  - An element that reads the screen (a display buffer or a copy of one: the Dark Hour's shadows) is a screen effect,
//    drawn across the whole picture.
//  - A run with full-width art in it (a textured draw across the display, not a screen read: the title's layers) is one
//    composition, all of it in the middle.
//  - Any other element is anchored to the left edge when its middle lies in the display's left third and it reaches
//    within an eighth of the left edge, to the right edge likewise, else to the middle of the 4:3 area.

#include <algorithm>
#include <limits>
#include <span>
#include <unordered_map>
#include <vector>

#include "common/bytes.h"

namespace p3fes::render::wide {

enum Anchor : u8 { kNone = 0, kWide, kLeft, kMiddle, kRight };

struct Draw {
    float x0 = 0, x1 = 0, y0 = 0, y1 = 0; // the vertices' box in the GS's window pixels
    bool textured = false;
    bool reads_screen = false; // its texture is a display buffer or a copy of one
    bool depth_only = false;   // a transparent depth mask follows the artwork it clips
};

inline constexpr float kSlack = 6.0f;     // the gap two draws of one element may have between them
inline constexpr size_t kLargestRun = 1024; // a longer run is placed in the middle as a whole

// Writes each draw's anchor (anchors has one per draw).
inline void place_run(std::span<const Draw> run, float W, std::span<u8> anchors) {
    const size_t n = run.size();
    if (n == 0) return;
    if (n > kLargestRun) {
        std::ranges::fill(anchors, kMiddle);
        for (size_t i = 0; i < n; ++i)
            if (run[i].reads_screen) anchors[i] = kWide;
        return;
    }
    std::vector<size_t> parent(n);
    const auto find = [&](size_t i) {
        while (parent[i] != i) i = parent[i] = parent[parent[i]];
        return i;
    };
    const auto touching = [](const Draw& a, const Draw& b) {
        return a.x0 <= b.x1 + kSlack && a.x1 >= b.x0 - kSlack && a.y0 <= b.y1 + kSlack && a.y1 >= b.y0 - kSlack;
    };
    struct Box {
        float x0 = std::numeric_limits<float>::max(), x1 = std::numeric_limits<float>::lowest();
        bool screen = false;
    };
    const auto boxes_of = [&](auto&& member) {
        std::unordered_map<size_t, Box> boxes;
        for (size_t i = 0; i < n; ++i) {
            if (!member(i)) continue;
            Box& b = boxes[find(i)];
            b.x0 = std::min(b.x0, run[i].x0), b.x1 = std::max(b.x1, run[i].x1);
            b.screen |= run[i].reads_screen;
        }
        return boxes;
    };

    // Only visible untextured draws can form a backdrop.
    const auto backdrop_part = [&](size_t i) { return !run[i].textured && !run[i].depth_only; };
    for (size_t i = 0; i < n; ++i) parent[i] = i;
    for (size_t i = 0; i < n; ++i)
        for (size_t j = i + 1; j < n; ++j)
            if (backdrop_part(i) && backdrop_part(j) && touching(run[i], run[j])) parent[find(j)] = find(i);
    std::vector<bool> backdrop(n, false);
    {
        const auto boxes = boxes_of(backdrop_part);
        for (size_t i = 0; i < n; ++i) {
            if (!backdrop_part(i)) continue;
            const Box& b = boxes.at(find(i));
            backdrop[i] = (b.x0 <= 1.0f && b.x1 >= W - 1.0f) || b.x1 - b.x0 > W / 4;
        }
    }

    // Everything else: the elements.
    for (size_t i = 0; i < n; ++i) parent[i] = i;
    for (size_t i = 0; i < n; ++i) {
        if (backdrop[i]) continue;
        for (size_t j = i + 1; j < n; ++j)
            if (!backdrop[j] && touching(run[i], run[j])) parent[find(j)] = find(i);
    }
    const bool composition = std::ranges::any_of(
        run, [&](const Draw& d) { return d.textured && !d.reads_screen && d.x0 <= 1.0f && d.x1 >= W - 1.0f; });
    const auto boxes = boxes_of([&](size_t i) { return !backdrop[i]; });
    for (size_t i = 0; i < n; ++i) {
        if (backdrop[i]) {
            anchors[i] = run[i].reads_screen ? kWide : kMiddle;
            continue;
        }
        const Box& b = boxes.at(find(i));
        const float cx = (b.x0 + b.x1) * 0.5f;
        if (b.screen) anchors[i] = kWide;
        else if (composition || (b.x0 <= 1.0f && b.x1 >= W - 1.0f)) anchors[i] = kMiddle;
        else if (cx <= W / 3 && b.x0 <= W / 8) anchors[i] = kLeft;
        else if (cx >= W * 2 / 3 && b.x1 >= W - W / 8) anchors[i] = kRight;
        else anchors[i] = kMiddle;
    }
}

} // namespace p3fes::render::wide
