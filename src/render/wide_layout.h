#pragma once
// The renderer collects each run of 2D draws into a display buffer and places them together (R-WIDE).
// `run --selftest render` checks layouts from the dormitory, Tartarus, full-screen art and a battle.
//
// The game draws its HUD, menus and text boxes as runs of 2D draws, a run ended by a clear, 3D, a present or a draw into
// another target. In a run:
//  - Screen fills, grids and horizontal rules have their own placement. Group the remaining untextured draws
//    among themselves first to find tiled backdrops and bands behind the HUD.
//  - Draws in the same layer whose boxes touch join directly or through others into an element:
//    a text box's frame pieces, its glyphs and icons, a party panel. Allow spaces within control rows and columns.
//  - Screen reads and their alpha masks form a separate layer. Each tall, clipped image also has its own layer, so
//    pieces of one portrait stay together without pulling the controls drawn over it along.
//  - Movies fit, layered menu backgrounds fill the picture and other full-width artwork stays centred.
//  - Controls over a sidebar use the nearer edge. Clipped elements follow their edge. Otherwise an element in an
//    outer third reaching within an eighth of that edge goes there, and the rest stay in the middle of the 4:3 area.

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>
#include <unordered_map>
#include <vector>

#include "common/bytes.h"

namespace p3fes::render::wide {

enum Anchor : u8 { kNone = 0, kWide, kLeft, kMiddle, kRight, kCover, kMovie, kPosition };

struct Draw {
    float x0 = 0, x1 = 0, y0 = 0, y1 = 0; // the vertices' box in the GS's window pixels
    u32 texture = 0;           // zero for untextured draws
    bool reads_screen = false; // its texture is a display buffer or a copy of one
    bool depth_only = false;   // a transparent depth mask follows the artwork it clips
    bool alpha_only = false;   // the Dark Hour writes a mask before blending a screen copy over it
    bool grid = false;         // the image is deformed by a mesh of 2D triangles
    bool wipe = false;         // a flat fill that replaces depth unconditionally
    bool strip = false;        // a horizontal fill stretched from a single texture column
    bool controls = false;     // an independent menu of controls, separate from the backdrop and dialogue
    float plane = 0;           // depth of a depth-tested overlay with depth writes disabled
    u32 owner = 0;             // function drawing a group of foreground triangles
    bool background = false;   // the back plane of a layered 2D menu
    bool transparent = false;  // a hidden control cannot connect two visible widgets
    Anchor anchor = kNone;     // known at recording time for movies, menu panels and projected markers, otherwise set below
    float origin_x = 0;        // kPosition: place this x on the wide display and keep offsets from it unchanged

    bool screen_layer() const { return reads_screen || alpha_only; }
};

inline constexpr float kSlack = 6.0f;     // the gap two draws of one element may have between them
inline constexpr size_t kLargestRun = 1024; // a longer run is placed in the middle as a whole

// Complete the placement of a freshly collected run.
inline void place_run(std::span<Draw> run, float W, float H, bool sidebar = false) {
    const size_t n = run.size();
    if (n == 0) return;
    if (n > kLargestRun) {
        for (Draw& d : run)
            if (!d.anchor) d.anchor = d.screen_layer() ? kWide : kMiddle;
        return;
    }
    std::vector<size_t> parent(n);
    const auto find = [&](size_t i) {
        while (parent[i] != i) i = parent[i] = parent[parent[i]];
        return i;
    };
    const auto touching = [](const Draw& a, const Draw& b) {
        const float dx = std::max(a.x0 - b.x1, b.x0 - a.x1), dy = std::max(a.y0 - b.y1, b.y0 - a.y1);
        if (dx <= kSlack && dy <= kSlack) return true;
        if (!a.controls || !b.controls || !a.texture || !b.texture) return false;
        // Keep aligned prompts and numbers one character space apart on the same row. Repeated
        // cells in a column (the equipment comparison) can have a label between them.
        const float height = std::min(a.y1 - a.y0, b.y1 - b.y0);
        if (dy > kSlack)
            return a.texture == b.texture && a.x0 == b.x0 && a.x1 == b.x1 && dy <= height + kSlack;
        return dx <= height && std::abs((a.y0 + a.y1) - (b.y0 + b.y1)) <= 2 * kSlack;
    };
    struct Box {
        float x0 = std::numeric_limits<float>::max(), x1 = std::numeric_limits<float>::lowest();
        float y0 = std::numeric_limits<float>::max(), y1 = std::numeric_limits<float>::lowest();
        size_t last = 0;
        bool screen = false;
    };
    const auto boxes_of = [&](auto&& member) {
        std::unordered_map<size_t, Box> boxes;
        for (size_t i = 0; i < n; ++i) {
            if (!member(i)) continue;
            Box& b = boxes[find(i)];
            b.x0 = std::min(b.x0, run[i].x0), b.x1 = std::max(b.x1, run[i].x1);
            b.y0 = std::min(b.y0, run[i].y0), b.y1 = std::max(b.y1, run[i].y1);
            b.last = i;
            b.screen |= run[i].reads_screen;
        }
        return boxes;
    };

    // A fill must not join everything drawn over it, even if both use the same kind of primitive (the loading
    // card and its background). A full-width text panel instead keeps its contents centred as text appears.
    const auto across = [W](const auto& b) { return b.x0 <= 1 && b.x1 >= W - 1; };
    const auto panel = [&](const Draw& d) { return !d.texture && !d.depth_only && !d.screen_layer() && across(d); };
    // The title and game select layer a moving background behind the logo and controls. Zoom all
    // parts of that background together, including pieces that don't reach the edges themselves.
    const bool layered = std::ranges::any_of(run, [&](const Draw& d) {
        return d.background && d.texture && across(d) && d.y0 <= 0 && d.y1 >= H;
    });
    bool composition = false;
    float top = 0, bottom = H;
    for (size_t i = 0; i < n; ++i) {
        Draw& d = run[i];
        // A centred table can have a full-width rule made of a narrow cap and
        // a repeated column. Keep the cap flush left. While the rule slides in,
        // map its moving end across the display until it reaches the far edge.
        if (i && (!d.anchor || d.anchor == kMiddle) && d.strip && d.x1 - d.x0 >= W - 1) {
            Draw& cap = run[i - 1];
            if (cap.anchor == d.anchor && cap.texture == d.texture && cap.x0 <= 0 &&
                cap.x1 == d.x0 && cap.y0 == d.y0 && cap.y1 == d.y1) {
                cap.anchor = kLeft;
                d.anchor = d.x1 < W ? kWide : kLeft;
            }
        }
        if (d.anchor || d.screen_layer()) continue;
        if (!layered && d.texture && !d.strip && across(d)) composition = true;
        if (layered && d.background) d.anchor = kCover;
        else if (d.transparent) d.anchor = kMiddle;
        else if (d.strip && d.x1 - d.x0 >= W - 1) {
            d.anchor = kLeft; // keep the cap's width
            if (d.y0 <= 0) top = std::max(top, d.y1);
            if (d.y1 >= H) bottom = std::min(bottom, d.y0);
        } else if (layered && d.x1 - d.x0 >= W - 1) d.anchor = kWide;
        else if ((!d.texture || d.grid) && across(d) && d.y0 <= 0 && d.y1 >= H) d.anchor = kWide;
        // A wipe reveals the overlay through the depth buffer. Keep the same transform throughout its slide.
        else if (d.wipe && !d.depth_only && d.y1 - d.y0 >= H) d.anchor = kWide;
    }
    // Full-width rules at both edges frame a single composition. Keep its contents together before
    // the side fades can pull apart the calendar's scrolling row of dates and moon phases.
    if (top > 0 && bottom < H) {
        for (Draw& d : run) {
            if (d.anchor || d.screen_layer()) continue;
            if (d.y0 >= top && d.y1 <= bottom) d.anchor = kMiddle;
            else if (!d.texture && d.y0 <= 0 && d.y1 >= H) {
                // Keep the fade's original width even where it meets the edge.
                d.anchor = kPosition;
                d.origin_x = W / 2;
            }
        }
    }
    const auto backdrop_part = [&](size_t i) {
        return !run[i].anchor && !run[i].texture && !run[i].depth_only && !run[i].screen_layer() && !across(run[i]);
    };
    for (size_t i = 0; i < n; ++i) parent[i] = i;
    for (size_t i = 0; i < n; ++i)
        for (size_t j = i + 1; j < n; ++j)
            if (backdrop_part(i) && backdrop_part(j) && run[i].plane == run[j].plane && touching(run[i], run[j]))
                parent[find(j)] = find(i);
    {
        const auto boxes = boxes_of(backdrop_part);
        for (size_t i = 0; i < n; ++i) {
            if (!backdrop_part(i)) continue;
            const Box& b = boxes.at(find(i));
            if (b.x1 - b.x0 <= W / 4) continue;
            // The two triangles of a rotating or sliding fill can cross opposite edges. Transform the whole
            // plane before clipping it, without moving the foreground ribbon on another plane.
            if (b.x0 < 0 && b.x1 > W) run[i].anchor = kWide;
            else if (composition || across(b)) run[i].anchor = kMiddle;
            else if (b.x0 <= 0) run[i].anchor = kLeft;
            else if (b.x1 >= W) run[i].anchor = kRight;
            else run[i].anchor = kMiddle;

            // The battle help band is drawn in pieces, followed immediately by its text and icon. Keep
            // that content with its band even when the command wheel overlaps it from below.
            if (i != b.last || b.x0 <= 0 || b.x1 >= W || b.x1 - b.x0 < W / 2) continue;
            for (size_t j = i + 1; j < n; ++j) {
                Draw& d = run[j];
                if (d.anchor || !d.texture || d.screen_layer() || d.x0 < b.x0 || d.x1 > b.x1 || d.y0 < b.y0 || d.y1 > b.y1) break;
                d.anchor = run[i].anchor;
            }
        }
    }

    // An overlap across layers says nothing about placement. The shadows move behind a dialogue portrait, and
    // the Command screen draws its Persona in two halves behind the protagonist, the menu and the status panels.
    const auto art_layer = [H](const Draw& d) {
        return d.y1 - d.y0 >= H / 2 && (d.y0 <= 0 || d.y1 >= H) ? d.texture : 0u;
    };
    const auto same_layer = [&](const Draw& a, const Draw& b) {
        if (a.screen_layer() || b.screen_layer()) return a.screen_layer() && b.screen_layer();
        // The moving shop background, its controls and the dialogue each have their own task. Battle
        // routines likewise own the enemy name and party portraits separately.
        if (a.controls != b.controls || (a.owner && b.owner && a.owner != b.owner)) return false;
        if (a.plane && b.plane && a.plane != b.plane) return false;
        // A HUD element crossing a panel's border (the date behind HELP) is not part of the panel.
        // The advance arrow bobs a few pixels across the HELP rule.
        if (panel(a)) return b.y0 >= a.y0 - kSlack && b.y1 <= a.y1 + kSlack;
        if (panel(b)) return a.y0 >= b.y0 - kSlack && a.y1 <= b.y1 + kSlack;
        return art_layer(a) == art_layer(b);
    };
    for (size_t i = 0; i < n; ++i) parent[i] = i;
    for (size_t i = 0; i < n; ++i) {
        if (run[i].anchor) continue;
        for (size_t j = i + 1; j < n; ++j)
            if (!run[j].anchor && touching(run[i], run[j]) && same_layer(run[i], run[j])) parent[find(j)] = find(i);
    }
    const auto boxes = boxes_of([&](size_t i) { return !run[i].anchor; });
    for (size_t i = 0; i < n; ++i) {
        if (run[i].anchor) continue;
        const Box& b = boxes.at(find(i));
        const float cx = (b.x0 + b.x1) * 0.5f;
        if (b.screen) run[i].anchor = kWide;
        else if (composition || across(b)) run[i].anchor = kMiddle;
        else if (layered && b.x1 - b.x0 < W) {
            // Menu sprites slide across the frame. Preserve their position within the space left after
            // subtracting the sprite's width, with the outer eighth at either end flush to that side.
            const float room = W - (b.x1 - b.x0);
            run[i].anchor = kPosition;
            run[i].origin_x = W * std::clamp((b.x0 - room / 8) / (room * 0.75f), 0.0f, 1.0f);
        }
        // The heading, status and button prompts slide in. Keep each on its side even during the slide.
        else if (sidebar && !art_layer(run[i])) run[i].anchor = cx < W / 2 ? kLeft : kRight;
        else if (b.x0 < 0 || (cx <= W / 3 && b.x0 <= W / 8)) run[i].anchor = kLeft;
        else if (b.x1 > W || (cx >= W * 2 / 3 && b.x1 >= W - W / 8)) run[i].anchor = kRight;
        else run[i].anchor = kMiddle;
    }
}

} // namespace p3fes::render::wide
