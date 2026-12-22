#include "diagnostics/vu1_compare.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>

#include "render/vu1_model.h"

namespace p3fes::vu1check {

namespace {

constexpr float kCell = 16.0f;   // grid cell: one pixel
constexpr float kMatch = 16.0f;  // a match is within one pixel on each axis
constexpr float kMatchQ = 0.005f; // ... and within 0.5% in q (the depth tells meshes at the same place apart)
// The same place: within 1/16 pixel (and the truncation to it) and 0.05% in q.
constexpr float kPlace = 1.5f, kPlaceQ = 0.0005f;
constexpr float kMatchUv = 0.0001f, kMatchColour = 1.5f; // the same value: rounding apart, and one GS colour step
constexpr float kSmallFace = 2.0f; // triangles below one pixel's area (twice it, in pixels) have no certain side

size_t bucket(float diff) {
    const u32 d = static_cast<u32>(std::min(std::abs(diff), 255.0f) + 0.5f);
    if (d == 0) return 0;
    return std::min<size_t>(std::bit_width(d), 7); // 1, 2-3, 4-7, ..., 64+
}

bool near_in_q(float a, float b, float tolerance) { return std::abs(a - b) <= tolerance * std::max(std::abs(a), 1e-9f); }

float word_float(u32 w) {
    float f;
    std::memcpy(&f, &w, 4);
    return f;
}

} // namespace

void Compare::add_frame(const graphics::DrawList& source) {
    ++frames_seen_;
    if (!active()) {
        frames_.clear();
        return;
    }
    graphics::DrawList list = source;
    list.resolve_cached();
    Frame f;
    const graphics::GsState* state = nullptr;
    u32 mesh_number = 0;
    for (const graphics::Command& c : list.commands) {
        if (c.op == graphics::Cmd::SetState) {
            state = c.handle < list.states.size() ? &list.states[c.handle] : nullptr;
            continue;
        }
        if ((c.op != graphics::Cmd::DrawMesh && c.op != graphics::Cmd::DrawFill) || c.b >= list.meshes.size()) continue;
        const graphics::MeshTransform& t = list.meshes[c.b];
        ++draw_programs_[t.program];
        const auto path = render::vu1::program(t.program).path;
        const auto* lights = t.local_count ? &list.local_lights.at(t.local_index) : nullptr;
        const float ox = state ? static_cast<float>(state->offset[0]) : 0.0f, oy = state ? static_cast<float>(state->offset[1]) : 0.0f;
        for (u32 i = 0; i < c.d && c.a + i < list.vertices.size(); ++i) {
            graphics::Vertex v = list.vertices[c.a + i];
            if (c.op == graphics::Cmd::DrawFill) v = render::vu1::ps2fill_vertex(list.fills.at(c.handle), v, path);
            float p[3] = {v.x, v.y, v.z}, n[3] = {0, 0, 0};
            const float* normal = c.c != graphics::DrawList::kNoNormals && size_t{c.c + i} * 3 + 2 < list.normals.size()
                                      ? &list.normals[size_t{c.c + i} * 3]
                                      : nullptr;
            if (normal) n[0] = normal[0], n[1] = normal[1], n[2] = normal[2];
            const float input_n[3] = {n[0], n[1], n[2]};
            const bool skinned = c.address && c.handle && c.address - 1 + i < list.skin.size() &&
                                 size_t{c.reserved + c.handle} * 12 <= list.bones.size();
            if (skinned) {
                const graphics::SkinVertex& s = list.skin[c.address - 1 + i];
                float sp[3], sn[3];
                render::vu1::ps2all_skin(&list.bones[size_t{c.reserved} * 12], c.handle, s.bones, s.weights, p, n, sp, sn);
                std::copy_n(sp, 3, p), std::copy_n(sn, 3, n);
            }
            const render::vu1::ScreenVertex sv = render::vu1::ps2all_transform(t, p[0], p[1], p[2], n);
            const float colour[4] = {v.r, v.g, v.b, v.a};
            float out[4];
            render::vu1::ps2all_colour(t, n[0], n[1], n[2], colour, out, p, lights);
            Expected e;
            e.upload = t.program;
            e.u = v.u, e.v = v.v;
            if (t.pass == graphics::MeshPass::TransformUV) render::vu1::transform_uv(t, e.u, e.v);
            if (t.pass == graphics::MeshPass::Environment) render::vu1::ps2all_env_st(t, n[0], n[1], n[2], e.u, e.v);
            if (t.pass == graphics::MeshPass::Bump && sv.q != 0) render::vu1::ps2all_bump_uv(t, n[0], n[1], n[2], sv.q, e.u, e.v);
            e.skinned = skinned;
            if (t.lit != 0.0f) {
                const float* m = t.normal_matrix;
                float w[3] = {n[0] * m[0] + n[1] * m[4] + n[2] * m[8], n[0] * m[1] + n[1] * m[5] + n[2] * m[9],
                              n[0] * m[2] + n[1] * m[6] + n[2] * m[10]};
                const float len = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
                for (u32 j = 0; j < 3; ++j) e.world_n[j] = len > 0 ? w[j] / len : 0, e.ambient[j] = t.ambient[j], e.light0[j] = t.light_colour[0][j];
                const float* d = t.light_direction[0];
                e.cos0 = t.ambient[3] >= 1.0f ? -(e.world_n[0] * d[0] + e.world_n[1] * d[1] + e.world_n[2] * d[2]) : 0.0f;
            }
            if (t.lit != 0.0f && normal) {
                // The variants (kVariants): 0 as the shader (V-PS2ALL-NORMALS: the quantized normal, not renormalized), 1 the
                // rule before 2026-12-09 (renormalized after the transform), kept to show what the change did.
                for (u32 k = 0; k < kVariants; ++k) {
                    float sn[3] = {input_n[0], input_n[1], input_n[2]}, o[4];
                    if (skinned) {
                        const graphics::SkinVertex& s = list.skin[c.address - 1 + i];
                        float sp[3];
                        render::vu1::ps2all_skin(&list.bones[size_t{c.reserved} * 12], c.handle, s.bones, s.weights, p, input_n, sp, sn);
                    }
                    render::vu1::ps2all_colour(t, sn[0], sn[1], sn[2], colour, o, p, lights, k == 1);
                    e.variant[k][0] = o[0], e.variant[k][1] = o[1], e.variant[k][2] = o[2];
                }
                e.has_variants = true;
            }
            e.x16 = sv.x * 16.0f, e.y16 = sv.y * 16.0f; // window position (the kicks are taken back by their XYOFFSET)
            (void)ox, (void)oy;
            e.r = out[0], e.g = out[1], e.b = out[2], e.a = out[3];
            e.fog = render::vu1::ps2all_fog(t, sv.camera_z, v.fog);
            e.q = sv.q, e.z = sv.z;
            e.mesh = mesh_number;
            e.camera_z = sv.camera_z, e.fogged = t.colour_unit[1] != 0.0f, e.fog_end = t.colour_unit[2], e.fog_scale = t.colour_unit[3];
            e.textured = state && state->textured;
            const u32 index = static_cast<u32>(f.vertices.size());
            f.vertices.push_back(e);
            f.grid[cell(static_cast<s64>(std::floor(e.x16 / kCell)), static_cast<s64>(std::floor(e.y16 / kCell)))].push_back(index);
        }
        f.transforms.push_back(t);
        f.culls.push_back(state ? state->mesh_cull : graphics::MeshCull::None);
        auto& raster = f.rasters[t.program];
        raster = {std::max(raster[0], t.raster_w), std::max(raster[1], t.raster_h)};
        ++mesh_number;
    }
    model_vertices_ += f.vertices.size();
    frames_.push_back(std::move(f));
    while (frames_.size() > 2) frames_.pop_front();
}

const Compare::Expected* Compare::match(const GifVertex& v, float x, float y, const Frame& f, const Kick& kick, float& best_d) const {
    // x and y: the kicked position in window units (1/16 pixel), its XYOFFSET taken off
    const s64 cx = static_cast<s64>(std::floor(x / kCell)), cy = static_cast<s64>(std::floor(y / kCell));
    const Expected* best = nullptr;
    const float qv = word_float(v.q);
    const bool st = (v.prim & 0x110) == 0x10 && qv != 0;
    const float u = st ? word_float(v.s) / qv : 0, t = st ? word_float(v.t) / qv : 0;
    for (s64 dx = -1; dx <= 1; ++dx)
        for (s64 dy = -1; dy <= 1; ++dy) {
            const auto it = f.grid.find(cell(cx + dx, cy + dy));
            if (it == f.grid.end()) continue;
            for (const u32 i : it->second) {
                const Expected& e = f.vertices[i];
                if (e.upload != kick.upload) continue;
                const float ex = std::abs(e.x16 - x), ey = std::abs(e.y16 - y);
                if (ex > kMatch || ey > kMatch) continue;
                const float dq = std::abs(e.q - qv) / std::max(std::abs(e.q), 1e-9f);
                if (dq > kMatchQ) continue;
                // The nearest in place and depth; among equals (shared corners of different meshes) the nearest colour.
                // Within 1/16 pixel and 0.01% in q a vertex is at the same place (a seam: the same corner in two meshes),
                // and then colour and ST distinguish the corners and the two MatFX passes.
                const float uv = st && e.textured ? std::min(1.0f, std::abs(e.u - u) + std::abs(e.v - t)) : 0;
                const float dr = std::abs(e.r - v.r), dg = std::abs(e.g - v.g), db = std::abs(e.b - v.b), da = std::abs(e.a - v.a);
                // One that agrees in every value goes before any that does not (a small, distant figure has several vertices
                // within a pixel).
                const bool agrees = std::max({dr, dg, db, da}) < kMatchColour &&
                                    (!st || !e.textured || std::max(std::abs(e.u - u), std::abs(e.v - t)) <= kMatchUv);
                const float d = std::max(ex - 1.0f, 0.0f) + std::max(ey - 1.0f, 0.0f) + 1000.0f * std::max(dq - 1e-4f, 0.0f) +
                                (agrees ? 0.0f : 1.0f) + 0.1f * (dr + dg + db + da) + uv;
                if (d < best_d) best_d = d, best = &e;
            }
        }
    return best;
}

// The vertices of `f` drawn by `upload` at the place (x, y, q), window units.
template <class Visit>
void Compare::at_place(const Frame& f, u32 upload, float x, float y, float q, Visit&& visit) const {
    const s64 cx = static_cast<s64>(std::floor(x / kCell)), cy = static_cast<s64>(std::floor(y / kCell));
    for (s64 dx = -1; dx <= 1; ++dx)
        for (s64 dy = -1; dy <= 1; ++dy) {
            const auto it = f.grid.find(cell(cx + dx, cy + dy));
            if (it == f.grid.end()) continue;
            for (const u32 i : it->second) {
                const Expected& e = f.vertices[i];
                if (e.upload == upload && std::abs(e.x16 - x) <= kPlace && std::abs(e.y16 - y) <= kPlace && near_in_q(e.q, q, kPlaceQ))
                    visit(i);
            }
        }
}

// Whether the renderer draws the triangle starting at `t` (R-MESH-CULL: front faces wind counterclockwise on the screen);
// nothing where the side is not certain (behind the camera, or too small).
std::optional<bool> Compare::face_drawn(const Frame& f, const Expected* t) const {
    for (u32 k = 0; k < 3; ++k)
        if (t[k].camera_z <= 0) return std::nullopt;
    const float area = ((t[1].x16 - t[0].x16) * (t[2].y16 - t[0].y16) - (t[2].x16 - t[0].x16) * (t[1].y16 - t[0].y16)) / 256.0f;
    if (std::abs(area) < kSmallFace) return std::nullopt;
    const graphics::MeshCull cull = f.culls[t->mesh]; // y grows downward: a counterclockwise area is negative
    return cull == graphics::MeshCull::None || (cull == graphics::MeshCull::Back) == (area < 0);
}

bool Compare::in_raster(const Frame& f, const Expected& e) {
    const graphics::MeshTransform& t = f.transforms[e.mesh];
    return e.camera_z > 0 && e.x16 >= 0 && e.y16 >= 0 && e.x16 < 16 * t.raster_w && e.y16 < 16 * t.raster_h;
}

// The triangle the kicked vertex `last` completes, against the same triangle of the draw lists: the program rejects a face by
// setting ADC, the renderer by the mesh's cull mode. A strip's joints can leave undrawn a triangle that another kick draws, so
// one the program rejects is only marked here and counted by count_unkicked.
void Compare::compare_face(const Kick& kick, size_t last, float ox, float oy) {
    const GifVertex& v = kick.vertices[last];
    const u32 type = v.prim & 7;
    if (v.queued < 3 || last < 2 || (type != 4 && type != 5 && !(type == 3 && v.queued % 3 == 0))) return;
    if (type == 5 && last + 1 < v.queued) return; // the fan began in an earlier kick
    const GifVertex* corner[3] = {type == 5 ? &v - (v.queued - 1) : &v - 2, &v - 1, &v};
    float x[3], y[3], q[3];
    for (u32 k = 0; k < 3; ++k)
        x[k] = static_cast<float>(corner[k]->x) - ox, y[k] = static_cast<float>(corner[k]->y) - oy, q[k] = word_float(corner[k]->q);
    bool agreed = false;
    const Expected* found = nullptr;
    for (const Frame& f : frames_)
        at_place(f, kick.upload, x[2], y[2], q[2], [&](u32 i) {
            const Expected* t = &f.vertices[i / 3 * 3];
            if (!in_raster(f, t[0]) || !in_raster(f, t[1]) || !in_raster(f, t[2])) return; // the programs' clipping redraws it
            const auto at = [&](u32 k, u32 c) {
                return std::abs(t[k].x16 - x[c]) <= kPlace && std::abs(t[k].y16 - y[c]) <= kPlace && near_in_q(t[k].q, q[c], kPlaceQ);
            };
            const u32 a = (i + 1) % 3, b = (i + 2) % 3;
            if (!(at(a, 0) && at(b, 1)) && !(at(a, 1) && at(b, 0))) return;
            const std::optional<bool> face = face_drawn(f, t);
            if (!face) return;
            found = t;
            if (*face) (v.drawing ? t->drawn : t->undrawn) = true;
            agreed = agreed || *face == v.drawing;
        });
    if (!found) return; // not a triangle of the lists
    ProgramResult& pr = programs_[{kick.upload, kick.program}];
    ++pr.faces;
    if (!v.drawing) ++pr.faces_undrawn;
    if (agreed || !v.drawing) return;
    if (!pr.faces_only_vu1++)
        pr.face_example = std::format("mesh {} ({:.1f},{:.1f}) ({:.1f},{:.1f}) ({:.1f},{:.1f})", found->mesh, x[0] / 16, y[0] / 16,
                                      x[1] / 16, y[1] / 16, x[2] / 16, y[2] / 16);
}

// Shader vertices in the raster that no kick was at, in a frame whose own and next presents' kicks have been compared. Only
// those of triangles the renderer draws: the programs' clipping kicks nothing of a triangle it rejects. And the triangles it
// draws that were kicked, but never drawn.
void Compare::count_unkicked(const Frame& f) {
    for (size_t i = 0; i < f.vertices.size(); ++i) {
        const Expected& e = f.vertices[i];
        if (!in_raster(f, e) || !face_drawn(f, &f.vertices[i / 3 * 3]).value_or(false)) continue;
        Unkicked& u = unkicked_[e.upload];
        ++u.checked;
        const auto example = [&] {
            if (u.example.empty()) u.example = std::format("mesh {} ({:.2f},{:.2f}) q {:.6g}", e.mesh, e.x16 / 16, e.y16 / 16, e.q);
        };
        if (e.undrawn && !e.drawn) ++u.undrawn, example();
        if (!e.kicked) ++u.unkicked, example();
    }
}

void Compare::compare(const std::vector<Kick>& kicks) {
    if (!active() || frames_.size() < 2) return; // outside the sample, or its first present (no previous list yet)
    std::array<u64, 3>* bad = nullptr;
    for (const Kick& k : kicks) {
        const Machine::Entry entry{k.upload, k.program};
        ProgramResult& pr = programs_[entry];
        if (!k.xyoffset) { // no XYOFFSET write seen yet: its window position is not known
            skipped_no_offset_ += k.vertices.size();
            continue;
        }
        const float ox = static_cast<float>(k.xyoffset & 0xFFFF), oy = static_cast<float>((k.xyoffset >> 32) & 0xFFFF);
        for (size_t index = 0; index < k.vertices.size(); ++index) {
            const GifVertex& v = k.vertices[index];
            const float vx = static_cast<float>(v.x) - ox, vy = static_cast<float>(v.y) - oy;
            for (const Frame& f : frames_)
                at_place(f, k.upload, vx, vy, word_float(v.q), [&](u32 i) { f.vertices[i].kicked = true; });
            compare_face(k, index, ox, oy);
            if (!v.drawing) {
                ++skipped_not_drawing_;
                continue;
            }
            ++kicked_;
            float best = 1e30f;
            const Expected* cur = match(v, vx, vy, frames_.back(), k, best);
            const Expected* prev = best > 0 ? match(v, vx, vy, frames_.front(), k, best) : nullptr;
            const Expected* e = prev ? prev : cur;
            if (e) ++(prev ? matched_previous_ : matched_current_);
            if (!e) {
                ++unmatched_, ++pr.unmatched;
                float raster[2] = {0, 0};
                bool near_plane = false;
                for (const Frame& f : frames_) {
                    if (const auto it = f.rasters.find(k.upload); it != f.rasters.end())
                        raster[0] = std::max(raster[0], it->second[0]), raster[1] = std::max(raster[1], it->second[1]);
                    for (const graphics::MeshTransform& t : f.transforms)
                        near_plane = near_plane || (t.program == k.upload && t.near_plane > 0 &&
                                                    near_in_q(1.0f / t.near_plane, word_float(v.q), kMatchQ));
                }
                if (!raster[0]) raster[0] = 640, raster[1] = 448; // nothing in the draw lists runs this program
                if (near_plane) ++pr.unmatched_near_plane;
                else if (vx >= 0 && vy >= 0 && vx < 16 * raster[0] && vy < 16 * raster[1]) ++pr.unmatched_inside;
                const u32 region = (k.prim << 16) | ((v.x / 1024u) & 0xff) << 8 | ((v.y / 1024u) & 0xff);
                if (pr.examples < 6 && unmatched_examples_.size() < 200 && unmatched_keys_.emplace(entry, region).second) {
                    // The nearest shader vertex at any depth in this frame's list, to tell a missing draw from a moved one.
                    const Frame& f = frames_.back();
                    const Expected* near = nullptr;
                    float nd = 1e30f;
                    for (const Expected& x : f.vertices) {
                        const float d = std::abs(x.x16 - vx) + std::abs(x.y16 - vy);
                        if (d < nd) nd = d, near = &x;
                    }
                    const float qv = word_float(v.q);
                    // ... and the nearest at the same depth (within 0.5% in q), wherever it is: the offset of a moved draw.
                    const Expected* same = nullptr;
                    float sd = 1e30f;
                    for (const Expected& x : f.vertices) {
                        if (std::abs(x.q - qv) > kMatchQ * std::max(std::abs(qv), 1e-9f)) continue;
                        const float d = std::abs(x.x16 - vx) + std::abs(x.y16 - vy);
                        if (d < sd) sd = d, same = &x;
                    }
                    ++pr.examples;
                    unmatched_examples_.push_back(std::format(
                        "upload {:#010x} entry {} prim 0x{:x} kick of {} vertices at ({:.1f}, {:.1f}) q {:.6g} rgba {} {} {} {}; nearest shader "
                        "vertex {:.1f} px away{}{}",
                        k.upload, k.program, k.prim, k.vertices.size(), vx / 16.0, vy / 16.0, qv, v.r, v.g, v.b, v.a, nd / 16.0,
                        near ? std::format(" (mesh {}, q {:.6g})", near->mesh, near->q) : std::string(),
                        same ? std::format("; nearest at its depth: mesh {} at ({:.1f}, {:.1f}), rgba {:.0f} {:.0f} {:.0f} {:.0f}",
                                           same->mesh, same->x16 / 16.0, same->y16 / 16.0, same->r, same->g, same->b, same->a)
                             : std::string("; none at its depth")));
                }
                continue;
            }
            ++matched_, ++pr.matched;
            // Vertices created at the guard band can be paired with a nearby
            // original vertex. Keep them in the totals and expose the in-raster subset.
            const auto& matched_frame = prev ? frames_.front() : frames_.back();
            const auto& draw = matched_frame.transforms[e->mesh];
            const bool inside = vx >= 0 && vy >= 0 && vx < 16*draw.raster_w && vy < 16*draw.raster_h;
            if (e->textured && (v.prim & 0x110) == 0x10 && word_float(v.q) != 0) {
                ++pr.uv_checked;
                const float u = word_float(v.s) / word_float(v.q), t = word_float(v.t) / word_float(v.q);
                if (std::max(std::abs(u - e->u), std::abs(t - e->v)) > kMatchUv) {
                    if (inside) ++pr.uv_off_inside;
                    if (!pr.uv_off++)
                        pr.uv_example = std::format("mesh {} ({:.2f},{:.2f}) prim {:#x} VU ({:.6g}, {:.6g}) model ({:.6g}, {:.6g})",
                                                    e->mesh, vx/16, vy/16, v.prim, u, t, e->u, e->v);
                }
            }
            const float dp = std::max(std::abs(e->x16 - vx), std::abs(e->y16 - vy)); // in 1/16 pixel
            ++(e->skinned ? position_hist_skinned_ : position_hist_)[bucket(dp)];
            const float dc = std::max({std::abs(e->r - v.r), std::abs(e->g - v.g), std::abs(e->b - v.b)});
            ++colour_hist_[bucket(dc)];
            if (dc >= kMatchColour) {
                if (inside) ++pr.colour_off_inside;
                if (!bad) bad = &bad_by_present_[frames_seen_];
                ++(*bad)[0];
                if (dc >= 3.5f) ++(*bad)[1];
            }
            ++colour_trunc_hist_[bucket(std::max({std::trunc(e->r) - v.r, std::trunc(e->g) - v.g, std::trunc(e->b) - v.b},
                                                  [](float a, float b) { return std::abs(a) < std::abs(b); }))];
            ++alpha_hist_[bucket(e->a - v.a)];
            ++depth_hist_[bucket(e->z - static_cast<float>(v.z))];
            const bool fogging = (v.prim & 0x20) != 0; // PRIM.FGE: the GS uses F only then
            if (fogging) ++fog_hist_[bucket(e->fog - v.fog)];
            if (fogging && std::abs(e->fog - v.fog) >= 1.5f) {
                if (!bad) bad = &bad_by_present_[frames_seen_];
                ++(*bad)[2];
            }
            (dc < kMatchColour ? pr.colour_exact : pr.colour_off) += 1;
            if (e->has_variants) {
                const size_t sk = e->skinned ? 1 : 0;
                u32 best = 0;
                float best_d = 1e30f;
                for (u32 vi = 0; vi < kVariants; ++vi) {
                    const auto& c3 = e->variant[vi];
                    const float d = std::max({std::abs(c3[0] - v.r), std::abs(c3[1] - v.g), std::abs(c3[2] - v.b)});
                    ++variant_hist_[sk][vi][bucket(d)];
                    if (d + 0.25f < best_d) best_d = d, best = vi;
                }
                ++variant_best_[sk][best];
            }
            const float q = word_float(v.q);
            const bool q_ok = std::abs(q - e->q) <= 1e-3f * std::max(std::abs(e->q), 1e-6f) + 1e-9f;
            (q_ok ? q_close_ : q_far_) += 1;
            if (fogging && std::abs(e->fog - v.fog) >= 3.5f && fog_examples_.size() < 20)
                fog_examples_.push_back(std::format(
                    "upload {:#010x} entry {} mesh {} at ({:.1f}, {:.1f}): VU1 fog {}; shader fog {:.1f} (fogged {}, camera z {:.2f}, end {:.2f}, scale {:.4f}, textured {})",
                    k.upload, k.program, e->mesh, vx / 16.0, vy / 16.0, v.fog, e->fog, e->fogged, e->camera_z, e->fog_end,
                    e->fog_scale, e->textured));
            if (std::abs(e->a - v.a) >= 64.0f && alpha_examples_.size() < 20)
                alpha_examples_.push_back(std::format("upload {:#010x} entry {} mesh {} at ({:.1f}, {:.1f}): VU1 rgba {} {} {} {}; shader {:.1f} {:.1f} {:.1f} {:.1f} (textured {})",
                                                      k.upload, k.program, e->mesh, vx / 16.0, vy / 16.0, v.r, v.g, v.b, v.a, e->r,
                                                      e->g, e->b, e->a, e->textured));
            if (dc >= 3.5f && dc < 16.0f && examples_.size() < 40 && example_keys_.emplace(entry, e->mesh).second)
                examples_.push_back(std::format(
                    "upload {:#010x} entry {} mesh {} at ({:.1f}, {:.1f}) prim 0x{:x}: VU1 rgba {} {} {} {} q {:.6g}; shader {:.1f} {:.1f} {:.1f} {:.1f} q {:.6g} (skinned {}, textured {}) normal {:.3f} {:.3f} {:.3f} cos0 {:.3f} ambient {:.3f} {:.3f} {:.3f} light0 {:.3f} {:.3f} {:.3f}",
                    k.upload, k.program, e->mesh, vx / 16.0, vy / 16.0, k.prim, v.r, v.g, v.b, v.a, q, e->r, e->g, e->b, e->a,
                    e->q, e->skinned, e->textured, e->world_n[0], e->world_n[1], e->world_n[2], e->cos0, e->ambient[0],
                    e->ambient[1], e->ambient[2], e->light0[0], e->light0[1], e->light0[2]));
            // With --vu-dump-constants: what the program had in VU1 memory against the shader's lights, for a few such vertices.
            if (dc >= 3.5f && !k.constants.empty() && constant_dumps_.size() < 6 && dump_keys_.insert(entry).second) {
                const Frame& ef = e == prev ? frames_.front() : frames_.back();
                if (e->mesh < ef.transforms.size()) {
                    const graphics::MeshTransform& t = ef.transforms[e->mesh];
                    std::string s = std::format("upload {:#010x} entry {} mesh {}: shader ambient {:.4f} {:.4f} {:.4f}, {} lights", k.upload, k.program,
                                                e->mesh, t.ambient[0], t.ambient[1], t.ambient[2], t.ambient[3]);
                    for (u32 i = 0; i < 4 && static_cast<float>(i) < t.ambient[3]; ++i)
                        s += std::format("; dir {:.4f} {:.4f} {:.4f} colour {:.4f} {:.4f} {:.4f}", t.light_direction[i][0],
                                         t.light_direction[i][1], t.light_direction[i][2], t.light_colour[i][0],
                                         t.light_colour[i][1], t.light_colour[i][2]);
                    s += std::format("; normal matrix rows {:.4f} {:.4f} {:.4f} | {:.4f} {:.4f} {:.4f} | {:.4f} {:.4f} {:.4f}", t.normal_matrix[0],
                                     t.normal_matrix[1], t.normal_matrix[2], t.normal_matrix[4], t.normal_matrix[5], t.normal_matrix[6],
                                     t.normal_matrix[8], t.normal_matrix[9], t.normal_matrix[10]);
                    s += std::format("; material {:.4f} {:.4f} {:.4f} {:.4f} unit {}; VU1 qwords:", t.colour_scale[0],
                                     t.colour_scale[1], t.colour_scale[2], t.colour_scale[3], t.colour_unit[0]);
                    for (u32 qw = 0; qw < 64; ++qw) {
                        const u32* w = &k.constants[qw * 4];
                        if (!(w[0] | w[1] | w[2] | w[3])) continue;
                        s += std::format(" [{}] {:.4g} {:.4g} {:.4g} {:.4g}", 960 + qw, word_float(w[0]), word_float(w[1]),
                                         word_float(w[2]), word_float(w[3]));
                    }
                    constant_dumps_.push_back(std::move(s));
                }
            }
        }
    }
    if (frames_.front().was_current) count_unkicked(frames_.front());
    frames_.back().was_current = true;
}

std::vector<std::string> Compare::failures() const {
    std::vector<std::string> why;
    if (!matched_) why.push_back("no vertex was compared");
    for (const auto& [entry, r] : programs_) {
        const auto off = [&](u64 count, std::string_view what) {
            if (count) why.push_back(std::format("upload 0x{:08x} entry {}: {} {}", entry.first, entry.second, count, what));
        };
        off(r.unmatched_inside, "vertices on the screen match nothing in the draw list");
        off(r.colour_off_inside, "vertices on the screen are off by 2 or more in colour");
        off(r.uv_off_inside, "vertices on the screen are off in ST");
        off(r.faces_only_vu1, "triangles are drawn by VU1 and rejected by the renderer");
    }
    for (const auto& [upload, u] : unkicked_) {
        if (u.unkicked) why.push_back(std::format("upload 0x{:08x}: {} of {} shader vertices on the screen were not kicked", upload, u.unkicked, u.checked));
        if (u.undrawn) why.push_back(std::format("upload 0x{:08x}: {} triangles are rejected by VU1 and drawn by the renderer", upload, u.undrawn));
    }
    return why;
}

std::vector<std::string> failures(const Machine& machine, const Compare* compare) {
    std::vector<std::string> why = compare ? compare->failures() : std::vector<std::string>();
    if (machine.vif_unsupported()) why.push_back(std::format("{} VIF operations are not understood", machine.vif_unsupported()));
    if (!machine.last_problem().empty()) why.push_back(machine.last_problem());
    for (const auto& [entry, s] : machine.programs()) {
        if (s.unsupported) why.push_back(std::format("upload 0x{:08x} entry {}: {} instructions are not understood", entry.first, entry.second, s.unsupported));
        if (s.overruns) why.push_back(std::format("upload 0x{:08x} entry {}: ran away {} times", entry.first, entry.second, s.overruns));
    }
    return why;
}

void Compare::report(JsonWriter& out) const {
    const auto hist = [&](std::string_view key, const std::array<u64, 8>& h) {
        out.key(key).begin_object();
        constexpr const char* names[] = {"0", "1", "2-3", "4-7", "8-15", "16-31", "32-63", "64+"};
        for (size_t i = 0; i < h.size(); ++i) out.field(names[i], h[i]);
        out.end_object();
    };
    out.begin_object();
    out.field("frames", frames_seen_).field("shader_vertices", model_vertices_).field("vu1_vertices", kicked_);
    out.field("matched", matched_).field("unmatched", unmatched_).field("not_drawing_kicks", skipped_not_drawing_);
    hist("colour_difference", colour_hist_);
    hist("colour_difference_if_truncated", colour_trunc_hist_);
    hist("alpha_difference", alpha_hist_);
    hist("fog_difference", fog_hist_);
    hist("depth_difference", depth_hist_);
    hist("position_difference_sixteenths", position_hist_);
    hist("position_difference_sixteenths_skinned", position_hist_skinned_);
    out.field("matched_this_frame", matched_current_).field("matched_previous_frame", matched_previous_);
    out.field("kick_vertices_before_any_xyoffset", skipped_no_offset_);
    out.field("sample_from", from_).field("sample_every", every_).field("sample_length", length_);
    {
        // The presents with the most differences: colour off by 4 or more first, then fog off by 2 or more.
        std::vector<std::pair<u64, std::array<u64, 3>>> worst(bad_by_present_.begin(), bad_by_present_.end());
        std::ranges::sort(worst, [](const auto& a, const auto& b) {
            return a.second[1] != b.second[1] ? a.second[1] > b.second[1] : a.second[2] > b.second[2];
        });
        if (worst.size() > 40) worst.resize(40);
        std::ranges::sort(worst, {}, &std::pair<u64, std::array<u64, 3>>::first);
        out.field("presents_with_differences", bad_by_present_.size());
        out.key("worst_presents").begin_array();
        for (const auto& [present, b] : worst)
            out.begin_object().field("present", present).field("colour_2", b[0]).field("colour_4", b[1]).field("fog_2", b[2]).end_object();
        out.end_array();
    }
    out.field("q_within_0_1_percent", q_close_).field("q_further", q_far_);
    constexpr const char* variant_names[] = {"as the shader", "renormalized (the rule before 2026-12-09)"};
    for (size_t sk = 0; sk < 2; ++sk) {
        out.key(sk ? "skinned_normal_variants" : "unskinned_normal_variants").begin_array();
        for (u32 vi = 0; vi < kVariants; ++vi) {
            out.begin_object().field("variant", variant_names[vi]).field("nearest", variant_best_[sk][vi]);
            hist("colour_difference", variant_hist_[sk][vi]);
            out.end_object();
        }
        out.end_array();
    }
    out.key("draw_programs").begin_array();
    for (const auto& [header, draws] : draw_programs_)
        out.begin_object().field("upload", std::format("0x{:08x}", header))
           .field("path", render::vu1::program(header).name()).field("draws", draws).end_object();
    out.end_array().key("programs").begin_array();
    for (const auto& [program, r] : programs_)
        out.begin_object()
            .field("upload", std::format("0x{:08x}", program.first))
            .field("path", render::vu1::program(program.first).name())
            .field("start", program.second)
            .field("uv_checked", r.uv_checked).field("uv_off", r.uv_off)
            .field("uv_off_inside", r.uv_off_inside).field("colour_off_inside", r.colour_off_inside)
            .field("uv_example", r.uv_example)
            .field("matched", r.matched)
            .field("unmatched", r.unmatched).field("unmatched_inside", r.unmatched_inside)
            .field("unmatched_near_plane", r.unmatched_near_plane)
            .field("faces", r.faces).field("faces_undrawn", r.faces_undrawn)
            .field("faces_only_vu1", r.faces_only_vu1)
            .field("face_example", r.face_example)
            .field("colour_within_1", r.colour_exact)
            .field("colour_off", r.colour_off)
            .end_object();
    out.end_array();
    out.key("shader_vertices_on_the_screen").begin_array();
    for (const auto& [upload, u] : unkicked_)
        out.begin_object().field("upload", std::format("0x{:08x}", upload)).field("path", render::vu1::program(upload).name())
           .field("checked", u.checked).field("not_kicked", u.unkicked).field("faces_only_shader", u.undrawn)
           .field("example", u.example).end_object();
    out.end_array();
    out.key("failures").begin_array();
    for (const std::string& e : failures()) out.value(e);
    out.end_array();
    out.key("examples").begin_array();
    for (const std::string& e : examples_) out.value(e);
    out.end_array();
    out.key("constant_dumps").begin_array();
    for (const std::string& e : constant_dumps_) out.value(e);
    out.end_array();
    out.key("unmatched_examples").begin_array();
    for (const std::string& e : unmatched_examples_) out.value(e);
    out.end_array();
    out.key("fog_examples").begin_array();
    for (const std::string& e : fog_examples_) out.value(e);
    out.end_array();
    out.key("alpha_examples").begin_array();
    for (const std::string& e : alpha_examples_) out.value(e);
    out.end_array();
    out.end_object();
}

} // namespace p3fes::vu1check
