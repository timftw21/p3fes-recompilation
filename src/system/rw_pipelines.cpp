// RenderWare 3.7.0.2's PS2 pipelines as the game runs them (DESIGN.txt section 4; knowledge/renderware.tsv,
// knowledge/vu1_programs.md). Step 5 (RenderWare 3D). The node bodies and their callbacks stay translated; the natives
// here are observed (they run first, record what the call means and change no register).
//
// Nothing here reads a VIF code, a DMA chain or a GIF tag: the geometry is read as data in its VIF unpack formats from
// the instanced mesh the pipeline hands to its callbacks, and the draw is recorded by its meaning.

#include <cstdio>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>
#include <map>
#include <string>

#include "cpu/runtime.h"
#include "system/guest_memory.h"
#include "system/natives.h"
#include "system/services.h"

namespace p3fes::system {

namespace {

using cpu::Context;

// A diagnostic for whoever identifies a pipeline callback: with P3FES_PIPE_DUMP=<count> the first <count> calls of each
// observed function print their arguments and the memory they point to (one level).

void probe(const char* name, Context& c) {
    static const char* env = std::getenv("P3FES_PIPE_DUMP");
    if (!env) return;
    static std::map<std::string, int> seen;
    const int limit = std::atoi(env);
    const int n = ++seen[name];
    if (n > limit) return;
    std::fprintf(stderr, "PIPE %s call %d: a0=%08x a1=%08x a2=%08x a3=%08x ra=%08x\n", name, n, arg32(c, 0), arg32(c, 1),
                 arg32(c, 2), arg32(c, 3), static_cast<u32>(c.gpr[31].lo));
    // P3FES_PIPE_DEEP=1: the pipe data's mesh header (+0xc) and instance data (+0x10) in full, and what they point to.
    if (std::getenv("P3FES_PIPE_DEEP")) {
        const auto dump = [](const char* label, u32 p, u32 bytes) {
            if (p < 0x0010'0000 || p >= 0x0200'0000 || (p & 3)) return;
            std::fprintf(stderr, "  %s at %08x:", label, p);
            for (u32 k = 0; k < bytes; k += 4) {
                if (k % 16 == 0) std::fprintf(stderr, "\n   +%03x:", k);
                std::fprintf(stderr, " %08x", rd32(p + k));
            }
            std::fprintf(stderr, "\n");
        };
        const u32 pd = arg32(c, 0);
        if (pd >= 0x0010'0000 && pd < 0x0200'0000) {
            for (const u32 off : {0x0Cu, 0x10u}) {
                const u32 p = rd32(pd + off);
                dump(off == 0x0C ? "mesh header" : "instance data", p, 0x100);
                for (u32 k = 0; k < 0x100; k += 4) {
                    const u32 q = rd32(p + k);
                    if (q >= 0x0010'0000 && q < 0x0200'0000 && !(q & 3)) dump("  ->", q, 0x80);
                }
            }
        }
    }
    // P3FES_PIPE_DEEP=2 (the bridge only): the atomic, its frame, its geometry with the arrays it points to, the material
    // and the camera the draw goes to.
    if (const char* deep = std::getenv("P3FES_PIPE_DEEP"); deep && deep[0] == '2' && std::string(name) == "0x4a0e00") {
        const auto dump = [](const char* label, u32 p, u32 bytes) {
            if (p < 0x0010'0000 || p >= 0x0200'0000 || (p & 3)) return;
            std::fprintf(stderr, "  %s at %08x:", label, p);
            for (u32 k = 0; k < bytes; k += 4) {
                if (k % 16 == 0) std::fprintf(stderr, "\n   +%03x:", k);
                std::fprintf(stderr, " %08x", rd32(p + k));
            }
            std::fprintf(stderr, "\n");
        };
        const u32 pd = arg32(c, 0);
        const u32 atomic = rd32(pd + 8), frame = rd32(atomic + 4), geometry = rd32(atomic + 0x18);
        dump("atomic", atomic, 0x60);
        dump("frame", frame, 0xB0);
        dump("geometry", geometry, 0x90);
        for (u32 k = 0x20; k < 0x80; k += 4) dump("  geometry array", rd32(geometry + k), 0x60);
        dump("material", rd32(pd + 0x3C), 0x40);
        dump("camera", graphics_state().camera.address, 0xA0);
    }
    for (unsigned i = 0; i < 4; ++i) {
        const u32 p = arg32(c, i);
        if (p < 0x0010'0000 || p >= 0x0200'0000 || (p & 3)) continue;
        std::fprintf(stderr, "  arg%u at %08x:", i, p);
        for (u32 k = 0; k < 0x60; k += 4) {
            if (k % 16 == 0) std::fprintf(stderr, "\n   +%02x:", k);
            std::fprintf(stderr, " %08x", rd32(p + k));
        }
        std::fprintf(stderr, "\n");
        for (u32 k = 0; k < 0x60; k += 4) {
            const u32 q = rd32(p + k);
            if (q < 0x0010'0000 || q >= 0x0200'0000 || (q & 3)) continue;
            std::fprintf(stderr, "    [arg%u+%02x] -> %08x:", i, k, q);
            for (u32 m = 0; m < 0x30; m += 4) std::fprintf(stderr, " %08x", rd32(q + m));
            std::fprintf(stderr, "\n");
        }
    }
}

} // namespace

void ps2all_record(cpu::Context& c); // below

namespace natives {

// The PS2All pipeline's bridge callback (callback 3 of the node's set: the stock RpMeshPS2AllBridge at 0x004a0e00 every
// PS2All and PS2AllMat pipeline of the game uses; knowledge/renderware.tsv). Called once per mesh with the pipe data
// (RxPS2AllPipeData: +0 the node's data, +4 the callbacks, +8 the atomic, +0xc the mesh header, +0x10 the instance data,
// +0x2c the RpMesh, +0x3c the material's surface properties, +0x44 the material colour). Observed: the translated bridge
// goes on and builds the VU1 upload packet, which nothing reads; this records what the draw means (DESIGN.txt section 4):
// the mesh's vertices as data, the atomic's frame and the camera, the material, as one DrawMesh. A geometry that is
// native (no vertex arrays; the PS2 clusters only) is counted and not drawn yet (knowledge/vu1_programs.md).
void rw_probe_4a0e00(Context& c) {
    probe("0x4a0e00", c); // P3FES_PIPE_DUMP: off unless set
    ps2all_record(c);
}

// The Atlus pipelines' own bridge callbacks (the table at 0x006b4ee4: callback 3 of the custom pipelines) take the same pipe
// data as the stock bridge. They are bound the same way (EXPERIMENT: that their meshes are standard geometry and that a0 is
// the pipe data is checked by ps2all_record's guards and by the picture).
#define P3FES_BRIDGE(fn)                                                                                               \
    void fn(Context& c) { ps2all_record(c); }
P3FES_BRIDGE(rw_bridge_472970)
P3FES_BRIDGE(rw_bridge_472270)
P3FES_BRIDGE(rw_bridge_46e170)
P3FES_BRIDGE(rw_bridge_46c5b0)
P3FES_BRIDGE(rw_bridge_46cd90)
P3FES_BRIDGE(rw_bridge_46d6f0)
#undef P3FES_BRIDGE

// The bridge of the second PS2All callback set (0x006b5060 and 0x006b50f0: no instance test, 0x004a26d0 allocates the
// instance, 0x004a2780 instances, this bridges, 0x004a2ba0 after the mesh; object set-up 0x004a2560).
void rw_bridge_4a2790(Context& c) { probe("0x4a2790", c); }

} // namespace natives

namespace natives {
graphics::GsState rw_draw_state(GraphicsState& g); // system/graphics.cpp
}

namespace {

bool guest_ok(u32 p) { return p >= 0x0010'0000 && p < 0x0200'0000 && !(p & 3); }
float rdf(u32 a) { return guest_read<float>(a); }

// 4 x 4 row-vector matrix product: out = a * b (RenderWare's p' = p * M). `a` and `b` are RwMatrix in guest memory (right, up,
// at, pos as float4 each; the fourth float of each row is flags or padding, taken as 0, 0, 0, 1).
void matrix_from_rw(u32 address, float out[16]) {
    for (u32 row = 0; row < 4; ++row) {
        for (u32 col = 0; col < 3; ++col) out[row * 4 + col] = rdf(address + 16 * row + 4 * col);
        out[row * 4 + 3] = row == 3 ? 1.0f : 0.0f;
    }
}
void matrix_multiply(const float a[16], const float b[16], float out[16]) {
    for (u32 r = 0; r < 4; ++r)
        for (u32 col = 0; col < 4; ++col) {
            float s = 0;
            for (u32 k = 0; k < 4; ++k) s += a[r * 4 + k] * b[k * 4 + col];
            out[r * 4 + col] = s;
        }
}

} // namespace

// Records one PS2All mesh as a DrawMesh (see rw_probe_4a0e00).
void ps2all_record(Context& c) {
    GraphicsState& g = graphics_state();
    const u32 pd = arg32(c, 0);
    if (!guest_ok(pd)) return;
    const u32 atomic = rd32(pd + 8), header = rd32(pd + 0xC), mesh = rd32(pd + 0x2C);
    if (!guest_ok(atomic) || !guest_ok(header) || !guest_ok(mesh)) return void(++g.ps2all_skip_reason[0]), void(++g.ps2all_skipped);
    u32 geometry = rd32(atomic + 0x18), frame = rd32(atomic + 4);
    const u32 camera = g.camera.address;
    if (!guest_ok(camera)) return void(++g.ps2all_skip_reason[1]), void(++g.ps2all_skipped);
    u32 flags = 0, vertex_count = 0, positions = 0, texcoords = 0, prelit = 0, normals = 0;
    if (guest_ok(geometry) && guest_ok(frame)) {
        // An atomic: its RpGeometry's morph target 0.
        flags = rd32(geometry + 8), vertex_count = rd32(geometry + 0x14);
        const u32 morph_targets = rd32(geometry + 0x18), targets = rd32(geometry + 0x5C);
        if ((flags & 0x0100'0000) != 0 || vertex_count == 0 || vertex_count > 0xFFFF || morph_targets == 0 || !guest_ok(targets))
            return void(++g.ps2all_native), void(++g.ps2all_skip_reason[2]);
        positions = rd32(targets + 0x14), texcoords = rd32(geometry + 0x34), prelit = rd32(geometry + 0x30);
        if (flags & 0x10) normals = rd32(targets + 0x18); // rpGEOMETRYNORMALS: RpMorphTarget::normals
    } else {
        // Not an atomic: the pipe data of a pipeline whose object is the engine's own (a fixed mesh in the image, 0x0077dec0;
        // the 2D-like quads), or a world sector. Not drawn here.
        return void(++g.ps2all_skip_reason[1]), void(++g.ps2all_skipped);
    }
    const u32 indices = rd32(mesh), index_count = rd32(mesh + 4), material = rd32(mesh + 8);    // The indices are 16-bit (2-byte aligned), the others words.
    if (!guest_ok(positions) || indices < 0x0010'0000 || indices >= 0x0200'0000 || (indices & 1) || index_count < 3 ||
        index_count > 0xFFFF || !guest_ok(material))
        return void(++g.ps2all_skip_reason[3]), void(++g.ps2all_skipped);

    // The vertices of the mesh as data: RpGeometry's morph target 0 positions, the first texture coordinate set and the
    // prelit colours (RwRGBA bytes, 0 to 255; the GS's units scale them by 0x80 / 255), as a triangle list. Decoded once
    // and cached by a hash of what they are made from (the arrays' addresses and sizes, the mesh header's serial number
    // and a sample of the bytes of each array): the game does not edit a geometry it draws, and one that is freed and
    // made again at the same place differs in its sample (UNVERIFIED for a geometry edited in place).
    constexpr float kScale = 128.0f / 255.0f;
    const bool textured = (flags & 4) != 0 && guest_ok(texcoords);
    const bool prelit_ok = (flags & 8) != 0 && guest_ok(prelit);
    const bool has_normals = (flags & 0x10) != 0 && guest_ok(normals);
    const bool lights = (flags & 0x20) != 0 && has_normals; // rpGEOMETRYLIGHT (V-PS2ALL-LIGHTING)
    const bool strip = (rd32(header) & 1) != 0;
    u64 key = 0xCBF29CE484222325ull;
    const auto mix = [&](u64 v) { key = (key ^ v) * 0x100000001B3ull, key ^= key >> 29; };
    const auto sample = [&](u32 address, u32 bytes) {
        if (address < 0x0010'0000 || address + bytes > 0x0200'0000) return;
        for (u32 k = 0; k + 8 <= bytes; k += 8) mix(rd64(address + k));
    };
    mix(geometry), mix(mesh), mix(positions), mix(texcoords), mix(prelit), mix(normals), mix(indices), mix(flags),
        mix(rd32(header)), mix(rd32(header + 4)), mix(vertex_count), mix(index_count), mix(strip);
    sample(positions, std::min<u32>(vertex_count * 12, 96)), sample(positions + vertex_count * 12 - 32 * (vertex_count > 3), 32);
    sample(indices, std::min<u32>(index_count * 2 & ~7u, 64)), sample(texcoords, textured ? std::min<u32>(vertex_count * 8, 32) : 0);
    sample(prelit, prelit_ok ? std::min<u32>(vertex_count * 4 & ~7u, 32) : 0);
    sample(normals, has_normals ? std::min<u32>(vertex_count * 12, 48) : 0);
    std::shared_ptr<const GraphicsState::Ps2AllMesh> cached;
    if (const auto it = g.ps2all_cache.find(key); it != g.ps2all_cache.end()) {
        cached = it->second;
        ++g.ps2all_cache_hits;
    } else {
        // The vertex colour: the prelit colour; without one, white for a geometry that is not lit and 0 for one that is
        // (its lights give it its colour). Alpha is the prelit alpha or 1.
        const auto vertex = [&](u32 index) {
            graphics::Vertex v;
            index = std::min(index, vertex_count - 1);
            v.x = rdf(positions + 12 * index), v.y = rdf(positions + 12 * index + 4), v.z = rdf(positions + 12 * index + 8);
            if (textured) v.u = rdf(texcoords + 8 * index), v.v = rdf(texcoords + 8 * index + 4);
            if (prelit_ok) {
                const u32 rgba = rd32(prelit + 4 * index);
                v.r = float(rgba & 255) * kScale, v.g = float((rgba >> 8) & 255) * kScale, v.b = float((rgba >> 16) & 255) * kScale;
                v.a = float(rgba >> 24) * kScale;
            } else {
                v.r = v.g = v.b = lights ? 0.0f : 128.0f;
                v.a = 128.0f;
            }
            v.fog = 255.0f;
            return v;
        };
        auto built = std::make_shared<GraphicsState::Ps2AllMesh>();
        std::vector<graphics::Vertex>& out = built->vertices;
        std::vector<float>& out_normals = built->normals;
        const auto emit = [&](u32 index) {
            out.push_back(vertex(index));
            if (has_normals) {
                index = std::min(index, vertex_count - 1);
                out_normals.push_back(rdf(normals + 12 * index)), out_normals.push_back(rdf(normals + 12 * index + 4));
                out_normals.push_back(rdf(normals + 12 * index + 8));
            }
        };
        const auto index_at = [&](u32 i) { return u32{guest_read<u16>(indices + 2 * i)}; };
        if (strip) {
            for (u32 i = 0; i + 3 <= index_count; ++i) {
                u32 a = index_at(i), b = index_at(i + 1), d = index_at(i + 2);
                if (a == b || b == d || a == d) continue; // a degenerate triangle joins strips
                if (i & 1) std::swap(b, d);
                emit(a), emit(b), emit(d);
            }
        } else {
            for (u32 i = 0; i + 3 <= index_count; i += 3) emit(index_at(i)), emit(index_at(i + 1)), emit(index_at(i + 2));
        }
        if (g.ps2all_cache.size() > 20000) g.ps2all_cache.clear(); // a bound, not a policy
        cached = g.ps2all_cache.emplace(key, std::move(built)).first->second;
        ++g.ps2all_cache_misses;
    }
    std::vector<graphics::Vertex> debug_copy;
    const std::vector<graphics::Vertex>* triangles = &cached->vertices;
    if (triangles->empty()) return;
    // The transform: the atomic's frame (its LTM, at +0x50) then the camera's view matrix (+0x20, which already maps the
    // view window to 0 to 1: V-PS2ALL-TRANSFORM), and the camera's constants (RwCamera: projectionType +0x14,
    // recipViewWindow +0x70 and viewOffset +0x78 for the record, near +0x80, far +0x84, zScale +0x8c, zShift +0x90, the
    // frame buffer raster +0x60).
    graphics::MeshTransform t;
    float world[16], view[16];
    matrix_from_rw(frame + 0x50, world);
    matrix_from_rw(camera + 0x20, view);
    matrix_multiply(world, view, t.model_view);
    t.recip_view_window[0] = rdf(camera + 0x70), t.recip_view_window[1] = rdf(camera + 0x74);
    t.view_offset[0] = rdf(camera + 0x78), t.view_offset[1] = rdf(camera + 0x7C);
    t.near_plane = rdf(camera + 0x80), t.far_plane = rdf(camera + 0x84);
    t.z_scale = rdf(camera + 0x8C), t.z_shift = rdf(camera + 0x90);
    t.projection = rd32(camera + 0x14) == 2 ? 2.0f : 1.0f; // RwCamera::projectionType (rwPARALLEL 2)
    if (const u32 raster = rd32(camera + 0x60); guest_ok(raster))
        t.raster_w = static_cast<float>(rd32(raster + 0xC)), t.raster_h = static_cast<float>(rd32(raster + 0x10));
    // The material: its colour modulates the vertex colour (rpGEOMETRYMODULATEMATERIALCOLOR), its texture is the raster
    // of its RwTexture.
    const u32 colour = rd32(material + 4);
    if (flags & 0x40)
        for (u32 k = 0; k < 4; ++k) t.colour_scale[k] = float((colour >> (8 * k)) & 255) / 255.0f;
    // The lights (V-PS2ALL-LIGHTING), read where RenderWare's lighting set-up 0x004a06c0 reads them for the microprogram,
    // at the moment of the draw (the game changes the set between its passes): the current world (the word at 0x00960074)
    // and its global light list (+0x3c; a light's link is at +0x34). Each light that lights atomics (flags bit 0) adds:
    // an ambient light (subType 2) its colour times the material's ambient coefficient (+0xc), a directional one (1) its
    // colour times the diffuse coefficient (+0x14) along the `at` axis of its frame's LTM. The point and spot lights of
    // the world sectors the atomic is in (atomic +0x64, a sector's lights at +0x40) are counted, not applied.
    if (lights) {
        t.lit = 1.0f;
        for (u32 r = 0; r < 3; ++r)
            for (u32 k = 0; k < 3; ++k) t.normal_matrix[r * 4 + k] = rdf(frame + 0x50 + 16 * r + 4 * k);
        const float surface_ambient = rdf(material + 0xC), surface_diffuse = rdf(material + 0x14);
        u32 directional = 0;
        if (const u32 w = rd32(0x0096'0074); guest_ok(w)) {
            for (u32 link = rd32(w + 0x3C), k = 0; link != w + 0x3C && guest_ok(link) && k < 64; link = rd32(link), ++k) {
                const u32 light = link - 0x34, word = rd32(light);
                if (!((word >> 16) & 1)) continue; // rpLIGHTLIGHTATOMICS
                const u32 kind = (word >> 8) & 255;
                const float rgb[3] = {rdf(light + 0x18), rdf(light + 0x1C), rdf(light + 0x20)};
                if (kind == 2) {
                    for (u32 c3 = 0; c3 < 3; ++c3) t.ambient[c3] += rgb[c3] * surface_ambient;
                } else if (kind == 1 && directional < 4) {
                    const u32 lf = rd32(light + 4);
                    if (!guest_ok(lf)) continue;
                    float d[3] = {rdf(lf + 0x70), rdf(lf + 0x74), rdf(lf + 0x78)};
                    const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                    if (len <= 0.0f) continue;
                    for (u32 c3 = 0; c3 < 3; ++c3) {
                        t.light_direction[directional][c3] = d[c3] / len;
                        t.light_colour[directional][c3] = rgb[c3] * surface_diffuse;
                    }
                    ++directional;
                }
            }
        }
        t.ambient[3] = static_cast<float>(directional);
        for (u32 tie = rd32(atomic + 0x64), k = 0; tie != atomic + 0x64 && guest_ok(tie) && k < 32; tie = rd32(tie), ++k) {
            const u32 sector = rd32(tie + 8);
            if (!guest_ok(sector)) continue;
            for (u32 lt = rd32(sector + 0x40), m = 0; lt != sector + 0x40 && guest_ok(lt) && m < 32; lt = rd32(lt), ++m)
                if (guest_ok(rd32(lt + 8))) ++g.ps2all_local_lights;
        }
        ++g.ps2all_lit;
    }
    graphics::GsState s = natives::rw_draw_state(g);
    s.textured = false, s.texture = 0, s.palette = 0, s.texture_is_target = false;
    if (const u32 texture = rd32(material); textured && guest_ok(texture)) {
        if (const auto it = g.rasters.find(rd32(texture)); it != g.rasters.end()) {
            s.textured = true, s.texture = it->second.handle, s.palette = it->second.palette;
            s.texture_is_target = it->second.is_target;
        }
    }
    // The GS colour of 1.0: the bridge scales the material colour by 128 / 255 / 255 when the draw is textured (PRIM's TME,
    // the word at gp - 0x4f30) and by 1 / 255 when it is not (0x004a1038; V-PS2ALL-LIGHTING).
    t.colour_unit[0] = textured && guest_ok(rd32(material)) ? 128.0f : 255.0f;
    s.blend = true, s.blend_a = 0, s.blend_b = 1, s.blend_c = 0, s.blend_d = 1; // source alpha over (UNVERIFIED)
    // A diagnostic: P3FES_PS2ALL_DEBUG=1 draws every mesh as opaque red, to see where the transform puts it.
    if (static const bool debug = std::getenv("P3FES_PS2ALL_DEBUG") != nullptr; debug) {
        debug_copy = *triangles;
        for (graphics::Vertex& v : debug_copy) v.r = 128, v.g = 0, v.b = 0, v.a = 128;
        triangles = &debug_copy;
        for (float& k : t.colour_scale) k = 1.0f;
        t.lit = 0.0f;
        t.colour_unit[0] = 128.0f;
        s.textured = false;
    }
    ++g.ps2all_flags[flags];
    g.list.set_state(s);
    g.list.draw_mesh(triangles->data(), static_cast<u32>(triangles->size()), t,
                     cached->normals.size() == triangles->size() * 3 ? cached->normals.data() : nullptr);
    ++g.ps2all_draws;
    g.ps2all_triangles += triangles->size() / 3;
}} // namespace p3fes::system
