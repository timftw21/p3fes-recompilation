// RenderWare 3.7.0.2's PS2 pipelines as the game runs them (DESIGN.txt section 4; knowledge/renderware.tsv,
// knowledge/vu1_programs.md). Step 5 (RenderWare 3D). The node bodies and their callbacks stay translated; the natives
// here are observed (they run first, record what the call means and change no register).
//
// Nothing here reads a VIF code, a DMA chain or a GIF tag: the geometry is read as data in its VIF unpack formats from
// the instanced mesh the pipeline hands to its callbacks, and the draw is recorded by its meaning.

#include <cstdio>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <vector>
#include <map>
#include <string>

#include "common/fast_hash.h"
#include "cpu/runtime.h"
#include "render/vu1_model.h"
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
    // P3FES_PIPE_FROM=<present>: count and print only from that present on.
    static const u64 from = std::getenv("P3FES_PIPE_FROM") ? std::strtoull(std::getenv("P3FES_PIPE_FROM"), nullptr, 10) : 0;
    if (graphics_state().presents < from) return;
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

// RenderWare's skin set-up for an atomic (0x0046b510: (atomic, skin)), observed: it fills the skin matrix cache with this
// atomic's bone matrices before its meshes are bridged (V-PS2ALL-SKIN). Called by the skin pipelines' instance callbacks
// 0x004718a0 (0x00471b34) and 0x0046eb90 (0x0046ee24).
void skin_matrices_observe(Context& c) {
    GraphicsState& g = graphics_state();
    g.skin_atomic = arg32(c, 0);
    ++g.skin_serial;
}

// The bridge of the second PS2All callback set (0x006b5060 and 0x006b50f0: no instance test, 0x004a26d0 allocates the
// instance, 0x004a2780 instances, this bridges, 0x004a2ba0 after the mesh; object set-up 0x004a2560): RenderWare's
// immediate mode 3D (Im3D, G-RW-IM3D). Observed: im3d_record (below) records the draw.
void im3d_record(Context& c);
void rw_bridge_4a2790(Context& c) {
    probe("0x4a2790", c);
    im3d_record(c);
}

} // namespace natives

namespace natives {
void record_raster_residency(GraphicsState& g, GraphicsState::RasterRecord& r);
graphics::GsState rw_draw_state(GraphicsState& g); // system/graphics.cpp
graphics::GsState rw_mesh_state(GraphicsState& g); // system/graphics.cpp
GraphicsState::RasterRecord* adopt_raster(GraphicsState& g, u32 raster); // system/graphics.cpp (G-RW-ADOPT)
void bind_raster_texture(GraphicsState& g, const GraphicsState::RasterRecord& raster, graphics::GsState& state); // system/graphics.cpp (G-RW-CAMTEX)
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
// The environment matrix of MatFX's environment map (0x0046b060, V-PS2ALL-ENVMAP), its 3 x 3 part as rows: the atomic's
// LTM times the inverse of the environment frame's LTM (only the inverse when the atomic's object type byte is 0xff),
// made orthonormal (0x004c2fb0 when the product is not flagged so). Translations do not move normals, so only the 3 x 3
// parts are used. False when the frame's matrix cannot be inverted.
bool env_matrix(u32 atomic_ltm, u32 env_ltm, bool with_atomic, float out[9]) {
    float e[9];
    for (u32 r = 0; r < 3; ++r)
        for (u32 c = 0; c < 3; ++c) e[r * 3 + c] = rdf(env_ltm + 16 * r + 4 * c);
    const float det = e[0] * (e[4] * e[8] - e[5] * e[7]) - e[1] * (e[3] * e[8] - e[5] * e[6]) + e[2] * (e[3] * e[7] - e[4] * e[6]);
    if (!(std::abs(det) > 1e-12f)) return false;
    const float inv[9] = {(e[4] * e[8] - e[5] * e[7]) / det, (e[2] * e[7] - e[1] * e[8]) / det, (e[1] * e[5] - e[2] * e[4]) / det,
                          (e[5] * e[6] - e[3] * e[8]) / det, (e[0] * e[8] - e[2] * e[6]) / det, (e[2] * e[3] - e[0] * e[5]) / det,
                          (e[3] * e[7] - e[4] * e[6]) / det, (e[1] * e[6] - e[0] * e[7]) / det, (e[0] * e[4] - e[1] * e[3]) / det};
    if (with_atomic) {
        for (u32 r = 0; r < 3; ++r) {
            const u32 row = atomic_ltm + 16 * r;
            const float x = rdf(row), y = rdf(row + 4), z = rdf(row + 8);
            for (u32 c = 0; c < 3; ++c) out[r * 3 + c] = x * inv[c] + y * inv[3 + c] + z * inv[6 + c];
        }
    } else {
        std::copy_n(inv, 9, out);
    }
    // Orthonormal: at kept in direction, up made perpendicular to it, right to both (Gram-Schmidt; UNVERIFIED against
    // RenderWare's own order, which only matters for a scaled or sheared frame).
    const auto dot = [](const float* x, const float* y) { return x[0] * y[0] + x[1] * y[1] + x[2] * y[2]; };
    const auto normalise = [&](float* x) {
        const float l = std::sqrt(dot(x, x));
        if (l > 0) x[0] /= l, x[1] /= l, x[2] /= l;
    };
    float* right = out;
    float* up = out + 3;
    float* at = out + 6;
    normalise(at);
    const float ua = dot(up, at);
    for (u32 k = 0; k < 3; ++k) up[k] -= ua * at[k];
    normalise(up);
    const float ra = dot(right, at), ru = dot(right, up);
    for (u32 k = 0; k < 3; ++k) right[k] -= ra * at[k] + ru * up[k];
    normalise(right);
    return true;
}

void matrix_multiply(const float a[16], const float b[16], float out[16]) {
    for (u32 r = 0; r < 4; ++r)
        for (u32 col = 0; col < 4; ++col) {
            float s = 0;
            for (u32 k = 0; k < 4; ++k) s += a[r * 4 + k] * b[k * 4 + col];
            out[r * 4 + col] = s;
        }
}

graphics::MeshTransform camera_transform(u32 camera, u32 ltm) {
    graphics::MeshTransform t;
    float view[16];
    matrix_from_rw(camera + 0x20, view);
    if (guest_ok(ltm)) {
        float world[16];
        matrix_from_rw(ltm, world);
        matrix_multiply(world, view, t.model_view);
    } else {
        std::copy_n(view, 16, t.model_view);
    }
    t.recip_view_window[0] = rdf(camera + 0x70), t.recip_view_window[1] = rdf(camera + 0x74);
    t.view_offset[0] = rdf(camera + 0x78), t.view_offset[1] = rdf(camera + 0x7C);
    t.near_plane = rdf(camera + 0x80), t.far_plane = rdf(camera + 0x84);
    t.z_scale = rdf(camera + 0x8C), t.z_shift = rdf(camera + 0x90);
    t.projection = rd32(camera + 0x14) == 2 ? 2.0f : 1.0f;
    if (const u32 raster = rd32(camera + 0x60); guest_ok(raster))
        t.raster_w = static_cast<float>(rd32(raster + 0xC)), t.raster_h = static_cast<float>(rd32(raster + 0x10));
    return t;
}

bool use_texture(GraphicsState& g, graphics::GsState& st, u32 texture) {
    if (!guest_ok(texture)) return false;
    const u32 raster = rd32(texture);
    auto it = g.rasters.find(raster);
    if (it == g.rasters.end() && natives::adopt_raster(g, raster)) it = g.rasters.find(raster);
    if (it == g.rasters.end()) return false;
    auto& resource = it->second;
    natives::bind_raster_texture(g, resource, st);
    // The native bridge replaces the driver call that makes the material raster resident.
    const bool indexed = resource.psm == 0x13 || resource.psm == 0x14;
    const u32 needed = (1u << st.mip_levels) - 1;
    if (!resource.is_target && ((resource.available_levels & needed) != needed || (indexed && !resource.palette))) {
        natives::record_raster_residency(g, resource);
        st.palette = resource.palette;
    }
    const u32 modes = rd32(texture + 0x50);
    st.wrap_s = ((modes >> 8) & 0xF) == 3 ? 1 : 0, st.wrap_t = ((modes >> 12) & 0xF) == 3 ? 1 : 0;
    const u32 filter = modes & 0xFF;
    st.bilinear = rw_bilinear(filter);
    st.mip_filter = rw_mip_filter(filter);
    return true;
}

} // namespace

// Records one PS2All mesh as a DrawMesh (see rw_probe_4a0e00).
void ps2all_record(Context& c) {
    GraphicsState& g = graphics_state();
    const u32 pd = arg32(c, 0);
    if (!guest_ok(pd)) return;
    const u32 object = rd32(pd + 8), header = rd32(pd + 0xC), mesh = rd32(pd + 0x2C);
    if (!guest_ok(object) || !guest_ok(header) || !guest_ok(mesh)) return void(++g.ps2all_skip_reason[0]), void(++g.ps2all_skipped);
    const bool is_sector = rd32(object) == 0xFFFF'FFFFu; // RpWorldSector's leaf type
    const u32 world = rd32(0x0096'0074);
    const u32 geometry = is_sector ? 0 : rd32(object + 0x18), frame = is_sector ? 0 : rd32(object + 4);
    const u32 camera = g.camera.address;
    if (!guest_ok(camera)) return void(++g.ps2all_skip_reason[1]), void(++g.ps2all_skipped);
    u32 flags = 0, vertex_count = 0, positions = 0, texcoords = 0, texcoords2 = 0, prelit = 0, normals = 0;
    if (is_sector) {
        if (!guest_ok(world)) return void(++g.ps2all_skip_reason[1]), void(++g.ps2all_skipped);
        flags = rd32(world + 8);
        if (flags & 0x0100'0000u) return void(++g.ps2all_native), void(++g.ps2all_skip_reason[2]);
        vertex_count = guest_read<u16>(object + 0x82);
        positions = rd32(object + 8), prelit = rd32(object + 0x30), texcoords = rd32(object + 0x10);
        if (flags & 0x80) texcoords2 = rd32(object + 0x14);
        if (flags & 0x10) normals = rd32(object + 0x0C); // four packed bytes per world-space normal
    } else if (guest_ok(geometry) && guest_ok(frame)) {
        // An atomic: its RpGeometry's morph target 0.
        flags = rd32(geometry + 8), vertex_count = rd32(geometry + 0x14);
        const u32 morph_targets = rd32(geometry + 0x18), targets = rd32(geometry + 0x5C);
        if ((flags & 0x0100'0000) != 0 || vertex_count == 0 || vertex_count > 0xFFFF || morph_targets == 0 || !guest_ok(targets))
            return void(++g.ps2all_native), void(++g.ps2all_skip_reason[2]);
        positions = rd32(targets + 0x14), texcoords = rd32(geometry + 0x34), prelit = rd32(geometry + 0x30);
        if (flags & 0x80) texcoords2 = rd32(geometry + 0x38);
        if (flags & 0x10) normals = rd32(targets + 0x18); // rpGEOMETRYNORMALS: RpMorphTarget::normals
    } else {
        // Other pipeline objects, including the fixed mesh at 0x0077dec0, have their own vertex layouts.
        return void(++g.ps2all_skip_reason[1]), void(++g.ps2all_skipped);
    }
    const u32 indices = rd32(mesh), index_count = rd32(mesh + 4), material = rd32(mesh + 8);    // The indices are 16-bit (2-byte aligned), the others words.
    if (!vertex_count || !guest_ok(positions) || indices < 0x0010'0000 || indices >= 0x0200'0000 || (indices & 1) || index_count < 3 ||
        index_count > 0xFFFF || !guest_ok(material))
        return void(++g.ps2all_skip_reason[3]), void(++g.ps2all_skipped);

    // The vertices of the mesh as data: RpGeometry's morph target 0 positions, the first texture coordinate set and the
    // prelit colours (RwRGBA bytes, 0 to 255; the GS's units scale them by 0x80 / 255), as a triangle list. Decoded once
    // and cached by the complete source arrays, topology and flags so in-place vertex edits take effect.
    constexpr float kScale = 128.0f / 255.0f;
    // rpGEOMETRYTEXTURED (4) or rpGEOMETRYTEXTURED2 (0x80: two coordinate sets; the first is the material texture's, the
    // second a light map's): the dormitory room's walls and floor are TEXTURED2 (V-PS2ALL-UV).
    const bool textured = (flags & 0x84) != 0 && guest_ok(texcoords);
    // MatFX's dual pass uses the second coordinate set (V-PS2ALL-MATFX).
    const bool textured2 = guest_ok(texcoords2);
    // RpSkin (V-PS2ALL-SKIN): the skin plugin's geometry extension, whose offset is the word at 0x0095de18: +0 the bone
    // count, +0x14 four bone numbers a vertex (a byte each), +0x18 four float weights a vertex.
    const u32 skin_offset = rd32(0x0095'DE18), skin = !is_sector && skin_offset ? rd32(geometry + skin_offset) : 0;
    const u32 bone_count = guest_ok(skin) ? rd32(skin) : 0, bone_index = guest_ok(skin) ? rd32(skin + 0x14) : 0,
              bone_weight = guest_ok(skin) ? rd32(skin + 0x18) : 0;
    const bool skinned_geometry = bone_count > 0 && bone_count <= 256 && guest_ok(bone_index) && guest_ok(bone_weight);
    const bool prelit_ok = (flags & 8) != 0 && guest_ok(prelit);
    const bool has_normals = (flags & 0x10) != 0 && guest_ok(normals);
    const bool lights = (flags & 0x20) != 0 && has_normals; // rpGEOMETRYLIGHT (V-PS2ALL-LIGHTING)
    const bool strip = (rd32(header) & 1) != 0;
    // The key: the scalars through a short serial mix, each source array through the wide hash of its bytes (the range is
    // one stretch of RAM whichever mirror the address is in, so it is read in place).
    u64 key = 0xCBF29CE484222325ull;
    const auto mix = [&](u64 v) { key = (key ^ v) * 0x100000001B3ull, key ^= key >> 29; };
    const auto hash_array = [&](u32 address, u32 bytes) {
        if (!guest_ram_range(address, bytes)) return false;
        mix(bytes);
        mix(hash_wide(guest_ptr(address), bytes));
        return true;
    };
    mix(is_sector), mix(geometry), mix(mesh), mix(flags), mix(strip), mix(vertex_count), mix(index_count);
    if (!hash_array(positions, vertex_count * 12) || !hash_array(indices, index_count * 2) ||
        (textured && !hash_array(texcoords, vertex_count * 8)) ||
        (textured2 && !hash_array(texcoords2, vertex_count * 8)) ||
        (prelit_ok && !hash_array(prelit, vertex_count * 4)) ||
        (has_normals && !hash_array(normals, vertex_count * (is_sector ? 4 : 12))) ||
        (skinned_geometry && (!hash_array(bone_index, vertex_count * 4) || !hash_array(bone_weight, vertex_count * 16))))
        return void(++g.ps2all_skip_reason[3]), void(++g.ps2all_skipped);
    mix(textured), mix(textured2), mix(prelit_ok), mix(has_normals), mix(skinned_geometry);
    std::shared_ptr<const GraphicsState::Ps2AllMesh> cached;
    // A mesh seen before is drawn by reference: the draw list holds the cached mesh and the renderer its GPU copy. A mesh
    // seen for the first time is copied into the list as before, so one whose arrays change every frame (a new key each
    // time, never a hit) never gets a GPU copy. The draws below that make their own vertices (a UV transform, MatFX's
    // second pass with a matrix, the diagnostic colour) copy as well.
    bool by_reference = false;
    if (const auto it = g.ps2all_cache.find(key); it != g.ps2all_cache.end()) {
        cached = it->second;
        by_reference = true;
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
            built->source.push_back(static_cast<u16>(std::min(index, vertex_count - 1)));
            if (skinned_geometry) {
                const u32 k = std::min(index, vertex_count - 1);
                graphics::SkinVertex sv;
                sv.bones = rd32(bone_index + 4 * k);
                for (u32 j = 0; j < 4; ++j) sv.weights[j] = rdf(bone_weight + 16 * k + 4 * j);
                built->skin.push_back(sv);
            }
            if (textured2) {
                const u32 k = std::min(index, vertex_count - 1);
                built->uv2.push_back(rdf(texcoords2 + 8 * k)), built->uv2.push_back(rdf(texcoords2 + 8 * k + 4));
            }
            if (has_normals) {
                // As the PS2 instance data holds them (V-PS2ALL-NORMALS): a signed byte, trunc(n * 127), which the programs
                // scale by 1 / 128 (I = 0.0078125) and never renormalize. A world sector stores the byte already.
                index = std::min(index, vertex_count - 1);
                for (u32 k = 0; k < 3; ++k) {
                    const float n = is_sector ? float(guest_read<s8>(normals + 4 * index + k))
                                              : std::clamp(std::trunc(rdf(normals + 12 * index + 4 * k) * 127.0f), -128.0f, 127.0f);
                    out_normals.push_back(n / 128.0f);
                }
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
    const float* mesh_normals = cached->normals.size() == triangles->size() * 3 ? cached->normals.data() : nullptr;
    // Skinning (V-PS2ALL-SKIN). A skinned geometry (above) drawn right after RenderWare's skin set-up 0x0046b510 ran for its
    // atomic: that function filled the matrix cache (the pointer at 0x0095de1c, 64 bytes a bone) with each bone's
    // skin-to-bone matrix times the bone's LTM times the inverse of the atomic's LTM (or identities when the atomic has no
    // hierarchy), so the cache takes a bind-pose vertex to the atomic's own space and the transform below stays the same.
    // The matrices go into the draw list's bone pool once per set-up (every mesh of the atomic shares them) and the vertex
    // shader (VSMeshSkin) weights each vertex through its four bones, as the program does.
    const graphics::SkinVertex* skin_of = nullptr;
    u32 first_bone = 0, bone_set = 0;
    if (skinned_geometry && object == g.skin_atomic && cached->skin.size() == triangles->size()) {
        if (const u32 cache = rd32(0x0095'DE1C); guest_ok(cache)) {
            if (g.skin_done_serial != g.skin_serial || g.skin_list_generation != g.list.generation) {
                g.skin_bones.resize(size_t{bone_count} * 12);
                for (u32 b = 0; b < bone_count; ++b)
                    for (u32 row = 0; row < 4; ++row)
                        for (u32 col = 0; col < 3; ++col) g.skin_bones[b * 12 + row * 3 + col] = rdf(cache + 64 * b + 16 * row + 4 * col);
                g.skin_first_bone = g.list.add_bones(g.skin_bones.data(), bone_count);
                g.skin_bone_count = bone_count;
                g.skin_done_serial = g.skin_serial, g.skin_list_generation = g.list.generation;
                ++g.ps2all_bone_sets;
            }
            skin_of = cached->skin.data(), first_bone = g.skin_first_bone, bone_set = g.skin_bone_count;
            ++g.ps2all_skinned;
            g.ps2all_skin_vertices += triangles->size();
        }
    }
    // The transform: the atomic's frame (its LTM, at +0x50) then the camera's view matrix (+0x20, which already maps the
    // view window to 0 to 1: V-PS2ALL-TRANSFORM), and the camera's constants (RwCamera: projectionType +0x14,
    // recipViewWindow +0x70 and viewOffset +0x78 for the record, near +0x80, far +0x84, zScale +0x8c, zShift +0x90, the
    // frame buffer raster +0x60).
    graphics::MeshTransform t = camera_transform(camera, is_sector ? 0 : frame + 0x50);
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
        if (!is_sector) {
            // The programs light in object space: the lights come in through M^T / s^2 (VU1 quadwords 976 to 978, each row
            // 1 / s long) and are scaled back by s (quadword 979.w), so a scaled atomic is lit as if it were not scaled
            // (V-PS2ALL-LIGHT-SCALE). s is the length of the LTM's up row (0.90218 for a character whose right row is
            // 0.9499 long: the VU1 reference machine shows 0.9022). The normal matrix is therefore the LTM over s.
            const float ux = rdf(frame + 0x60), uy = rdf(frame + 0x64), uz = rdf(frame + 0x68);
            const float s = std::sqrt(ux * ux + uy * uy + uz * uz);
            const float inv = s > 0.0f ? 1.0f / s : 1.0f;
            for (u32 r = 0; r < 3; ++r)
                for (u32 k = 0; k < 3; ++k) t.normal_matrix[r * 4 + k] = rdf(frame + 0x50 + 16 * r + 4 * k) * inv;
        }
        const float surface_ambient = rdf(material + 0xC), surface_diffuse = rdf(material + 0x14);
        u32 directional = 0;
        if (guest_ok(world)) {
            for (u32 link = rd32(world + 0x3C), k = 0; link != world + 0x3C && guest_ok(link) && k < 64; link = rd32(link), ++k) {
                const u32 light = link - 0x34, word = rd32(light);
                if (!((word >> 16) & (is_sector ? 2u : 1u))) continue; // rpLIGHTLIGHTWORLD or rpLIGHTLIGHTATOMICS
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
        const auto count_local_lights = [&](u32 sector_address) {
            const u32 head = sector_address + 0x40;
            for (u32 lt = rd32(head), m = 0; lt != head && guest_ok(lt) && m < 32; lt = rd32(lt), ++m)
                if (guest_ok(rd32(lt + 8))) ++g.ps2all_local_lights;
        };
        if (is_sector) {
            count_local_lights(object);
        } else {
            const u32 head = object + 0x64;
            for (u32 tie = rd32(head), k = 0; tie != head && guest_ok(tie) && k < 32; tie = rd32(tie), ++k) {
                const u32 attached_sector = rd32(tie + 8);
                if (guest_ok(attached_sector)) count_local_lights(attached_sector);
            }
        }
        ++g.ps2all_lit;
    }
    graphics::GsState s = natives::rw_mesh_state(g);
    s.textured = false, s.texture = 0, s.palette = 0, s.texture_is_target = false;
    s.target_texture_size[0] = s.target_texture_size[1] = 0;
    // A texture's raster (the RwTexture's word +0) as the renderer's handle, and its own addressing and filter: the bridges
    // set CLAMP from the RwTexture's address modes (+0x50 bits 8-11 for U, 12-15 for V; 3 is clamp) and TEX1 from its
    // filter mode (the low byte of +0x50, through 0x0049ca50 or 0x004f1e40), not from the render states.
    if (textured) use_texture(g, s, rd32(material));
    if (static const bool ext_debug = std::getenv("P3FES_EXT_DEBUG") != nullptr; ext_debug) {
        const u32 ext_offset = rd32(0x007D'2CF0 - 0x45B8), ext = ext_offset ? rd32(material + ext_offset) : 0;
        static std::map<u32, int> seen_ext;
        if (guest_ok(ext) && rd32(ext + 0x80) != 0 && seen_ext[material]++ == 0) {
            std::fprintf(stderr, "ext material %08x present %llu index %u flags %08x verts %u texture raster %08x object %08x frame %08x\n",
                         material, static_cast<unsigned long long>(g.presents),
                         rd32(ext + 0x80), flags, vertex_count, guest_ok(rd32(material)) ? rd32(rd32(material)) : 0, object, frame);
            for (u32 k = 0; k < 0x90; k += 4) std::fprintf(stderr, "%s%08x", k % 32 == 0 ? "\n    " : " ", rd32(ext + k));
            std::fprintf(stderr, "\n");
            for (const u32 off : {0x00u, 0x04u, 0x40u})
                if (const u32 p = rd32(ext + off); guest_ok(p)) {
                    std::fprintf(stderr, "    ext+%02x -> %08x:", off, p);
                    for (u32 k = 0; k < 0x40; k += 4) std::fprintf(stderr, " %08x", rd32(p + k));
                    std::fprintf(stderr, "\n");
                }
        }
    }
    if (static const bool tex_debug = std::getenv("P3FES_TEX_DEBUG") != nullptr; tex_debug && (!s.textured || (flags & 0x80))) {
        static std::map<u64, int> seen;
        if (seen[(u64{geometry} << 32) | material]++ == 0) {
            std::fprintf(stderr, "%s mesh: geometry %08x flags %08x verts %u material %08x texture %08x raster %08x callbacks %08x ra %08x uv2 %08x\n",
                         s.textured ? "textured2" : "untextured", geometry, flags, vertex_count, material, rd32(material),
                         guest_ok(rd32(material)) ? rd32(rd32(material)) : 0, rd32(pd + 4), static_cast<u32>(c.gpr[31].lo),
                         rd32(geometry + 0x38));
            std::fprintf(stderr, "  material words:");
            for (u32 k = 0; k < 0x40; k += 4) std::fprintf(stderr, " %08x", rd32(material + k));
            std::fprintf(stderr, "\n");
            const auto dump = [](const char* label, u32 p, u32 bytes) {
                if (!guest_ok(p)) return;
                std::fprintf(stderr, "  %s %08x:", label, p);
                for (u32 k = 0; k < bytes; k += 4) std::fprintf(stderr, "%s%08x", k % 32 == 0 ? "\n    " : " ", rd32(p + k));
                std::fprintf(stderr, "\n");
            };
            dump("pipe data", pd, 0x50);
            dump("node data (pd+0)", rd32(pd), 0xc0);
            dump("instance (pd+0x10)", rd32(pd + 0x10), 0x80);
            dump("callbacks (pd+4)", rd32(pd + 4), 0x20);
        }
    }
    // The GS colour of 1.0: the bridge scales the material colour by 128 / 255 / 255 when the draw is textured (PRIM's TME,
    // the word at gp - 0x4f30) and by 1 / 255 when it is not (0x004a1038; V-PS2ALL-LIGHTING).
    t.colour_unit[0] = textured && guest_ok(rd32(material)) ? 128.0f : 255.0f;
    // The fog (V-PS2ALL-FOG): with FOGENABLE (PRIM's FGE) the program computes each vertex's F from the constants the
    // driver's camera update 0x004eec20 puts in VU memory: the end is RwCamera::farPlane (+0x84) when the word at gp - 0x41dc
    // is set, else the driver's own fog distance (the float at gp - 0x41e0, set by 0x004d7ff8), and the scale is
    // -255 / (end - RwCamera::fogPlane (+0x88)).
    if (s.fog) {
        constexpr u32 kGp = 0x007D'2CF0;
        const float fog_plane = rdf(camera + 0x88);
        const float end = rd32(kGp - 0x41DC) != 0 ? rdf(camera + 0x84) : rdf(kGp - 0x41E0);
        if (end - fog_plane != 0.0f) {
            t.colour_unit[1] = 1.0f, t.colour_unit[2] = end, t.colour_unit[3] = -255.0f / (end - fog_plane);
            ++g.ps2all_fogged;
        }
    }
    // MatFX (V-PS2ALL-MATFX): RenderWare's material effects data, the material extension whose offset is the word at
    // gp - 0x45b8 (two effect slots of 0x40 bytes, each with its type at +0x20, the effect at +0x80), chooses the bridge
    // (0x0046ea80 and the table at 0x006b4ee4: 0 none, the stock bridge; 1 bump map; 2 environment map; 3 bump and
    // environment map; 4 dual; 5 UV transform; 6 dual with UV transform).
    constexpr u32 kGpWord = 0x007D'2CF0;
    const u32 fx_offset = rd32(kGpWord - 0x45B8), fx = fx_offset ? rd32(material + fx_offset) : 0;
    const u32 effect = guest_ok(fx) ? rd32(fx + 0x80) : 0;
    ++g.ps2all_bridge_index[(effect & 0xFFFF) | ((flags & 0x80) ? 0x10000u : 0u)];
    // The blend (V-PS2ALL-BLEND), as the bridges set PRIM's ABE and TEST's ATE in the driver's images: the material colour's
    // alpha is not 255 (pipe data +0x47, written to the vertex alpha flag at gp - 0x423c), or the base texture has alpha.
    // The stock and UV transform bridges (0x004a0e00, 0x00472270) count a raster of format 1555 or 8888 (cFormat & 0xf 1
    // or 5) as alpha and turn the alpha test on only then; the dual and environment bridges (0x0046cd90, 0x0046d6f0,
    // 0x0046e170, 0x00472970) count anything but 888 (6) and always turn it on. ALPHA_1 is the render state's: no bridge
    // writes it, so it stays what rw_draw_state read.
    {
        const u32 base_texture = rd32(material), base_raster = textured && guest_ok(base_texture) ? rd32(base_texture) : 0;
        const u32 format = guest_ok(base_raster) ? (guest_read<u8>(base_raster + 0x23) & 0xFu) : 6u;
        const bool dual_rules = effect == 2 || effect == 3 || effect == 4 || effect == 6;
        const bool texture_alpha = guest_ok(base_raster) && (dual_rules ? format != 6 : (format == 1 || format == 5));
        const bool vertex_alpha = guest_read<u8>(pd + 0x47) != 0xFF;
        s.blend = texture_alpha || vertex_alpha;
        s.alpha_test = dual_rules || texture_alpha;
        ++g.ps2all_blended[s.blend ? 1 : 0];
    }
    // The UV transform (effects 5 and 6): the base coordinates go through the 2D affine part of the RwMatrix at slot +0
    // (right.xy, up.xy, pos.xy: u' = u right.x + v up.x + pos.x, v' = u right.y + v up.y + pos.y; a null matrix is the
    // identity, 0x00472ffc), which the bridge 0x00472970 puts in the program's constants beside the dual one.
    const auto uv_transform = [](u32 matrix, float& u, float& v) {
        if (!guest_ok(matrix)) return;
        const float nu = u * rdf(matrix) + v * rdf(matrix + 0x10) + rdf(matrix + 0x30);
        const float nv = u * rdf(matrix + 4) + v * rdf(matrix + 0x14) + rdf(matrix + 0x34);
        u = nu, v = nv;
    };
    if ((effect == 5 || effect == 6) && s.textured && guest_ok(rd32(fx))) {
        g.matfx_vertices = *triangles;
        for (graphics::Vertex& v : g.matfx_vertices) uv_transform(rd32(fx), v.u, v.v);
        triangles = &g.matfx_vertices;
        ++g.ps2all_uv_transformed;
    }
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
    // The bones a skinned draw takes (none when the mesh is not skinned for this draw).
    const u32 draw_first_bone = skin_of ? first_bone : 0, draw_bones = skin_of ? bone_set : 0;
    const bool cached_triangles = by_reference && triangles == &cached->vertices;
    if (cached_triangles)
        g.list.draw_cached(cached, t, false, draw_first_bone, draw_bones);
    else
        g.list.draw_mesh(triangles->data(), static_cast<u32>(triangles->size()), t, mesh_normals, skin_of, first_bone, bone_set);
    // The dual pass (effects 4 and 6): the program draws the triangles a second time in the GS's second context with the
    // second texture (slot +0x00 for effect 4, the second slot +0x40 for effect 6), the second coordinate set (through the
    // RwMatrix at +0x04 for effect 6), PRIM TME, ABE and IIP (0x258, FGE from the pipe data), ALPHA_2 the slot's word +0x28,
    // FOGCOL the slot's +0x30 (0x01000000: the render state's), TEST_2 the slot's +0x38 with the depth test of TEST_1
    // (0x00472970, 0x0046e170). The vertex colours are the first pass's (UNVERIFIED: what the program gives the second).
    if ((effect == 4 || effect == 6) && textured2 && cached->uv2.size() == cached->vertices.size() * 2) {
        const u32 slot = effect == 4 ? fx : fx + 0x40, dual_matrix = effect == 6 ? rd32(fx + 4) : 0;
        graphics::GsState s2 = s;
        if (use_texture(g, s2, rd32(slot))) {
            const u64 alpha = rd64(slot + 0x28), fogcol = rd64(slot + 0x30);
            const u64 test = rd64(slot + 0x38) | (rd64(kGpWord - 0x42B0) & 0x70000ull);
            s2.blend = true;
            s2.blend_a = alpha & 3, s2.blend_b = (alpha >> 2) & 3, s2.blend_c = (alpha >> 4) & 3, s2.blend_d = (alpha >> 6) & 3;
            s2.blend_fix = static_cast<u8>(alpha >> 32);
            s2.alpha_test = (test & 1) != 0;
            s2.alpha_method = (test >> 1) & 7, s2.alpha_ref = static_cast<u8>(test >> 4), s2.alpha_fail = (test >> 12) & 3;
            if (fogcol != 0x0100'0000ull)
                s2.fog_colour[0] = static_cast<u8>(fogcol), s2.fog_colour[1] = static_cast<u8>(fogcol >> 8),
                s2.fog_colour[2] = static_cast<u8>(fogcol >> 16);
            g.list.set_state(s2);
            if (by_reference && !guest_ok(dual_matrix) && triangles != &debug_copy) {
                // No matrix (effect 4): the cached triangles with the second coordinate set as they are.
                g.list.draw_cached(cached, t, true, draw_first_bone, draw_bones);
            } else {
                g.matfx_dual_vertices = *triangles;
                for (size_t i = 0; i < g.matfx_dual_vertices.size(); ++i) {
                    graphics::Vertex& v = g.matfx_dual_vertices[i];
                    v.u = cached->uv2[2 * i], v.v = cached->uv2[2 * i + 1];
                    uv_transform(dual_matrix, v.u, v.v);
                }
                g.list.draw_mesh(g.matfx_dual_vertices.data(), static_cast<u32>(g.matfx_dual_vertices.size()), t, mesh_normals,
                                 skin_of, first_bone, bone_set);
            }
            ++g.ps2all_dual_passes;
        }
    }
    // The environment map pass (effect 2, V-PS2ALL-ENVMAP): the bridge 0x0046cd90 reads slot 0 (+0 the environment
    // frame, null for the camera's; +4 the texture; +8 the coefficient; +0x28 ALPHA; +0x30 FOGCOL; +0x38 TEST), computes
    // the environment matrix with 0x0046b060 and gives the program its rows with the coefficient (0x0046d5a0 to
    // 0x0046d5c0); the program (the group at 0x006d16d0) draws the triangles again in the second context with texture
    // coordinates from the normal and the first pass's colour times the coefficient.
    // P3FES_NO_ENVMAP=1 (a diagnostic) leaves the environment pass out, to compare.
    static const bool no_envmap = std::getenv("P3FES_NO_ENVMAP") != nullptr;
    if (effect == 2 && mesh_normals && !no_envmap) {
        graphics::GsState s2 = s;
        u32 env_frame = rd32(fx);
        if (!guest_ok(env_frame))
            if (const u32 cam = rd32(0x0096'0070); guest_ok(cam)) env_frame = rd32(cam + 4);
        graphics::MeshTransform te = t;
        float m[9];
        if (guest_ok(env_frame) && use_texture(g, s2, rd32(fx + 4)) &&
            env_matrix(frame + 0x50, env_frame + 0x50, !is_sector, m)) {
            for (u32 r = 0; r < 3; ++r)
                for (u32 c3 = 0; c3 < 3; ++c3) te.env[r * 4 + c3] = m[r * 3 + c3];
            te.env[12] = 1.0f, te.env[13] = rdf(fx + 8);
            const u64 alpha = rd64(fx + 0x28), fogcol = rd64(fx + 0x30);
            const u64 test = rd64(fx + 0x38) | (rd64(kGpWord - 0x42B0) & 0x70000ull);
            s2.blend = true;
            s2.blend_a = alpha & 3, s2.blend_b = (alpha >> 2) & 3, s2.blend_c = (alpha >> 4) & 3, s2.blend_d = (alpha >> 6) & 3;
            s2.blend_fix = static_cast<u8>(alpha >> 32);
            s2.alpha_test = (test & 1) != 0;
            s2.alpha_method = (test >> 1) & 7, s2.alpha_ref = static_cast<u8>(test >> 4), s2.alpha_fail = (test >> 12) & 3;
            if (fogcol != 0x0100'0000ull)
                s2.fog_colour[0] = static_cast<u8>(fogcol), s2.fog_colour[1] = static_cast<u8>(fogcol >> 8),
                s2.fog_colour[2] = static_cast<u8>(fogcol >> 16);
            g.list.set_state(s2);
            if (cached_triangles)
                g.list.draw_cached(cached, te, false, draw_first_bone, draw_bones);
            else
                g.list.draw_mesh(triangles->data(), static_cast<u32>(triangles->size()), te, mesh_normals, skin_of, first_bone,
                                 bone_set);
            ++g.ps2all_env_passes;
            if (static const bool ext_debug = std::getenv("P3FES_EXT_DEBUG") != nullptr; ext_debug) {
                static u64 last_present = ~0ull;
                if (g.presents != last_present) {
                    last_present = g.presents;
                    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f, z0 = 1e30f, z1 = -1e30f;
                    u32 in_front = 0;
                    for (const graphics::Vertex& v : *triangles) {
                        const auto sv = render::vu1::ps2all_transform(te, v.x, v.y, v.z);
                        z0 = std::min(z0, sv.camera_z), z1 = std::max(z1, sv.camera_z);
                        if (sv.camera_z <= te.near_plane) continue;
                        ++in_front;
                        x0 = std::min(x0, sv.x), y0 = std::min(y0, sv.y), x1 = std::max(x1, sv.x), y1 = std::max(y1, sv.y);
                    }
                    std::fprintf(stderr, "env pass at present %llu camera %08x raster %ux%u material %08x verts %zu in front %u window %.0f,%.0f-%.0f,%.0f z %.1f..%.1f\n",
                                 static_cast<unsigned long long>(g.presents), camera, static_cast<u32>(t.raster_w),
                                 static_cast<u32>(t.raster_h), material, triangles->size(), in_front, x0, y0, x1, y1, z0, z1);
                }
            }
        }
    }
    ++g.ps2all_draws;
    g.ps2all_triangles += triangles->size() / 3;
}

// The PTank position instancer (0x0047fa00) uses the same odd polynomial for
// sine and cosine on angles folded into the interval from -pi/2 to pi/2.
static float ptank_sine(float x) {
    const float x2 = x * x, x4 = x2 * x2, x8 = x4 * x4;
    return std::bit_cast<float>(0xbe2aaaa4u) * x * x2 + std::bit_cast<float>(0xb94fb21fu) * x * x2 * x4
         + std::bit_cast<float>(0x3c08873eu) * x * x4 + x + std::bit_cast<float>(0x362e9c14u) * x * x8;
}

void natives::rw_bridge_ptank(Context& c) {
    GraphicsState& g = graphics_state();
    const u32 pd = arg32(c, 0), camera = g.camera.address;
    if (!guest_ok(pd) || !guest_ok(camera)) return;
    const u32 atomic = rd32(pd + 8);
    if (!guest_ok(atomic)) return;
    const u32 tank = rd32(atomic + rd32(0x007D'2CF0 - 0x4580));
    if (!guest_ok(tank)) return;
    const u32 count = rd32(tank + 4), data = tank + 0x50;
    if (!count || count > rd32(tank) || count > 0xffff) return;

    // These instancers build camera-facing quads with a position, size,
    // rotation and RGBA per particle, and a shared or per-particle UV rectangle.
    const u32 flags = rd32(data + 0x58);
    const bool shared_uv = rd32(tank + 0x2c) == 0x0048'5ef0;
    if (rd32(tank + 0x28) != 0x0047'e9e0 || rd32(tank + 0x30) != 0x0048'38e0 ||
        (!shared_uv && rd32(tank + 0x2c) != 0x0048'5750)) return;
    struct Cluster {
        u32 base, stride;
        u32 at(u32 i) const { return base + stride * i; }
    };
    const auto cluster = [&](u32 offset) { return Cluster{rd32(data + offset), rd32(data + offset + 4)}; };
    const Cluster pos = cluster(4), size = cluster(0x1c), colour = cluster(0x24), rotation = cluster(0x34);
    const Cluster uv = shared_uv ? Cluster{data + 0x90, 0} : cluster(0x3c);
    const auto valid = [count](Cluster src, u32 bytes) {
        return src.base && guest_ram_range(src.base, u64{count - 1} * src.stride + bytes);
    };
    if (!valid(pos, 12) || !valid(size, 8) || !valid(colour, 4) || !valid(rotation, 4) || !valid(uv, 16)) return;

    // 0x00479590 prepares the horizontal and vertical axes for the position callback.
    const bool fixed_axes = (flags & 0x8000) != 0;
    const u32 basis = fixed_axes ? data + 0xb0 : rd32(camera + 4) + 0x50;
    float right[3], up[3];
    for (u32 k = 0; k < 3; ++k) {
        right[k] = rdf(basis + 4 * k) * (fixed_axes ? 0.5f : -0.5f);
        up[k] = rdf(basis + 0x10 + 4 * k) * 0.5f;
    }

    auto state = rw_draw_state(g);
    state.textured = false, state.texture = state.palette = 0, state.texture_is_target = false;
    const u32 texture = rd32(pd + 0x40);
    if (texture && !use_texture(g, state, texture)) return;
    const u32 driver = rd32(data + 0x4c);
    if (!guest_ok(driver)) return;
    const u64 alpha = rd64(driver + 0xb8);
    const u64 test = rd64(driver + 0xc8) | (rd64(0x007D'2CF0 - 0x42b0) & 0x70000);
    state.blend = rd32(data + 0x64) == 1;
    state.blend_a = alpha & 3, state.blend_b = (alpha >> 2) & 3, state.blend_c = (alpha >> 4) & 3;
    state.blend_d = (alpha >> 6) & 3, state.blend_fix = static_cast<u8>(alpha >> 32);
    state.alpha_test = texture && (guest_read<u8>(rd32(texture) + 0x23) & 15) != 6;
    state.alpha_method = (test >> 1) & 7, state.alpha_ref = static_cast<u8>(test >> 4), state.alpha_fail = (test >> 12) & 3;
    state.dest_alpha_test = (test >> 14) & 1, state.dest_alpha_method = (test >> 15) & 1;
    state.depth_test = (test >> 16) & 1, state.depth_method = (test >> 17) & 3;
    state.depth_mask = (rd64(0x007D'2CF0 - 0x42c0) >> 32) & 1;
    state.fog = (guest_read<u8>(pd + 0x28) & 1) != 0;
    auto transform = camera_transform(camera, 0);
    if (state.fog) {
        const float end = rd32(0x007D'2CF0 - 0x41dc) ? rdf(camera + 0x84) : rdf(0x007D'2CF0 - 0x41e0);
        const float range = end - rdf(camera + 0x88);
        if (range != 0.0f) {
            transform.colour_unit[1] = 1.0f;
            transform.colour_unit[2] = end;
            transform.colour_unit[3] = -255.0f / range;
        }
    }
    transform.colour_unit[0] = state.textured ? 128.0f : 255.0f;
    for (u32 k = 0; k < 4; ++k) transform.colour_scale[k] = guest_read<u8>(pd + 0x44 + k) / 255.0f;

    auto& vertices = g.im3d_vertices;
    vertices.clear();
    vertices.reserve(size_t{count} * 6);
    for (u32 i = 0; i < count; ++i) {
        constexpr float pi = 3.14159265358979323846f;
        const float angle = rdf(rotation.at(i));
        const float cs = ptank_sine(pi * 0.5f - std::abs(angle));
        const float sn = ptank_sine(std::max(-pi - angle, std::min(angle, pi - angle)));
        const float width = rdf(size.at(i)), height = rdf(size.at(i) + 4);
        float center[3], horizontal[3], vertical[3];
        for (u32 k = 0; k < 3; ++k) {
            center[k] = rdf(pos.at(i) + 4 * k);
            horizontal[k] = (right[k] * cs - up[k] * sn) * width;
            vertical[k] = (up[k] * cs + right[k] * sn) * height;
        }
        graphics::Vertex vertex;
        constexpr float unit = 128.0f / 255.0f;
        const u32 rgba = rd32(colour.at(i));
        vertex.r = (rgba & 255) * unit;
        vertex.g = ((rgba >> 8) & 255) * unit;
        vertex.b = ((rgba >> 16) & 255) * unit;
        vertex.a = (rgba >> 24) * unit;
        vertex.fog = 255.0f;
        graphics::Vertex corners[4];
        for (u32 j = 0; j < 4; ++j) {
            auto& v = corners[j];
            v = vertex;
            const bool plus_x = j == 1 || j == 2, plus_y = j >= 2;
            const auto coord = [&](u32 k) {
                return center[k] + (plus_x ? horizontal[k] : -horizontal[k]) + (plus_y ? vertical[k] : -vertical[k]);
            };
            v.x = coord(0), v.y = coord(1), v.z = coord(2);
            v.u = rdf(uv.at(i) + (plus_x ? 8 : 0)), v.v = rdf(uv.at(i) + (plus_y ? 4 : 12));
        }
        for (u32 j : {0u, 1u, 2u, 0u, 2u, 3u}) vertices.push_back(corners[j]);
    }
    g.list.set_state(state);
    g.list.draw_mesh(vertices.data(), static_cast<u32>(vertices.size()), transform);
}

// Rt2dPathFill's PS2fill bridge. The instancer (0x00470e10) walks the two ends of the flattened path
// toward each other, one point from each end per pair in a triangle strip.
void natives::rw_2d_fill(Context& c) {
    GraphicsState& g = graphics_state();
    const u32 pd = arg32(c, 0), camera = g.camera.address;
    if (!guest_ok(pd) || !guest_ok(camera)) return;
    const u32 stash = rd32(pd + 8), brush = rd32(0x0095'EF88);
    const u32 first = rd32(0x0095'EF98), last = rd32(0x0095'EF9C), count = rd32(0x0095'EFC4);
    if (!guest_ok(stash) || !guest_ok(brush) || count < 4 || count > 0xFFFF || (count & 1)) return;
    const u32 span = (count / 2 - 1) * 24;
    if (last < span || !guest_ram_range(first, span + 24) || !guest_ram_range(last - span, span + 24)) return;

    // PS2fill emits the projected path strip in order, with no face test (0x00741a88-0x00741b28).
    graphics::GsState state = rw_draw_state(g);
    state.blend = true; // the bridge sets material alpha to 0xfe and enables ABE
    graphics::FillBrush fill;
    fill.bounds[0] = rdf(0x0095'EFAC), fill.bounds[1] = rdf(0x0095'EFB0);
    fill.bounds[2] = rdf(0x0095'EFBC), fill.bounds[3] = rdf(0x0095'EFC0);
    constexpr float alpha_scale = std::bit_cast<float>(0x3F009A34u);
    const float rgb_scale = rd32(brush + 0x68) ? alpha_scale : 1.0f;
    for (u32 i = 0; i < 4; ++i) {
        const u32 row = brush + 24 * i;
        for (u32 k = 0; k < 4; ++k)
            fill.colour[i][k] = rdf(row + 4 * k) * (k == 3 ? alpha_scale : rgb_scale);
        fill.uv[i][0] = rdf(row + 0x10), fill.uv[i][1] = rdf(row + 0x14);
    }
    const float inset = rdf(0x0095'EFA0), z = rdf(0x0095'EF58);
    const auto vertex = [&](u32 i) {
        const u32 offset = (i / 2) * 24, p = (i & 1) ? last - offset : first + offset;
        graphics::Vertex v;
        v.x = rdf(p + 4), v.y = rdf(p + 8), v.z = z, v.fog = 255.0f;
        if (inset != 0.0f) {
            v.x -= rdf(p + 0xC) * inset;
            v.y -= rdf(p + 0x10) * inset;
        }
        return v;
    };
    auto& triangles = g.im3d_vertices;
    triangles.clear();
    graphics::Vertex a = vertex(0), b = vertex(1);
    for (u32 i = 2; i < count; ++i) {
        const graphics::Vertex next = vertex(i);
        triangles.push_back((i & 1) ? b : a);
        triangles.push_back((i & 1) ? a : b);
        triangles.push_back(next);
        a = b, b = next;
    }
    g.list.set_state(state);
    const auto transform = camera_transform(camera, rd32(stash + 4));
    g.list.draw_fill(triangles.data(), static_cast<u32>(triangles.size()), transform, fill);
}

// RenderWare's immediate mode 3D (G-RW-IM3D): RwIm3DTransform keeps the vertices in the engine's stash (0x00960548: +0 the
// transform flags, +4 the LTM or null for world space, +0xc the vertices, +0x24 the primitive type, +0x28 the indices or
// null, +0x2c the index count); RwIm3DRenderPrimitive and RwIm3DRenderIndexedPrimitive run the Im3D pipeline, whose object
// set-up 0x004a2560 puts the stash in the pipe data (+8), a fixed mesh header (0x0077dec0) with the indices in its mesh and
// a fixed material (0x0077dee0, colour 0xfeffffff), and whose bridge (this) sends the vertices to the microprogram with the
// render states' texture, blend and tests. The instancer 0x004a2bb0 reads a vertex (RxObjSpace3DVertex, 36 bytes) as the
// position at +0 (flag 8), the colour bytes R G B A at +0xc (flag 0x10) and u, v at +0x1c and +0x20 (flag 1); the
// normal at +0x10 is not sent. Recorded as one DrawMesh, unlit, through the stash's LTM and the current camera.
void natives::im3d_record(Context& c) {
    GraphicsState& g = graphics_state();
    const u32 pd = arg32(c, 0);
    // P3FES_NO_IM3D=1 (a diagnostic) leaves Im3D out, to compare.
    if (static const bool off = std::getenv("P3FES_NO_IM3D") != nullptr; off || !guest_ok(pd)) return;
    const u32 stash = rd32(pd + 8), camera = g.camera.address;
    if (!guest_ok(stash) || !guest_ok(camera)) return void(++g.im3d_skipped);
    const u32 flags = rd32(stash), ltm = rd32(stash + 4), vertices = rd32(stash + 0xC), prim = rd32(stash + 0x24);
    const u32 indices = rd32(stash + 0x28), count = rd32(stash + 0x2C);
    // rwPRIMTYPETRILIST 3, TRISTRIP 4, TRIFAN 5 (lines and points are not drawn here).
    if (!guest_ok(vertices) || count < 3 || count > 0xFFFF || prim < 3 || prim > 5 || (indices != 0 && (indices & 1)))
        return void(++g.im3d_skipped);
    constexpr float kScale = 128.0f / 255.0f;
    const auto vertex = [&](u32 index) {
        const u32 p = vertices + 36 * index;
        graphics::Vertex v;
        if (p + 36 > 0x0200'0000) return v;
        if (flags & 8) v.x = rdf(p), v.y = rdf(p + 4), v.z = rdf(p + 8);
        if (flags & 1) v.u = rdf(p + 0x1C), v.v = rdf(p + 0x20);
        if (flags & 0x10) {
            v.r = float(guest_read<u8>(p + 0xC)) * kScale, v.g = float(guest_read<u8>(p + 0xD)) * kScale;
            v.b = float(guest_read<u8>(p + 0xE)) * kScale, v.a = float(guest_read<u8>(p + 0xF)) * kScale;
        } else {
            v.r = v.g = v.b = v.a = 128.0f; // UNVERIFIED: what the program gives a vertex without a colour
        }
        v.fog = 255.0f;
        return v;
    };
    const auto index_at = [&](u32 i) { return indices ? u32{guest_read<u16>(indices + 2 * i)} : i; };
    std::vector<graphics::Vertex>& out = g.im3d_vertices;
    out.clear();
    if (prim == 3) {
        for (u32 i = 0; i + 3 <= count; i += 3) out.push_back(vertex(index_at(i))), out.push_back(vertex(index_at(i + 1))), out.push_back(vertex(index_at(i + 2)));
    } else if (prim == 4) {
        for (u32 i = 0; i + 3 <= count; ++i) {
            u32 a = index_at(i), b = index_at(i + 1), d = index_at(i + 2);
            if (a == b || b == d || a == d) continue;
            if (i & 1) std::swap(b, d);
            out.push_back(vertex(a)), out.push_back(vertex(b)), out.push_back(vertex(d));
        }
    } else {
        for (u32 i = 1; i + 2 <= count; ++i) out.push_back(vertex(index_at(0))), out.push_back(vertex(index_at(i))), out.push_back(vertex(index_at(i + 1)));
    }
    if (out.empty()) return;
    // The transform: the stash's LTM (null: the vertices are in world space) then the camera's view matrix, as the object
    // set-up 0x004a2560 multiplies them (0x004c2f30), and the camera's projection constants (V-PS2ALL-TRANSFORM).
    graphics::MeshTransform t = camera_transform(camera, ltm);
    // The colour: the vertex colour times the pipe data's material colour (+0x44), scaled by 128 / 255 / 255 when PRIM's
    // TME is set and by 1 / 255 when it is not (0x004a28dc to 0x004a2900, 0x0049cab0), as for PS2All.
    const u32 colour = rd32(pd + 0x44);
    for (u32 k = 0; k < 4; ++k) t.colour_scale[k] = float((colour >> (8 * k)) & 255) / 255.0f;
    constexpr u32 kGp = 0x007D'2CF0;
    graphics::GsState s = rw_mesh_state(g);
    const bool tme = (rd64(kGp - 0x4F30) & 0x10) != 0;
    if (!tme) s.textured = false, s.texture = 0, s.palette = 0, s.texture_is_target = false, s.target_texture_size[0] = s.target_texture_size[1] = 0;
    t.colour_unit[0] = s.textured ? 128.0f : 255.0f;
    // The blend: ABE when the material colour's alpha is not 255 (pipe data +0x47, the vertex alpha flag gp - 0x423c) or
    // the render state's texture has alpha (gp - 0x4238); the fixed material's alpha is 0xfe, so Im3D always blends
    // (0x004a27f8 to 0x004a282c). ALPHA_1 and TEST_1 are the render states' (rw_draw_state).
    s.blend = guest_read<u8>(pd + 0x47) != 0xFF || rd32(kGp - 0x4238) != 0;
    if (s.fog) {
        const float fog_plane = rdf(camera + 0x88);
        const float end = rd32(kGp - 0x41DC) != 0 ? rdf(camera + 0x84) : rdf(kGp - 0x41E0);
        if (end - fog_plane != 0.0f) t.colour_unit[1] = 1.0f, t.colour_unit[2] = end, t.colour_unit[3] = -255.0f / (end - fog_plane);
    }
    if (static const bool debug = std::getenv("P3FES_IM3D_DEBUG") != nullptr; debug) {
        static u64 last = ~0ull;
        if (g.presents != last) {
            last = g.presents;
            std::fprintf(stderr, "im3d present %llu flags %x ltm %08x prim %u count %u indices %08x camera %08x frame %u texture %u target %d blend %d abcd %u%u%u%u fix %u ztest %d zmask %d atest %d fog %d colour %08x\n",
                         static_cast<unsigned long long>(g.presents), flags, ltm, prim, count, indices, camera, s.frame, s.texture,
                         s.texture_is_target, s.blend, s.blend_a, s.blend_b, s.blend_c, s.blend_d, s.blend_fix, s.depth_test,
                         s.depth_mask, s.alpha_test, s.fog, colour);
            for (const graphics::Vertex& v : out) {
                const auto sv = render::vu1::ps2all_transform(t, v.x, v.y, v.z);
                std::fprintf(stderr, "    %.2f %.2f %.2f uv %.3f %.3f rgba %.0f %.0f %.0f %.0f -> %.1f %.1f z %.0f\n", v.x, v.y, v.z,
                             v.u, v.v, v.r, v.g, v.b, v.a, sv.x, sv.y, sv.z);
            }
        }
    }
    g.list.set_state(s);
    g.list.draw_mesh(out.data(), static_cast<u32>(out.size()), t, nullptr, nullptr, 0, 0);
    ++g.im3d_draws;
    g.im3d_triangles += out.size() / 3;
}
} // namespace p3fes::system
