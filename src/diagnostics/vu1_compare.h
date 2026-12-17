#pragma once
// The comparison of the renderer's VU1 equivalent with the reference machine (p3fes-tool only; knowledge/vu1_programs.md,
// "The reference machine"). Each present, the draw list's meshes go through render/vu1_model.h (the C++ model of the
// vertex shader) to the GS vertex values the shader would give; every vertex the game's own microprograms kick in the
// reference machine is then matched to one of them by screen position, and colour, fog and the perspective divisor are
// compared. Kicks are matched against this frame's and the previous frame's meshes (the queue may send a frame's packets
// after its present).

#include <array>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/json.h"
#include "diagnostics/vu1_machine.h"
#include "system/draw_list.h"

namespace p3fes::vu1check {

inline constexpr u32 kVariants = 2;

class Compare {
public:
    // Only presents from `from` on are compared, and with `every`, only `length` presents in each `every` (a sample); the
    // draw lists outside are not even modelled, which is what makes a sampled run fast.
    void set_window(u64 from, u64 every, u64 length = 12) { from_ = from, every_ = every, length_ = length; }
    bool active() const { return active_at(frames_seen_); }
    bool active_at(u64 present) const {
        return present >= from_ && (every_ == 0 || (present - from_) % every_ < length_);
    }
    // Whether the reference machine must run programs during the present after `present` (a window, or the three presents
    // before one, so that its state is warm).
    bool machine_needed_after(u64 present) const {
        for (u64 k = 1; k <= 4; ++k)
            if (active_at(present + k)) return true;
        return false;
    }
    u64 presents_seen() const { return frames_seen_; }
    void add_frame(const graphics::DrawList& list);
    void compare(const std::vector<Kick>& kicks);
    void report(JsonWriter& out) const;

private:
    struct Expected {
        float x16, y16; // GS coordinates (1/16 pixel, XYOFFSET added)
        float r, g, b, a, fog, q;
        float u, v;
        u32 upload;
        u32 mesh;       // the DrawMesh command's number in its frame
        float camera_z = 0, fog_end = 0, fog_scale = 0;
        bool fogged = false, textured = false;
        bool skinned = false;
        std::array<std::array<float, 3>, kVariants> variant{}; // lit vertices: the colour under each variant (vu1_compare.cpp)
        bool has_variants = false;
        float world_n[3] = {0, 0, 0}, cos0 = 0, light0[3] = {0, 0, 0}, ambient[3] = {0, 0, 0}; // for the examples
    };
    struct Frame {
        std::vector<Expected> vertices;
        std::unordered_map<u64, std::vector<u32>> grid; // cell (4 units) -> vertices
        std::vector<graphics::MeshTransform> transforms; // by Expected::mesh
    };
    static u64 cell(s64 x, s64 y) { return (static_cast<u64>(static_cast<u32>(x)) << 32) | static_cast<u32>(y); }
    const Expected* match(const GifVertex& v, float x, float y, const Frame& f, const Kick& kick, float& best_d) const;

    std::deque<Frame> frames_; // the newest last, at most two
    u64 frames_seen_ = 0, model_vertices_ = 0, kicked_ = 0, matched_ = 0, unmatched_ = 0, skipped_not_drawing_ = 0;
    std::array<u64, 8> colour_hist_{}, alpha_hist_{}, fog_hist_{}; // max channel difference: 0, 1, 2-3, 4-7, ..., 64+
    std::array<u64, 8> position_hist_{}, position_hist_skinned_{}; // larger axis difference in 1/16 pixel
    std::array<u64, 8> colour_trunc_hist_{}; // the colour difference were the shader to truncate as FTOI0 does
    u64 skipped_no_offset_ = 0;
    u64 matched_current_ = 0, matched_previous_ = 0; // which frame's list the match came from
    u64 q_close_ = 0, q_far_ = 0;
    struct ProgramResult {
        u64 matched = 0, unmatched = 0, colour_exact = 0, colour_off = 0;
        u64 uv_checked = 0, uv_off = 0;
        u64 colour_off_inside = 0, uv_off_inside = 0;
        u32 examples = 0;
        std::string uv_example;
    };
    std::map<Machine::Entry, ProgramResult> programs_;
    std::map<u32, u64> draw_programs_;
    std::vector<std::string> examples_, fog_examples_, alpha_examples_, constant_dumps_;
    std::set<std::pair<Machine::Entry, u32>> example_keys_; // entry and mesh
    std::vector<std::string> unmatched_examples_;
    std::set<std::pair<Machine::Entry, u32>> unmatched_keys_; // entry, primitive and screen region
    std::set<Machine::Entry> dump_keys_;
    u64 from_ = 0, every_ = 0, length_ = 12;
    // Per present: vertices whose colour is off by 2 or more, by 4 or more, and whose fog is off by 2 or more.
    std::map<u64, std::array<u64, 3>> bad_by_present_;
    // Lit skinned vertices: the colour difference under each variant of the normal's handling, and how often each is the
    // nearest (ties go to the lowest variant).
    std::array<std::array<std::array<u64, 8>, kVariants>, 2> variant_hist_{}; // [skinned][variant]
    std::array<std::array<u64, kVariants>, 2> variant_best_{};
};

} // namespace p3fes::vu1check
