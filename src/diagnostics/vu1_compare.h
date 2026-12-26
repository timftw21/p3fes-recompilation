#pragma once
// The comparison of the renderer's VU1 equivalent with the reference machine (p3fes-tool only; knowledge/vu1_programs.md,
// "The reference machine"). Each present, the draw list's meshes go through render/vu1_model.h (the C++ model of the
// vertex shader) to the GS vertex values the shader would give; every vertex the game's own microprograms kick in the
// reference machine is then matched to one of them by screen position, and colour, fog, depth and the perspective divisor
// are compared. Kicks are matched against this frame's and the previous frame's meshes (the queue may send a frame's
// packets after its present). Triangles are compared too: one the program leaves undrawn (ADC) against the mesh's face
// rejection. The other way round, a shader vertex on the screen that neither present kicked is counted.

#include <array>
#include <deque>
#include <map>
#include <optional>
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
    // Why the comparison failed, a sentence each; empty when it passed. Vertices outside the raster and those the programs'
    // clipping makes on the near plane do not count: the shader has none there.
    std::vector<std::string> failures() const;

private:
    struct Expected {
        float x16, y16; // window position in 1/16 pixel (XYOFFSET not added)
        float r, g, b, a, fog, q, z;
        float u, v;
        std::array<float, 3> position; // model space after skinning, before projection
        u32 upload;
        u32 mesh;       // the DrawMesh command's number in its frame
        float camera_z = 0, fog_end = 0, fog_scale = 0;
        bool fogged = false, textured = false;
        bool skinned = false;
        bool quad_start = false; // first of the six triangle-list vertices of a PTank quad
        mutable bool kicked = false; // a kicked vertex, drawing or not, has been at this place
        mutable bool drawn = false, undrawn = false; // a triangle's first vertex: a kick drew it, or left it undrawn (ADC)
        std::array<std::array<float, 3>, kVariants> variant{}; // lit vertices: the colour under each variant (vu1_compare.cpp)
        bool has_variants = false;
        float world_n[3] = {0, 0, 0}, cos0 = 0, light0[3] = {0, 0, 0}, ambient[3] = {0, 0, 0}; // for the examples
    };
    struct Crossing {
        float x, y, w;
        u32 mesh;
        bool strip_join;
    };
    struct Frame {
        std::unordered_multimap<u32, Crossing> cuts; // projected edge intersections by packed Q
        std::vector<Expected> vertices;                 // triangle lists: three in a row are one triangle
        std::unordered_map<u64, std::vector<u32>> grid; // cell (one pixel) -> vertices
        std::vector<graphics::MeshTransform> transforms; // by Expected::mesh
        std::vector<graphics::MeshCull> culls;          // by Expected::mesh
        std::map<u32, std::array<float, 2>> rasters;    // by upload: the largest raster its meshes draw to
        bool was_current = false;                       // the kicks of its own present have been compared
    };
    static u64 cell(s64 x, s64 y) { return (static_cast<u64>(static_cast<u32>(x)) << 32) | static_cast<u32>(y); }
    struct Match {
        const Expected* vertex = nullptr;
        const Frame* frame = nullptr;
        float distance = 1e30f, depth = 1e30f;
        bool same_view = false;
    };
    void match(const GifVertex& v, float x, float y, const Frame& f, const Kick& kick, Match& best) const;
    template <class Visit> void at_place(const Frame& f, u32 upload, float x, float y, float q, Visit&& visit) const;
    std::optional<bool> face_drawn(const Frame& f, const Expected* t) const;
    static bool in_raster(const Frame& f, const Expected& e);
    static void index_edges(Frame& frame, u32 mesh, size_t first, const graphics::DrawList& list, const graphics::Command& draw);
    void check_guard(const Kick& kick, const Expected& original, const GifVertex& v, float ox, float oy);
    void compare_face(const Kick& kick, size_t last, float ox, float oy);
    const Expected* match_quad(const Kick& kick, size_t first, float ox, float oy, bool& previous);
    void count_unkicked(const Frame& f);

    std::deque<Frame> frames_; // the newest last, at most two
    u64 frames_seen_ = 0, model_vertices_ = 0, kicked_ = 0, matched_ = 0, unmatched_ = 0, skipped_not_drawing_ = 0;
    std::array<u64, 8> colour_hist_{}, alpha_hist_{}, fog_hist_{}; // max channel difference: 0, 1, 2-3, 4-7, ..., 64+
    std::array<u64, 8> position_hist_{}, position_hist_skinned_{}; // larger axis difference in 1/16 pixel
    std::array<u64, 8> colour_trunc_hist_{}; // the colour difference were the shader to truncate as FTOI0 does
    std::array<u64, 8> depth_hist_{}, depth_inside_{}; // in units of the GS's depth
    std::array<u64, 8> fog_inside_{};
    struct Guard {
        u64 source_depth_one = 0, strip_joins = 0, join_depth_off = 0, join_depth_one = 0;
        u64 matched = 0, fogged = 0, source_depth_off = 0, source_fog_off = 0, depth_off = 0, fog_off = 0;
    } guard_;
    u64 skipped_no_offset_ = 0;
    u64 matched_current_ = 0, matched_previous_ = 0; // which frame's list the match came from
    u64 q_close_ = 0, q_far_ = 0;
    struct ProgramResult {
        u64 matched = 0, unmatched = 0, colour_exact = 0, colour_off = 0;
        u64 uv_checked = 0, uv_off = 0;
        u64 colour_off_inside = 0, uv_off_inside = 0;
        u64 depth_off_inside = 0, fog_off_inside = 0;
        u64 unmatched_inside = 0, unmatched_near_plane = 0; // of the unmatched: in the raster, there by clipping
        // Triangles in the raster found in the draw list, those left undrawn, and those the renderer rejects but VU1 draws.
        u64 faces = 0, faces_undrawn = 0, faces_only_vu1 = 0, faces_two_sided = 0;
        std::string face_example;
        u32 examples = 0;
        std::string uv_example;
    };
    std::map<Machine::Entry, ProgramResult> programs_;
    std::map<u32, u64> draw_programs_;
    struct Unkicked {
        u64 checked = 0, unkicked = 0, undrawn = 0; // undrawn: triangles the renderer draws and VU1 rejects
        std::string example;
    };
    std::map<u32, Unkicked> unkicked_; // by upload: vertices of drawn triangles in the raster, and those no kick was at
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

// Why a run of the reference machine failed (run --vu-census, --vu-check), a sentence each; empty when it passed: a VIF code
// or an instruction it does not know, a program that ran away, and what `compare` (null without --vu-check) found.
std::vector<std::string> failures(const Machine& machine, const Compare* compare);

} // namespace p3fes::vu1check
