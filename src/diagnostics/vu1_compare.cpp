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

bool same_axis(const graphics::MeshTransform& t, const Kick& k) {
    for (unsigned row = 0; row < 4; ++row)
        if (t.model_view[4 * row + 2] != word_float(k.view_axis[row])) return false;
    return true;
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
        const size_t first = f.vertices.size();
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
            const render::vu1::ScreenVertex sv = render::vu1::ps2all_transform(t, p[0], p[1], p[2], n, v.fog);
            const float colour[4] = {v.r, v.g, v.b, v.a};
            float out[4];
            render::vu1::ps2all_colour(t, n[0], n[1], n[2], colour, out, p, lights);
            Expected e;
            e.upload = t.program;
            e.position = {p[0], p[1], p[2]};
            e.u = v.u, e.v = v.v;
            if (t.pass == graphics::MeshPass::TransformUV) render::vu1::transform_uv(t, e.u, e.v);
            if (t.pass == graphics::MeshPass::Environment) render::vu1::ps2all_env_st(t, n[0], n[1], n[2], e.u, e.v);
            if (t.pass == graphics::MeshPass::Bump && sv.q != 0) render::vu1::ps2all_bump_uv(t, n[0], n[1], n[2], sv.q, e.u, e.v);
            e.skinned = skinned;
            e.quad_start = path == render::vu1::Path::Particle && i % 6 == 0 && i + 6 <= c.d;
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
            e.fog = sv.fog;
            e.q = sv.q, e.z = sv.z;
            e.mesh = mesh_number;
            e.camera_z = sv.camera_z, e.fogged = t.colour_unit[1] != 0.0f, e.fog_end = t.colour_unit[2], e.fog_scale = t.colour_unit[3];
            e.textured = state && state->textured;
            const u32 index = static_cast<u32>(f.vertices.size());
            f.vertices.push_back(e);
            f.grid[cell(static_cast<s64>(std::floor(e.x16 / kCell)), static_cast<s64>(std::floor(e.y16 / kCell)))].push_back(index);
        }
        f.transforms.push_back(t);
        index_edges(f, mesh_number, first, list, c);
        f.culls.push_back(state ? state->mesh_cull : graphics::MeshCull::None);
        auto& raster = f.rasters[t.program];
        raster = {std::max(raster[0], t.raster_w), std::max(raster[1], t.raster_h)};
        ++mesh_number;
    }
    model_vertices_ += f.vertices.size();
    frames_.push_back(std::move(f));
    while (frames_.size() > 2) frames_.pop_front();
}

void Compare::match(const GifVertex& v, float x, float y, const Frame& f, const Kick& kick, Match& best) const {
    // x and y: the kicked position in window units (1/16 pixel), its XYOFFSET taken off
    const s64 cx = static_cast<s64>(std::floor(x / kCell)), cy = static_cast<s64>(std::floor(y / kCell));
    const float qv = word_float(v.q);
    const auto path = render::vu1::program(kick.upload);
    const bool parallel = path.parallel;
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
                // A parallel camera gives every corner Q = 1. Adjacent poses
                // can have the same XY, attributes and packed Z. Prefer the
                // original view axis from VU rows 1008..1011 on a tie, before
                // using Z to distinguish layers of the same shadow.
                const bool same_view = !parallel || !path.ps2all() || same_axis(f.transforms[e.mesh], kick);
                const float depth = parallel ? std::abs(e.z - float(v.z)) : dq;
                if (d < best.distance || (d == best.distance &&
                    (same_view != best.same_view ? same_view : depth < best.depth)))
                    best = {&e, &f, d, depth, same_view};
            }
        }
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

// A clipping loop can create a corner near an unrelated original vertex.
// Index the cuts independently of the proximity search. The directed side
// tests use centred, homogeneous coordinates (0x006ef168..0x006ef1c0).
void Compare::index_edges(Frame& frame, u32 mesh, size_t first, const graphics::DrawList& list, const graphics::Command& draw) {
    using namespace render::vu1;
    const auto& t = frame.transforms[mesh];
    const auto path = program(t.program);
    if (!t.clip || !path.ps2all() || path.parallel) return;

    const auto proj = projection(t);
    const float extent[2] = {t.raster_w, t.raster_h};
    float axes[2][4], factor[2];
    for (unsigned j = 0; j < 2; ++j) {
        // 0x004eeef0..0x004eef6c sets the sides five pixels past the raster.
        factor[j] = vu_div(1.0f, std::trunc(extent[j] * 0.5f) + 5.0f);
        for (unsigned i = 0; i < 4; ++i)
            axes[j][i] = vu_mul(vu_add(t.model_view[4 * i + j], -vu_mul(proj.w[i], 0.5f)), extent[j]);
    }
    using Point = std::array<float, 3>;
    const auto point = [&](const Point& position) -> Point {
        const auto [x, y, z] = position;
        return {vu_transform(axes[0], x, y, z), vu_transform(axes[1], x, y, z), vu_transform(proj.w, x, y, z)};
    };
    const auto distance = [&](const Point& p, unsigned plane) {
        if (plane == 0) return vu_add(p[2], -t.near_plane);
        if (plane == 1) return vu_add(t.far_plane, -p[2]);
        const unsigned axis = plane < 4 ? 1 : 0;
        const float d = vu_mul(factor[axis], p[axis]);
        return vu_add(p[2], (plane & 1) ? -d : d);
    };
    // The near and far cuts precede the two Y cuts and then the X cuts
    // (0x006f20b8..0x006f25d8). Each later cut uses the rounded endpoints
    // of the surviving segment. Do the interpolation before projection.
    const auto edge = [&](Point a, Point b, bool strip_join = false) {
        unsigned clipped = 0;
        for (unsigned plane = 0; plane < 6; ++plane) {
            const float da = distance(a, plane), db = distance(b, plane);
            if (da < 0 && db < 0) return;
            if ((da < 0) == (db < 0)) continue;
            const float span = plane == 0 ? vu_add(b[2], -a[2]) : plane == 1 ? vu_add(a[2], -b[2]) : vu_add(db, -da);
            const float inv = vu_div(1.0f, span);
            Point cut;
            for (unsigned j = 0; j < 3; ++j)
                cut[j] = vu_mul(vu_add(vu_mul(a[j], db), -vu_mul(b[j], da)), inv);
            if (da < 0) a = cut, clipped |= 1;
            else b = cut, clipped |= 2;
        }
        const auto record = [&](const Point& p) {
            const float q = vu_div(1.0f, p[2]);
            const u32 packed = std::bit_cast<u32>(vu_mul(1.0f, q));
            frame.cuts.emplace(packed, Crossing{vu_mul(p[0], q), vu_mul(p[1], q), p[2], mesh, strip_join});
        };
        if (clipped & 1) record(a);
        if (clipped & 2) record(b);
    };
    for (size_t i = first; i + 2 < frame.vertices.size(); i += 3) {
        const Point a = point(frame.vertices[i].position), b = point(frame.vertices[i + 1].position),
                    c = point(frame.vertices[i + 2].position);
        edge(a, b);
        edge(b, c);
        edge(c, a);
    }

    // Strip joins have no face in the renderer. The program can still
    // project an intersection along their one nonzero edge.
    if (draw.b >= list.strip_sources.size() || !list.strip_sources[draw.b]) return;
    const auto endpoint = [&](const graphics::CachedMesh::Endpoint& e) {
        if (!draw.address || !draw.handle) return point(e.position);
        Point skinned;
        ps2all_skin(&list.bones.at(size_t{draw.reserved} * 12), draw.handle, e.skin.bones, e.skin.weights,
                    e.position.data(), nullptr, skinned.data(), nullptr);
        return point(skinned);
    };
    for (const auto& join : list.strip_sources[draw.b]->strip_joins)
        edge(endpoint(join[0]), endpoint(join[1]), true);
}

// Require the same upload and view, with exact projected XY and Q. Do not
// use the target Z or fog for identification. Keep the raw comparison too.
void Compare::check_guard(const Kick& kick, const Expected& original, const GifVertex& v, float ox, float oy) {
    using namespace render::vu1;
    if (original.q == word_float(v.q)) return;
    // Give ordinary triangle edges priority in both frames. A join is
    // credited only if the visible geometry supplies no exact match.
    const Crossing* hit = nullptr;
    const graphics::MeshTransform* draw = nullptr;
    for (const auto& frame : frames_) {
        const auto [first, last] = frame.cuts.equal_range(v.q);
        for (auto it = first; it != last; ++it) {
            const auto& candidate = it->second;
            const auto& t = frame.transforms[candidate.mesh];
            if (t.program != kick.upload || !same_axis(t, kick)) continue;
            const auto pixel = [](float x, float offset, float extent) {
                return std::trunc(vu_add(offset / 16.0f + std::trunc(extent * 0.5f), x) * 16.0f);
            };
            if (pixel(candidate.x, ox, t.raster_w) != v.x || pixel(candidate.y, oy, t.raster_h) != v.y) continue;
            hit = &candidate;
            draw = &t;
            if (!hit->strip_join) break;
        }
        if (hit && !hit->strip_join) break;
    }
    if (!hit) return;
    ++guard_.matched;
    const float delta = std::abs(original.z - v.z);
    if (delta != 0) ++guard_.source_depth_off;
    if (delta == 1) ++guard_.source_depth_one;
    if (hit->strip_join) {
        ++guard_.strip_joins;
        if (delta != 0) ++guard_.join_depth_off;
        if (delta == 1) ++guard_.join_depth_one;
    }
    // 0x006f2890..0x006f2920. Use the new W for both Z and F.
    const auto proj = projection(*draw);
    const float z = vu_add(proj.depth_shift, vu_mul(proj.depth_scale, vu_div(1.0f, hit->w)));
    if (std::trunc(z) != v.z) ++guard_.depth_off;
    if (v.prim & 0x20) {
        ++guard_.fogged;
        const float f = vu_add(vu_mul(hit->w, draw->colour_unit[3]), -proj.fog_origin);
        if (original.fog != v.fog) ++guard_.source_fog_off;
        if (std::trunc(std::clamp(f, 0.0f, 255.0f)) != v.fog) ++guard_.fog_off;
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

// A particle strip restarts with two ADC vertices. Their positions can also
// belong to other identical, overlapping particles, even in consecutive lists.
// Associate an intact four-corner strip with one as-yet unused quad, in order.
const Compare::Expected* Compare::match_quad(const Kick& kick, size_t first, float ox, float oy, bool& previous) {
    const GifVertex* v = kick.vertices.data() + first;
    if (first + 4 > kick.vertices.size() || (v->prim & 7) != 4 || v->queued % 4 != 1 ||
        v[0].drawing || v[1].drawing || v[3].queued != v[0].queued + 3) return nullptr;
    const Expected* result = nullptr;
    float best = 1e30f;
    for (const Frame& f : frames_) {
        at_place(f, kick.upload, v->x - ox, v->y - oy, word_float(v->q), [&](u32 i) {
            const Expected* t = &f.vertices[i];
            if (!t->quad_start || t->kicked || i + 6 > f.vertices.size()) return;
            float score = 0;
            for (u32 k = 0; k < 4; ++k) {
                const Expected& e = t[k == 3 ? 5 : k];
                const float dx = std::abs(e.x16 - (v[k].x - ox)), dy = std::abs(e.y16 - (v[k].y - oy));
                const float q = word_float(v[k].q);
                if (dx > kPlace || dy > kPlace || !near_in_q(e.q, q, kPlaceQ)) return;
                score += dx + dy + std::abs(e.r - v[k].r) + std::abs(e.g - v[k].g) +
                         std::abs(e.b - v[k].b) + std::abs(e.a - v[k].a);
                if (e.textured && q != 0)
                    score += std::abs(e.u - word_float(v[k].s) / q) + std::abs(e.v - word_float(v[k].t) / q);
            }
            if (score < best) best = score, result = t, previous = &f == &frames_.front();
        });
    }
    if (!result) return nullptr; // a clipped strip still needs the general comparison
    ProgramResult& pr = programs_[{kick.upload, kick.program}];
    const Frame& f = previous ? frames_.front() : frames_.back();
    for (u32 k = 0; k < 6; ++k) result[k].kicked = true;
    for (u32 j = 0; j < 2; ++j) {
        const Expected* t = result + j * 3;
        const auto face = face_drawn(f, t);
        if (!face || !in_raster(f, t[0]) || !in_raster(f, t[1]) || !in_raster(f, t[2])) continue;
        ++pr.faces;
        if (!v[2 + j].drawing) ++pr.faces_undrawn, t->undrawn = *face;
        else if (*face) t->drawn = true;
        else ++pr.faces_only_vu1;
    }
    return result;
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
    // Identify the triangle before testing its size or facing. A tiny skinned
    // face can coincide with a different material's back face. Rejecting the
    // small candidate first would assign its drawing kick to the wrong mesh.
    float best = 1e30f;
    std::array<unsigned, 3> best_order{};
    const bool flip = type == 4 && v.queued % 2 == 0;
    const Expected* found = nullptr;
    const Expected* other_side = nullptr;
    const Frame* owner = nullptr;
    for (const Frame& f : frames_)
        at_place(f, kick.upload, x[2], y[2], q[2], [&](u32 i) {
            const Expected* t = &f.vertices[i / 3 * 3];
            if (!in_raster(f, t[0]) || !in_raster(f, t[1]) || !in_raster(f, t[2])) return; // the programs' clipping redraws it
            const auto distance = [&](u32 k, u32 c) {
                const Expected& e = t[k];
                const float dx = std::abs(e.x16 - x[c]), dy = std::abs(e.y16 - y[c]);
                if (dx > kPlace || dy > kPlace || !near_in_q(e.q, q[c], kPlaceQ)) return 1e30f;
                // Compare the three packed coordinates. Tiny differences in Q
                // between coincident sheets must not override the strip order.
                float d = dx + dy + std::abs(e.z - float(corner[c]->z));
                d += std::abs(e.r - corner[c]->r) + std::abs(e.g - corner[c]->g) +
                     std::abs(e.b - corner[c]->b) + std::abs(e.a - corner[c]->a);
                if (e.textured && (v.prim & 0x110) == 0x10 && q[c] != 0) {
                    const float du = std::abs(e.u - word_float(corner[c]->s) / q[c]);
                    const float dv = std::abs(e.v - word_float(corner[c]->t) / q[c]);
                    d += (du + dv) / kMatchUv;
                }
                return d;
            };
            const u32 a = (i + 1) % 3, b = (i + 2) % 3;
            // Two sides can have identical corners, colours and UVs. Match
            // strip neighbours before falling back to the strip's parity:
            // a new kick can start part way along the original strip.
            const float forward = distance(a, flip) + distance(b, !flip);
            const float reverse = distance(a, !flip) + distance(b, flip);
            const float d = distance(i % 3, 2) + std::min(forward, reverse);
            if (d >= 1e30f || d > best) return;
            const auto same = [&](const Expected& e, const GifVertex& p) {
                return e.mesh == t->mesh && std::abs(e.x16 - (p.x - ox)) <= kPlace &&
                       std::abs(e.y16 - (p.y - oy)) <= kPlace && near_in_q(e.q, word_float(p.q), kPlaceQ);
            };
            // RenderWare's strip expansion keeps the completing corner last.
            const auto adjacent = [&](const Expected* triangle, size_t index) {
                const GifVertex* p = kick.vertices.data() + index;
                return same(triangle[2], p[2]) &&
                       ((same(triangle[0], p[0]) && same(triangle[1], p[1])) ||
                        (same(triangle[0], p[1]) && same(triangle[1], p[0])));
            };
            const bool completes = i % 3 == 2;
            unsigned neighbours = 0;
            if (type == 4 && completes) {
                // The native list omits degenerate joints. The adjoining
                // triangle may be several corners away in the original strip.
                if (i >= 5 && t[-1].mesh == t->mesh) {
                    for (size_t j = last; j > 2 && last - j + 3 < v.queued; --j)
                        if (adjacent(t - 3, j - 3)) { ++neighbours; break; }
                }
                if (i + 3 < f.vertices.size() && t[3].mesh == t->mesh) {
                    for (size_t j = last + 1; j < kick.vertices.size() && kick.vertices[j].queued == v.queued + j - last; ++j)
                        if (adjacent(t + 3, j - 2)) { ++neighbours; break; }
                }
            }
            const std::array<unsigned, 3> order{neighbours, completes, forward <= reverse};
            if (d < best || order > best_order) {
                best = d, found = t, owner = &f, best_order = order;
            }
        });
    if (!found) return; // not a triangle of the lists
    const auto face = face_drawn(*owner, found);
    if (!face) return;
    // Some meshes contain the same surface twice with opposite winding.
    // A strip may restart with either parity, so its parity alone cannot
    // identify the copy. When every attribute is identical and culling
    // selects exactly one side, compare coverage of the common surface.
    if (owner->culls[found->mesh] != graphics::MeshCull::None) {
        const auto identical = [](const Expected& a, const Expected& b) {
            return a.x16 == b.x16 && a.y16 == b.y16 && a.z == b.z && a.q == b.q &&
                   a.u == b.u && a.v == b.v && a.r == b.r && a.g == b.g &&
                   a.b == b.b && a.a == b.a && a.fog == b.fog;
        };
        at_place(*owner, kick.upload, found[2].x16, found[2].y16, found[2].q, [&](u32 i) {
            if (i % 3 != 2 || other_side) return;
            const Expected* t = &owner->vertices[i - 2];
            if (t != found && t->mesh == found->mesh && identical(found[2], t[2]) &&
                identical(found[0], t[1]) && identical(found[1], t[0])) other_side = t;
        });
    }
    const Expected* visible = *face ? found : other_side;
    if (visible) (v.drawing ? visible->drawn : visible->undrawn) = true;
    ProgramResult& pr = programs_[{kick.upload, kick.program}];
    if (other_side) ++pr.faces_two_sided;
    ++pr.faces;
    if (!v.drawing) ++pr.faces_undrawn;
    if (visible || !v.drawing) return;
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
        const bool particles = render::vu1::program(k.upload).path == render::vu1::Path::Particle;
        const Expected* quad = nullptr;
        size_t start = 0;
        bool previous = false;
        for (size_t index = 0; index < k.vertices.size(); ++index) {
            const GifVertex& v = k.vertices[index];
            const float vx = static_cast<float>(v.x) - ox, vy = static_cast<float>(v.y) - oy;
            if (particles && (!quad || index == start + 4)) {
                start = index;
                quad = match_quad(k, start, ox, oy, previous);
            }
            if (!quad) {
                for (const Frame& f : frames_)
                    at_place(f, k.upload, vx, vy, word_float(v.q), [&](u32 i) { f.vertices[i].kicked = true; });
                compare_face(k, index, ox, oy);
            }
            if (!v.drawing) {
                ++skipped_not_drawing_;
                continue;
            }
            ++kicked_;
            Match best;
            if (quad) {
                best.vertex = &quad[index == start + 2 ? 2 : 5];
                best.frame = previous ? &frames_.front() : &frames_.back();
            } else {
                match(v, vx, vy, frames_.back(), k, best);
                if (frames_.size() > 1 && (best.distance || best.depth || !best.same_view))
                    match(v, vx, vy, frames_.front(), k, best);
            }
            const Expected* e = best.vertex;
            if (e) ++(best.frame == &frames_.back() ? matched_current_ : matched_previous_);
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
            const auto& matched_frame = *best.frame;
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
            const auto depth_bin = bucket(e->z - static_cast<float>(v.z));
            ++depth_hist_[depth_bin];
            if (inside) ++depth_inside_[depth_bin];
            const bool fogging = (v.prim & 0x20) != 0; // PRIM.FGE: the GS uses F only then
            if (inside && depth_bin) ++pr.depth_off_inside;
            if (!inside) check_guard(k, *e, v, ox, oy);
            if (fogging) {
                const auto fog_bin = bucket(e->fog - v.fog);
                ++fog_hist_[fog_bin];
                if (inside) {
                    ++fog_inside_[fog_bin];
                    if (fog_bin) ++pr.fog_off_inside;
                }
            }
            if (fogging && std::abs(e->fog - v.fog) >= 1.5f) {
                if (!bad) bad = &bad_by_present_[frames_seen_];
                ++(*bad)[2];
            }
            (dc < kMatchColour ? pr.colour_exact : pr.colour_off) += 1;
            if (e->has_variants) {
                const size_t sk = e->skinned ? 1 : 0;
                u32 variant = 0;
                float best_d = 1e30f;
                for (u32 vi = 0; vi < kVariants; ++vi) {
                    const auto& c3 = e->variant[vi];
                    const float d = std::max({std::abs(c3[0] - v.r), std::abs(c3[1] - v.g), std::abs(c3[2] - v.b)});
                    ++variant_hist_[sk][vi][bucket(d)];
                    if (d + 0.25f < best_d) best_d = d, variant = vi;
                }
                ++variant_best_[sk][variant];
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
                const Frame& ef = matched_frame;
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
    hist("fog_difference_inside", fog_inside_);
    hist("depth_difference", depth_hist_);
    hist("depth_difference_inside", depth_inside_);
    out.key("guard_intersections").begin_object()
        .field("matched", guard_.matched).field("fogged", guard_.fogged)
        .field("strip_joins", guard_.strip_joins).field("join_original_depth_off", guard_.join_depth_off)
        .field("join_original_depth_off_by_one", guard_.join_depth_one)
        .field("original_depth_off_by_one", guard_.source_depth_one)
        .field("original_depth_off", guard_.source_depth_off).field("original_fog_off", guard_.source_fog_off)
        .field("depth_off", guard_.depth_off).field("fog_off", guard_.fog_off).end_object();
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
            .field("depth_off_inside", r.depth_off_inside).field("fog_off_inside", r.fog_off_inside)
            .field("uv_example", r.uv_example)
            .field("matched", r.matched)
            .field("unmatched", r.unmatched).field("unmatched_inside", r.unmatched_inside)
            .field("unmatched_near_plane", r.unmatched_near_plane)
            .field("faces", r.faces).field("faces_undrawn", r.faces_undrawn)
            .field("faces_two_sided", r.faces_two_sided)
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
