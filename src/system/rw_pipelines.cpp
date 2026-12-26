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
#include "cpu/fpfast.h"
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
// The 3 x 3 part of RwMatrixInvert (0x004c32a0): the transpose of a matrix flagged orthonormal, else the cofactors over the
// determinant (0x004c2860), which counts as 1 when it is 0.
void inverse_basis(u32 ltm, float out[9]) {
    float e[9];
    for (u32 r = 0; r < 3; ++r)
        for (u32 c = 0; c < 3; ++c) e[r * 3 + c] = rdf(ltm + 16 * r + 4 * c);
    if ((rd32(ltm + 0xC) & 3) == 3) {
        for (u32 r = 0; r < 3; ++r)
            for (u32 c = 0; c < 3; ++c) out[r * 3 + c] = e[c * 3 + r];
        return;
    }
    const float det = e[0] * (e[4] * e[8] - e[5] * e[7]) - e[1] * (e[3] * e[8] - e[5] * e[6]) + e[2] * (e[3] * e[7] - e[4] * e[6]);
    const float k = det != 0.0f ? 1.0f / det : 1.0f;
    const float inv[9] = {(e[4] * e[8] - e[5] * e[7]) * k, (e[2] * e[7] - e[1] * e[8]) * k, (e[1] * e[5] - e[2] * e[4]) * k,
                          (e[5] * e[6] - e[3] * e[8]) * k, (e[0] * e[8] - e[2] * e[6]) * k, (e[2] * e[3] - e[0] * e[5]) * k,
                          (e[3] * e[7] - e[4] * e[6]) * k, (e[1] * e[6] - e[0] * e[7]) * k, (e[0] * e[4] - e[1] * e[3]) * k};
    std::copy_n(inv, 9, out);
}

// The scale the lighting set-up gives the programs with the inverse LTM (0x004a0728, V-PS2ALL-LIGHT-SCALE): 1 for an LTM
// flagged orthonormal, else the reciprocal length of the inverse's at row, or 0 for a row of zeros.
float light_scale(u32 ltm, const float inverse[9]) {
    if ((rd32(ltm + 0xC) & 3) == 3) return 1.0f;
    const float length = std::sqrt(inverse[6] * inverse[6] + inverse[7] * inverse[7] + inverse[8] * inverse[8]);
    return length > 0.0f ? 1.0f / length : 0.0f;
}

// The environment matrix of MatFX's environment map (0x0046b060, V-PS2ALL-ENVMAP), its 3 x 3 part as rows: the atomic's
// LTM times the inverse of the environment frame's LTM (only the inverse when the atomic's object type byte is 0xff),
// made orthonormal (0x004c2fb0 when the product is not flagged so). Translations do not move normals, so only the 3 x 3
// parts are used.
void env_matrix(u32 atomic_ltm, u32 env_ltm, bool with_atomic, float out[9]) {
    float inv[9];
    inverse_basis(env_ltm, inv);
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
}

// 0x3b011b50 per material byte and vertex byte (0x0049cab0): the GS colour of a white textured vertex, 128.1.
constexpr float kTexturedUnit = std::bit_cast<float>(0x3B01'1B50u) * 255.0f * 255.0f;

// RwMatrixMultiply (0x004c2f30) multiplies view rows by the LTM components in
// X, Y, Z order. VU0 rounds each product and sum separately. Keep each view
// component on the left because the VU multiplier is asymmetric.
void matrix_multiply(const float world[16], const float view[16], float out[16]) {
    for (u32 row = 0; row < 4; ++row) {
        for (u32 col = 0; col < 3; ++col) {
            u32 sum = cpu::fpu::mul_v(std::bit_cast<u32>(view[col]), std::bit_cast<u32>(world[row * 4]));
            for (u32 k = 1; k < 3; ++k)
                sum = cpu::fpu::madd_v(sum, std::bit_cast<u32>(view[k * 4 + col]), std::bit_cast<u32>(world[row * 4 + k]));
            if (row == 3) sum = cpu::fpu::add_v(sum, std::bit_cast<u32>(view[12 + col]));
            out[row * 4 + col] = std::bit_cast<float>(sum);
        }
        out[row * 4 + 3] = world[row * 4 + 3];
    }
}

// Camera update 0x004eee04..0x004eee3c computes the distance and scale with
// SUB.S and DIV.S before VU1 sees them. The driver can override the far plane.
bool set_fog(graphics::MeshTransform& t, u32 camera) {
    constexpr u32 kGp = 0x007D'2CF0;
    const u32 end = rd32(kGp - 0x41DC) ? rd32(camera + 0x84) : rd32(kGp - 0x41E0);
    const u32 range = cpu::fpu::sub_v(end, rd32(camera + 0x88));
    if (cpu::ps2f::equal(range, 0)) return false;
    t.colour_unit[1] = 1.0f;
    t.colour_unit[2] = std::bit_cast<float>(end);
    t.colour_unit[3] = std::bit_cast<float>(cpu::fpu::div_v(std::bit_cast<u32>(-255.0f), range));
    return true;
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
// The callbacks' code array is already offset by the MatFX dispatcher (0x46ead8).
// Read only the selected identity, as 0x4a122c does. No upload data is needed.
u32 select_program(u32 pd, u32 index) {
    const u32 callbacks = rd32(pd + 4);
    if (!guest_ok(callbacks)) return 0;
    const u32 table = rd32(callbacks + 0x18);
    return guest_ok(table) ? rd32(table + 4 * index) : 0;
}

u32 mesh_program(u32 pd) {
    const u32 flags = guest_read<u8>(pd + 0x28);
    return select_program(pd, ((flags & 0x20) >> 5) | ((flags & 0x18) >> 2));
}

// Atomics visit every attached sector. Use the world sphere already updated by 0x4912b0,
// and deduplicate by light address without modifying RenderWare's own visit stamps.
void local_lights(GraphicsState& g, graphics::MeshTransform& t, u32 object, u32 frame, bool sector, float diffuse, u32 used) {
    float inverse[9]{1,0,0, 0,1,0, 0,0,1}, scale = 1.0f;
    std::array<u32, std::tuple_size_v<graphics::LocalLights>> accepted;
    const auto visit = [&](u32 light) {
        if (!guest_ok(light) || used >= 124 || t.local_count >= accepted.size()) return;
        const u32 kind = guest_read<u8>(light + 1);
        if (kind < 0x80 || kind > 0x82 || !(guest_read<u8>(light + 2) & (sector ? 2 : 1))) return;
        const float radius = rdf(light + 0x14);
        const u32 lf = rd32(light + 4);
        if (!(radius > 0) || !guest_ok(lf)) return;
        const auto end = accepted.begin() + t.local_count;
        if (std::find(accepted.begin(), end, light) != end) return;
        float pos[3];
        for (u32 i = 0; i < 3; ++i) pos[i] = rdf(lf + 0x80 + 4*i);
        if (!sector) {
            float d2 = 0;
            for (u32 i = 0; i < 3; ++i) {
                const float delta = pos[i] - rdf(object + 0x2c + 4*i);
                d2 += delta * delta;
                pos[i] -= rdf(frame + 0x80 + 4*i);
            }
            const float reach = radius + rdf(object + 0x38);
            if (!(d2 < reach * reach)) return;
            if (!t.local_count) {
                inverse_basis(frame + 0x50, inverse);
                scale = light_scale(frame + 0x50, inverse);
            }
        }
        if (!t.local_count) {
            t.local_index = static_cast<u32>(g.list.local_lights.size());
            g.list.local_lights.emplace_back();
        }
        accepted[t.local_count] = light;
        auto& l = g.list.local_lights.back()[t.local_count++];
        // 0x49ff10 supplies the inverse LTM and light_scale. The programs work
        // in the mesh's space, after skinning, with radius and direction rescaled.
        for (u32 i = 0; i < 3; ++i) {
            l.colour[i] = rdf(light + 0x18 + 4*i) * diffuse;
            for (u32 j = 0; j < 3; ++j) {
                l.position[i] += pos[j] * inverse[j*3 + i];
                if (kind != 0x80) l.axis[i] += rdf(lf + 0x70 + 4*j) * inverse[j*3 + i] * scale;
            }
        }
        l.position[3] = scale / radius;
        if (kind != 0x80) {
            // MULw.xyzw scales the cone threshold too, even though the
            // direction has already been through the inverse basis.
            l.axis[3] = rdf(light + 0x28) * scale;
            const float width = scale + l.axis[3];
            l.colour[3] = kind == 0x82 && width > 0 ? 1.0f / width : -1.0f;
        }
        used += kind == 0x80 ? 2 : 3;
        ++g.ps2all_local_lights[kind - 0x80];
    };
    const auto visit_sector = [&](u32 address) {
        const u32 head = address + 0x40;
        for (u32 link = rd32(head), k = 0; link != head && guest_ok(link) && k < 1024; link = rd32(link), ++k)
            visit(rd32(link + 8));
    };
    if (sector) return visit_sector(object);
    const u32 head = object + 0x64;
    for (u32 tie = rd32(head), k = 0; tie != head && guest_ok(tie) && k < 1024; tie = rd32(tie), ++k)
        if (const u32 attached = rd32(tie + 8); guest_ok(attached)) visit_sector(attached);
}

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
    // and cached by their source data, topology and flags so in-place vertex edits take effect.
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
    const bool lights = (flags & 0x20) != 0; // rpGEOMETRYLIGHT (V-PS2ALL-LIGHTING); missing normals are zeros (V-PS2ALL-NORMALS)
    const bool strip = (rd32(header) & 1) != 0;
    // Several material meshes can share one large geometry. Only the vertices between this mesh's first and
    // last referenced indices can affect it. Include degenerate joins and apply the same bounds as vertex().
    if (!guest_ram_range(indices, index_count * 2))
        return void(++g.ps2all_skip_reason[3]), void(++g.ps2all_skipped);
    const auto index_at = [&](u32 i) { return u32{guest_read<u16>(indices + 2 * i)}; };
    u32 first = vertex_count - 1, last = 0;
    for (u32 i = 0; i < index_count; ++i) {
        const u32 index = index_at(i);
        first = std::min(first, index);
        last = std::max(last, index);
    }
    last = std::min(last, vertex_count - 1);
    u64 key = 0xCBF29CE484222325ull;
    const auto mix = [&](u64 v) { key = (key ^ v) * 0x100000001B3ull, key ^= key >> 29; };
    const auto hash_array = [&](u32 address, u32 stride) {
        if (!guest_ram_range(address, vertex_count * stride)) return false;
        mix(hash_wide(guest_ptr(address + first * stride), (last + 1 - first) * stride));
        return true;
    };
    mix(is_sector), mix(geometry), mix(mesh), mix(flags), mix(strip), mix(vertex_count), mix(index_count);
    mix(hash_wide(guest_ptr(indices), index_count * 2));
    if (!hash_array(positions, 12) || (textured && !hash_array(texcoords, 8)) ||
        (textured2 && !hash_array(texcoords2, 8)) || (prelit_ok && !hash_array(prelit, 4)) ||
        (has_normals && !hash_array(normals, is_sector ? 4 : 12)) ||
        (skinned_geometry && (!hash_array(bone_index, 4) || !hash_array(bone_weight, 16))))
        return void(++g.ps2all_skip_reason[3]), void(++g.ps2all_skipped);
    mix(textured), mix(textured2), mix(prelit_ok), mix(has_normals), mix(skinned_geometry);
    std::shared_ptr<const GraphicsState::Ps2AllMesh> cached;
    // A mesh seen before is drawn by reference: the draw list holds the cached mesh and the renderer its GPU copy. A mesh
    // seen for the first time is copied into the list as before, so one whose arrays change every frame (a new key each
    // time, never a hit) never gets a GPU copy. Animated UVs keep the same buffers.
    bool by_reference = false;
    if (const auto it = g.ps2all_cache.find(key); it != g.ps2all_cache.end()) {
        cached = it->second;
        by_reference = true;
        ++g.ps2all_cache_hits;
    } else {
        // The vertex colour: the prelit colour; without one, the instancer's 0xff000000 (0x004a23e8): black, which the lights
        // add to, with alpha 1.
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
                v.r = v.g = v.b = 0.0f;
                v.a = 128.0f;
            }
            v.fog = 255.0f;
            return v;
        };
        auto built = std::make_shared<GraphicsState::Ps2AllMesh>();
        std::vector<graphics::Vertex>& out = built->vertices;
        std::vector<float>& out_normals = built->normals;
        const u32 capacity = strip ? (index_count - 2) * 3 : index_count;
        out.reserve(capacity);
        built->source.reserve(capacity);
        if (skinned_geometry) built->skin.reserve(capacity);
        if (textured2) built->uv2.reserve(2 * capacity);
        if (has_normals) out_normals.reserve(3 * capacity);
        const auto skin_vertex = [&](u32 index) {
            const u32 k = std::min(index, vertex_count - 1);
            graphics::SkinVertex sv;
            sv.bones = rd32(bone_index + 4 * k);
            for (u32 j = 0; j < 4; ++j) sv.weights[j] = rdf(bone_weight + 16 * k + 4 * j);
            return sv;
        };
        const auto emit = [&](u32 index) {
            out.push_back(vertex(index));
            built->source.push_back(static_cast<u16>(std::min(index, vertex_count - 1)));
            if (skinned_geometry) built->skin.push_back(skin_vertex(index));
            if (textured2) {
                const u32 k = std::min(index, vertex_count - 1);
                built->uv2.push_back(rdf(texcoords2 + 8 * k)), built->uv2.push_back(rdf(texcoords2 + 8 * k + 4));
            }
            if (has_normals) {
                // As the PS2 instance data holds them (V-PS2ALL-NORMALS): the low byte of the integer part of n * 127 (mul.s,
                // cvt.w.s and sb at 0x004a1a10), which the programs scale by 1 / 128 (I = 0.0078125) and never renormalize. A
                // world sector stores the byte already.
                index = std::min(index, vertex_count - 1);
                for (u32 k = 0; k < 3; ++k) {
                    const s8 n = is_sector ? guest_read<s8>(normals + 4 * index + k)
                                           : static_cast<s8>(cpu::fpu::cvt_w_s(cpu::fpu::mul_v(rd32(normals + 12 * index + 4 * k),
                                                                                                std::bit_cast<u32>(127.0f))));
                    out_normals.push_back(float(n) / 128.0f);
                }
            }
        };
        if (strip) {
            const auto endpoint = [&](u32 index) {
                const auto v = vertex(index);
                return graphics::CachedMesh::Endpoint{{v.x, v.y, v.z}, skinned_geometry ? skin_vertex(index) : graphics::SkinVertex{}};
            };
            for (u32 i = 0; i + 3 <= index_count; ++i) {
                u32 a = index_at(i), b = index_at(i + 1), d = index_at(i + 2);
                if (a == b || b == d || a == d) {
                    // The PS2 instancer still sends repeated indices (0x004a16bc).
                    // A,A,B and A,B,B share the same edge. Retain it once for
                    // clipping diagnostics, even if the first draw needs no clipping.
                    if (g.options.present_observer) {
                        const bool repeated = b == d && i && index_at(i - 1) == a;
                        if (a == b) b = d;
                        if (!repeated && a != b) built->strip_joins.push_back({endpoint(a), endpoint(b)});
                    }
                    continue;
                }
                if (i & 1) std::swap(a, b); // the strip's last vertex stays last: a flat triangle takes its colour (R-MESH-FLAT)
                emit(a), emit(b), emit(d);
            }
        } else {
            for (u32 i = 0; i + 3 <= index_count; i += 3) emit(index_at(i)), emit(index_at(i + 1)), emit(index_at(i + 2));
        }
        // Animated geometry can produce hundreds of new hashes per frame.
        // Retire one entry per insertion instead of freeing the entire cache
        // on the EE thread. Queued lists retain their own mesh references.
        if (g.ps2all_order.size() == 20'000) {
            g.ps2all_cache.erase(g.ps2all_order.front());
            g.ps2all_order.pop_front();
        }
        g.ps2all_order.push_back(key);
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
    const u32 upload = mesh_program(pd);
    const auto program = render::vu1::program(upload);
    if ((!program.ps2all() || program.skin) && skinned_geometry && object == g.skin_atomic && cached->skin.size() == triangles->size()) {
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
    t.program = upload;
    // The material: its colour modulates the vertex colour (rpGEOMETRYMODULATEMATERIALCOLOR), its texture is the raster
    // of its RwTexture.
    const u32 colour = rd32(material + 4);
    if (flags & 0x40)
        for (u32 k = 0; k < 4; ++k) t.colour_scale[k] = float((colour >> (8 * k)) & 255) / 255.0f;
    // The lights (V-PS2ALL-LIGHTING), read where RenderWare's lighting set-up 0x004a06c0 reads them for the microprogram,
    // at the moment of the draw (the game changes the set between its passes): the current world (the word at 0x00960074)
    // and its global light list (+0x3c; a light's link is at +0x34). Each light that lights atomics (flags bit 0) adds:
    // an ambient light (subType 2) its colour times the material's ambient coefficient (+0xc), a directional one (1) its
    // colour times the diffuse coefficient (+0x14) along the `at` axis of its frame's LTM.
    if (lights) {
        t.lit = 1.0f;
        if (!is_sector) {
            // The programs light in object space: a light's direction goes through the inverse of the LTM (VU1 quadwords 976
            // to 978) and is scaled by s (quadword 979.w, light_scale), so an evenly scaled atomic is lit as if it were not
            // scaled (V-PS2ALL-LIGHT-SCALE). The same cosine from the world direction needs the inverse's transpose times s.
            float inverse[9];
            inverse_basis(frame + 0x50, inverse);
            const float s = light_scale(frame + 0x50, inverse);
            for (u32 r = 0; r < 3; ++r)
                for (u32 k = 0; k < 3; ++k) t.normal_matrix[r * 4 + k] = inverse[k * 3 + r] * s;
        }
        const float surface_ambient = rdf(material + 0xC), surface_diffuse = rdf(material + 0x14);
        u32 directional = 0, used = 4;
        if (guest_ok(world)) {
            for (u32 link = rd32(world + 0x3C), k = 0; link != world + 0x3C && guest_ok(link) && k < 64; link = rd32(link), ++k) {
                const u32 light = link - 0x34, word = rd32(light);
                if (!((word >> 16) & (is_sector ? 2u : 1u))) continue; // rpLIGHTLIGHTWORLD or rpLIGHTLIGHTATOMICS
                const u32 kind = (word >> 8) & 255;
                const float rgb[3] = {rdf(light + 0x18), rdf(light + 0x1C), rdf(light + 0x20)};
                if (kind == 2) {
                    ++used;
                    for (u32 c3 = 0; c3 < 3; ++c3) t.ambient[c3] += rgb[c3] * surface_ambient;
                } else if (kind == 1 && directional < 4) {
                    used += 2;
                    const u32 lf = rd32(light + 4);
                    if (!guest_ok(lf)) continue;
                    for (u32 c3 = 0; c3 < 3; ++c3) {
                        t.light_direction[directional][c3] = rdf(lf + 0x70 + 4 * c3); // as it is (0x004a0128)
                        t.light_colour[directional][c3] = rgb[c3] * surface_diffuse;
                    }
                    ++directional;
                }
            }
        }
        t.ambient[3] = static_cast<float>(directional);
        local_lights(g, t, object, frame, is_sector, surface_diffuse, used);
        ++g.ps2all_lit;
    }
    graphics::GsState s = natives::rw_mesh_state(g);
    if (program.ps2all() && !program.face_tests) s.mesh_cull = graphics::MeshCull::None;
    s.clear_texture();
    // A texture's raster (the RwTexture's word +0) as the renderer's handle, and its own addressing and filter: the bridges
    // set CLAMP from the RwTexture's address modes (+0x50 bits 8-11 for U, 12-15 for V; 3 is clamp) and TEX1 from its
    // filter mode (the low byte of +0x50, through 0x0049ca50 or 0x004f1e40), not from the render states.
    constexpr u32 kGpWord = 0x007D'2CF0;
    const u32 fx_offset = rd32(kGpWord - 0x45B8), fx = fx_offset ? rd32(material + fx_offset) : 0;
    const u32 effect = !guest_ok(fx) ? 0 : program.ps2all() ? program.effect() : rd32(fx + 0x80);
    const bool bump = effect == 1 || effect == 3;
    const u32 base_texture = bump && guest_ok(rd32(fx + 4)) ? rd32(fx + 4) : rd32(material);
    if (textured) use_texture(g, s, base_texture);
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
    // The GS colour of 1.0: the bridge scales the material colour by 128.1 / 255 / 255 when the draw is textured (PRIM's TME,
    // the word at gp - 0x4f30) and by 1 / 255 when it is not (0x004a1038; V-PS2ALL-LIGHTING).
    t.colour_unit[0] = textured && guest_ok(base_texture) ? kTexturedUnit : 255.0f;
    t.clip = (guest_read<u8>(pd + 0x28) & 2) != 0;
    if (s.fog && set_fog(t, camera)) ++g.ps2all_fogged;
    // MatFX (V-PS2ALL-MATFX). The dispatcher has already selected the effect's program.
    ++g.ps2all_bridge_index[(effect & 0xFFFF) | ((flags & 0x80) ? 0x10000u : 0u)];
    // The blend (V-PS2ALL-BLEND), as the bridges set PRIM's ABE and TEST's ATE in the driver's images: the material colour's
    // alpha is not 255 (pipe data +0x47, written to the vertex alpha flag at gp - 0x423c), or the base texture has alpha.
    // The stock and UV transform bridges (0x004a0e00, 0x00472270) count a raster of format 1555 or 8888 (cFormat & 0xf 1
    // or 5) as alpha and turn the alpha test on only then; the dual and environment bridges (0x0046cd90, 0x0046d6f0,
    // 0x0046e170, 0x00472970) count anything but 888 (6) and always turn it on. ALPHA_1 is the render state's: no bridge
    // writes it, so it stays what rw_draw_state read.
    {
        const u32 base_raster = textured && guest_ok(base_texture) ? rd32(base_texture) : 0;
        const u32 format = guest_ok(base_raster) ? (guest_read<u8>(base_raster + 0x23) & 0xFu) : 6u;
        const bool dual_rules = effect == 2 || effect == 3 || effect == 4 || effect == 6;
        const bool texture_alpha = guest_ok(base_raster) && (dual_rules ? format != 6 : (format == 1 || format == 5));
        const bool vertex_alpha = guest_read<u8>(pd + 0x47) != 0xFF;
        s.blend = texture_alpha || vertex_alpha;
        s.alpha_test = dual_rules || texture_alpha;
        if (bump) {
            // 0x46c7e4: the first sample contributes Cs * (1 - As), depth test only.
            s.blend = true;
            s.blend_a = 2, s.blend_b = 0, s.blend_c = 0, s.blend_d = 0;
            s.alpha_test = s.dest_alpha_test = false;
        }
        ++g.ps2all_blended[s.blend ? 1 : 0];
    }
    // The UV transform (effects 5 and 6): the base coordinates go through the 2D affine part of the RwMatrix at slot +0
    // (right.xy, up.xy, pos.xy: u' = u right.x + v up.x + pos.x, v' = u right.y + v up.y + pos.y; a null matrix is the
    // identity, 0x00472ffc), which the bridge 0x00472970 puts in the program's constants beside the dual one.
    const auto set_uv = [](graphics::MeshTransform& draw, u32 matrix) {
        draw.pass = guest_ok(matrix) ? graphics::MeshPass::TransformUV : graphics::MeshPass::Base;
        if (!guest_ok(matrix)) {
            draw.uv[0] = draw.uv[3] = 1;
            draw.uv[1] = draw.uv[2] = draw.uv[4] = draw.uv[5] = 0;
            return;
        }
        for (u32 i = 0; i < 2; ++i) {
            draw.uv[i] = rdf(matrix + 4*i);
            draw.uv[2+i] = rdf(matrix + 0x10 + 4*i);
            draw.uv[4+i] = rdf(matrix + 0x30 + 4*i);
        }
    };
    if ((effect == 5 || effect == 6) && s.textured && guest_ok(rd32(fx))) {
        set_uv(t, rd32(fx));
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
    const auto draw_original_uv = [&](const graphics::MeshTransform& transform) {
        if (cached_triangles)
            g.list.draw_cached(cached, transform, false, draw_first_bone, draw_bones);
        else
            g.list.draw_mesh(triangles->data(), static_cast<u32>(triangles->size()), transform, mesh_normals, skin_of,
                             draw_first_bone, draw_bones);
    };
    if (t.clip && !cached->strip_joins.empty()) {
        g.list.strip_sources.resize(g.list.meshes.size() + 1);
        g.list.strip_sources.back() = cached;
    }
    draw_original_uv(t);
    // The dual pass (effects 4 and 6): the program draws the triangles a second time in the GS's second context with the
    // second texture (slot +0x00 for effect 4, the second slot +0x40 for effect 6), the second coordinate set (through the
    // RwMatrix at +0x04 for effect 6), PRIM TME, ABE and IIP (0x258, FGE from the pipe data), ALPHA_2 the slot's word +0x28,
    // FOGCOL the slot's +0x30 (0x01000000: the render state's), TEST_2 the slot's +0x38 with the depth test of TEST_1
    // (0x00472970, 0x0046e170). The second kick replaces only the ST coordinates. A geometry with one coordinate set gives
    // it to both passes (V-PS2ALL-MATFX).
    if ((effect == 4 || effect == 6) && (textured2 ? cached->uv2.size() == cached->vertices.size() * 2 : textured)) {
        const u32 slot = effect == 4 ? fx : fx + 0x40, dual_matrix = effect == 6 ? rd32(fx + 4) : 0;
        graphics::GsState s2 = s;
        if (use_texture(g, s2, rd32(slot))) {
            const u64 alpha = rd64(slot + 0x28), fogcol = rd64(slot + 0x30);
            const u64 test = rd64(slot + 0x38) | (rd64(kGpWord - 0x42B0) & 0x70000ull);
            s2.blend = true;
            s2.blend_a = alpha & 3, s2.blend_b = (alpha >> 2) & 3, s2.blend_c = (alpha >> 4) & 3, s2.blend_d = (alpha >> 6) & 3;
            s2.blend_fix = static_cast<u8>(alpha >> 32);
            s2.gouraud = true; // PRIM 0x258: IIP
            s2.set_tests(test);
            if (fogcol != 0x0100'0000ull)
                s2.fog_colour[0] = static_cast<u8>(fogcol), s2.fog_colour[1] = static_cast<u8>(fogcol >> 8),
                s2.fog_colour[2] = static_cast<u8>(fogcol >> 16);
            g.list.set_state(s2);
            graphics::MeshTransform second = t;
            set_uv(second, dual_matrix);
            if (!textured2) {
                draw_original_uv(second);
            } else if (cached_triangles) {
                g.list.draw_cached(cached, second, true, draw_first_bone, draw_bones);
            } else {
                g.matfx_dual_vertices = *triangles;
                for (size_t i = 0; i < g.matfx_dual_vertices.size(); ++i) {
                    graphics::Vertex& v = g.matfx_dual_vertices[i];
                    v.u = cached->uv2[2 * i], v.v = cached->uv2[2 * i + 1];
                }
                g.list.draw_mesh(g.matfx_dual_vertices.data(), static_cast<u32>(g.matfx_dual_vertices.size()), second, mesh_normals,
                                 skin_of, first_bone, bone_set);
            }
            ++g.ps2all_dual_passes;
        }
    }
    // Both MatFX normal effects use the matrix built by 0x46b060. A null frame selects the camera frame.
    const auto effect_matrix = [&](graphics::MeshTransform& draw, u32 slot) {
        u32 effect_frame = rd32(slot);
        if (!guest_ok(effect_frame)) effect_frame = rd32(camera + 4);
        float m[9];
        if (!guest_ok(effect_frame)) return false;
        env_matrix(frame + 0x50, effect_frame + 0x50, !is_sector, m);
        for (u32 r = 0; r < 3; ++r)
            for (u32 k = 0; k < 3; ++k) draw.env[r * 4 + k] = m[r * 3 + k];
        return true;
    };
    // 0x46c5e4 and 0x46d734. Offset the same texture by the normal in the bump frame,
    // with displacement fading to zero at the far plane. ALPHA_2 adds Cs * As to Cd.
    if (bump && mesh_normals && s.textured && t.far_plane > t.near_plane) {
        graphics::MeshTransform tb = t;
        if (effect_matrix(tb, fx)) {
            tb.pass = graphics::MeshPass::Bump;
            tb.env[13] = rdf(fx + 0xc) * rdf(fx + 0x10);
            tb.env[14] = 1.0f / (t.far_plane - t.near_plane);
            tb.env[15] = t.far_plane;
            graphics::GsState s2 = s;
            s2.blend_a = 0, s2.blend_b = 2, s2.blend_c = 0, s2.blend_d = 1;
            g.list.set_state(s2);
            draw_original_uv(tb);
            ++g.ps2all_bump_passes;
        }
    }
    // Environment is the second effect slot when it follows bump mapping (0x46d750).
    static const bool no_envmap = std::getenv("P3FES_NO_ENVMAP") != nullptr;
    if ((effect == 2 || effect == 3) && !no_envmap) { // a mesh without normals has zeros (V-PS2ALL-NORMALS)
        const u32 slot = effect == 3 ? fx + 0x40 : fx;
        graphics::GsState s2 = s;
        graphics::MeshTransform te = t;
        if (effect_matrix(te, slot) && use_texture(g, s2, rd32(slot + 4))) {
            te.pass = graphics::MeshPass::Environment;
            te.env[13] = rdf(slot + 8);
            const u64 alpha = rd64(slot + 0x28), fogcol = rd64(slot + 0x30);
            const u64 test = rd64(slot + 0x38) | (rd64(kGpWord - 0x42B0) & 0x70000ull);
            s2.blend = true;
            s2.blend_a = alpha & 3, s2.blend_b = (alpha >> 2) & 3, s2.blend_c = (alpha >> 4) & 3, s2.blend_d = (alpha >> 6) & 3;
            s2.blend_fix = static_cast<u8>(alpha >> 32);
            s2.gouraud = true; // PRIM 0x258: IIP
            s2.set_tests(test);
            if (fogcol != 0x0100'0000ull)
                s2.fog_colour[0] = static_cast<u8>(fogcol), s2.fog_colour[1] = static_cast<u8>(fogcol >> 8),
                s2.fog_colour[2] = static_cast<u8>(fogcol >> 16);
            g.list.set_state(s2);
            draw_original_uv(te);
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

// The material bridges supply pipe data. The PS2PTank node receives an
// atomic directly and keeps the selected program on its tank extension.
static void record_ptank(u32 atomic, u32 pd) {
    using render::vu1::Path;
    GraphicsState& g = graphics_state();
    const u32 camera = g.camera.address;
    if (!guest_ok(camera)) return;
    if (!guest_ok(atomic)) return;
    const u32 tank = rd32(atomic + rd32(0x007D'2CF0 - 0x4580));
    if (!guest_ok(tank)) return;
    const u32 count = rd32(tank + 4), data = tank + 0x50;
    if (!count || count > rd32(tank) || count > 0xffff) return;

    const u32 driver = rd32(data + 0x4c);
    if (!guest_ok(driver)) return;
    auto transform = camera_transform(camera, 0);
    auto state = natives::rw_draw_state(g);
    u32 texture, material_colour;
    if (pd) {
        texture = rd32(pd + 0x40);
        material_colour = pd + 0x44;
        state.fog = (guest_read<u8>(pd + 0x28) & 1) != 0;
        // 0x4788a0 and 0x479c80 choose the partial-batch pair unless forced to use full batches.
        const bool partial = rd32(driver + 0xdc) != 1 && count != rd32(tank);
        transform.program = select_program(pd, (partial ? 2u : 0u) + (state.fog ? 0u : 1u));
    } else {
        const u32 geometry = rd32(atomic + 0x18);
        if (!guest_ok(geometry)) return;
        const u32 materials = rd32(geometry + 0x20);
        if (!guest_ok(materials) || !guest_ok(rd32(materials))) return;
        const u32 material = rd32(materials);
        texture = rd32(material);
        material_colour = material + 4;
        state.fog = (rd64(0x007D'2CF0 - 0x4f30) & 0x20) != 0;
        transform.program = rd32(driver + 0xf8);
    }
    const auto path = render::vu1::program(transform.program).path;
    const bool sprite = path == Path::Sprite || path == Path::RotatedSprite;
    // The PTank format flags at +0x58 select the cluster callbacks at 0x47bf80 and 0x476030.
    // A zero stride represents an attribute shared by the tank.
    const u32 flags = rd32(data + 0x58);
    struct Cluster {
        u32 base, stride;
        u32 at(u32 i) const { return base + stride * i; }
    };
    const auto cluster = [&](u32 offset) { return Cluster{rd32(data + offset), rd32(data + offset + 4)}; };
    const auto valid = [count](Cluster src, u32 bytes) {
        return src.base && guest_ram_range(src.base, u64{count - 1} * src.stride + bytes);
    };
    const bool matrices = (flags & 8) != 0, fixed_axes = (flags & 0x8000) != 0;
    const bool four_colours = !(flags & 2) && (flags & (0x40 | 0x40000));
    const bool four_uv = !(flags & 0x80) && (flags & (0x100 | 0x100000));
    const bool has_uv = (flags & 0x180180) != 0;
    const bool rotate = !matrices && !fixed_axes && (flags & 0x20);
    const Cluster pos = cluster(matrices ? 0xc : 4);
    const Cluster size = (flags & 4) && !fixed_axes ? cluster(0x1c) : Cluster{data + 0x70, 0};
    const Cluster colour = flags & 2 ? cluster(0x24) : flags & 0x40 ? cluster(0x2c)
                         : Cluster{data + (four_colours ? 0x80u : 0x7cu), 0};
    const Cluster rotation = cluster(0x34);
    const Cluster uv = flags & 0x80 ? cluster(0x3c) : flags & 0x100 ? cluster(0x44) : Cluster{data + 0x90, 0};
    if (!valid(pos, matrices ? 64 : 12) || (!matrices && !valid(size, 8)) || !valid(colour, four_colours ? 16 : 4) ||
        (rotate && !valid(rotation, 4)) || (has_uv && !valid(uv, four_uv ? 32 : 16))) return;
    const u32 basis = fixed_axes ? data + 0xb0 : rd32(camera + 4) + 0x50;
    if (!sprite && !matrices && !guest_ok(basis)) return;
    state.clear_texture();
    if (texture && !use_texture(g, state, texture)) return;
    const u64 alpha = rd64(driver + 0xb8);
    const u64 test = rd64(driver + 0xc8) | (rd64(0x007D'2CF0 - 0x42b0) & 0x70000);
    state.blend = rd32(data + 0x64) == 1;
    state.blend_a = alpha & 3, state.blend_b = (alpha >> 2) & 3, state.blend_c = (alpha >> 4) & 3;
    state.blend_d = (alpha >> 6) & 3, state.blend_fix = static_cast<u8>(alpha >> 32);
    state.set_tests(test);
    state.alpha_test = texture && (guest_read<u8>(rd32(texture) + 0x23) & 15) != 6;
    state.depth_mask = (rd64(0x007D'2CF0 - 0x42c0) >> 32) & 1;
    if (state.fog) set_fog(transform, camera);
    transform.colour_unit[0] = state.textured ? kTexturedUnit : 255.0f;
    for (u32 k = 0; k < 4; ++k) transform.colour_scale[k] = guest_read<u8>(material_colour + k) / 255.0f;

    auto& vertices = g.im3d_vertices;
    vertices.clear();
    vertices.reserve(size_t{count} * 6);
    auto& offsets = g.particle_offsets;
    offsets.clear();
    if (sprite) offsets.reserve(size_t{count} * 18);
    const float dx = flags & 0x1000000 ? rdf(data + 0x68) : 0;
    const float dy = flags & 0x1000000 ? rdf(data + 0x6c) : 0;
    for (u32 i = 0; i < count; ++i) {
        constexpr float pi = 3.14159265358979323846f;
        const float angle = rotate ? rdf(rotation.at(i)) : (flags & 0x20000) ? rdf(data + 0x78) : 0;
        const float width = matrices ? 1 : rdf(size.at(i)), height = matrices ? 1 : rdf(size.at(i) + 4);
        float center[3], horizontal[3]{}, vertical[3]{};
        const float cs = angle == 0 || sprite ? 1 : ptank_sine(pi * 0.5f - std::abs(angle));
        const float sn = angle == 0 || sprite ? 0 : ptank_sine(std::max(-pi - angle, std::min(angle, pi - angle)));
        for (u32 k = 0; k < 3; ++k) {
            const u32 p = pos.at(i) + 4*k;
            center[k] = rdf(p + (matrices ? 0x30 : 0));
            if (sprite) continue;
            // 0x483434 emits +right,-up first for a matrix particle. The camera-facing
            // callbacks negate right. Both emit the lower edge first.
            const u32 row = matrices ? p : basis + 4*k;
            const float right = rdf(row) * (fixed_axes ? 0.5f : -0.5f);
            const float up = rdf(row + 0x10) * 0.5f;
            horizontal[k] = (right * cs - up * sn) * width;
            vertical[k] = (up * cs + right * sn) * height;
            center[k] += 2 * ((matrices ? -dx : dx) * right + dy * up);
        }
        // The quad programs emit a strip, lower left/right then upper left/right.
        // ADC suppresses the two joins between particles. Retain both the shared
        // diagonal and the last (flat-shaded) vertex of each strip triangle.
        constexpr u32 strip[] = {0, 1, 3, 3, 1, 2};
        constexpr u32 fan[] = {0, 1, 2, 0, 2, 3};
        for (u32 j : path == Path::Particle ? strip : fan) {
            const bool plus_x = j == 1 || j == 2, plus_y = j >= 2;
            const auto coord = [&](u32 k) {
                return center[k] + (plus_x ? horizontal[k] : -horizontal[k]) + (plus_y ? vertical[k] : -vertical[k]);
            };
            graphics::Vertex v{coord(0), coord(1), coord(2)};
            if (sprite) {
                offsets.push_back(((plus_x ? 1.0f : -1.0f) + 2*dx) * width);
                offsets.push_back(((plus_y ? -1.0f : 1.0f) - 2*dy) * height);
                offsets.push_back(angle);
            }
            constexpr float unit = 128.0f / 255.0f;
            const u32 rgba = rd32(colour.at(i) + (four_colours ? j*4 : 0));
            v.r = (rgba & 255) * unit, v.g = ((rgba >> 8) & 255) * unit;
            v.b = ((rgba >> 16) & 255) * unit, v.a = (rgba >> 24) * unit;
            v.fog = 255;
            if (has_uv) {
                v.u = rdf(uv.at(i) + (four_uv ? j*8 : plus_x ? 8 : 0));
                v.v = rdf(uv.at(i) + (four_uv ? j*8+4 : plus_y ? 4 : 12));
            }
            vertices.push_back(v);
        }
    }
    g.list.set_state(state);
    g.list.draw_mesh(vertices.data(), static_cast<u32>(vertices.size()), transform, sprite ? offsets.data() : nullptr);
}

void natives::rw_bridge_ptank(Context& c) {
    const u32 pd = arg32(c, 0);
    if (guest_ok(pd)) record_ptank(rd32(pd + 8), pd);
}

void natives::rw_bridge_ptank_node(Context& c) {
    const u32 params = arg32(c, 1);
    if (guest_ok(params)) record_ptank(rd32(params), 0);
}

// PS2font's instancer consumes the string, replacing the pen position with the
// total advance at 0x4706d4. Keep the two inputs until its material bridge.
void natives::rw_2d_font_begin(Context&) {
    GraphicsState& g = graphics_state();
    g.font_text = rd32(0x0095'ef94);
    g.font_origin = rdf(0x0095'efa8);
}

// RenderWare's three 2D brush bridges share the camera, path and brush globals.
// Their program tables distinguish a flattened fill, a stroke and a glyph run.
void natives::rw_2d_fill(Context& c) {
    using render::vu1::Path;
    GraphicsState& g = graphics_state();
    const u32 pd = arg32(c, 0), camera = g.camera.address;
    if (!guest_ok(pd) || !guest_ok(camera)) return;
    const u32 stash = rd32(pd + 8), brush = rd32(0x0095'EF88);
    const u32 first = rd32(0x0095'EF98), last = rd32(0x0095'EF9C), count = rd32(0x0095'EFC4);
    if (!guest_ok(stash) || !guest_ok(brush) || !count || count > 0xFFFF) return;
    auto transform = camera_transform(camera, rd32(stash + 4));
    transform.program = select_program(pd, transform.projection == 2.0f ? 1u : 0u);
    const auto path = render::vu1::program(transform.program).path;
    graphics::GsState state = rw_draw_state(g);
    state.blend = true; // the bridge sets material alpha to 0xfe and enables ABE
    graphics::FillBrush fill;
    fill.bounds[0] = rdf(0x0095'EFAC), fill.bounds[1] = rdf(0x0095'EFB0);
    fill.bounds[2] = rdf(0x0095'EFBC), fill.bounds[3] = rdf(0x0095'EFC0);
    constexpr float alpha_scale = std::bit_cast<float>(0x3F009A34u);
    const float rgb_scale = path == Path::Font || rd32(brush + 0x68) ? alpha_scale : 1.0f;
    for (u32 i = 0; i < 4; ++i) {
        const u32 row = brush + 24 * i;
        for (u32 k = 0; k < 4; ++k)
            fill.colour[i][k] = rdf(row + 4 * k) * (k == 3 ? alpha_scale : rgb_scale);
        fill.uv[i][0] = rdf(row + 0x10), fill.uv[i][1] = rdf(row + 0x14);
    }
    const float inset = rdf(0x0095'EFA0), z = rdf(0x0095'EF58);
    auto& triangles = g.im3d_vertices;
    triangles.clear();
    graphics::Vertex a, b;
    const auto strip = [&](u32 index, graphics::Vertex v) {
        v.fog = 255.0f;
        if (index >= 2) {
            triangles.push_back((index & 1) ? b : a);
            triangles.push_back((index & 1) ? a : b);
            triangles.push_back(v);
        }
        a = b, b = v;
    };
    if (path == Path::Stroke) {
        // 0x46f400 instances each flattened point, its path normal and the distance along the line.
        if (count < 2 || !guest_ram_range(first, count * 24)) return;
        fill.bounds[0] = rdf(brush + 0x70);
        fill.bounds[1] = inset;
        const float length = rdf(0x0095'efa4);
        fill.bounds[2] = length != 0 ? 1.0f / length : 0;
        for (u32 i = 0; i < count; ++i) {
            const u32 p = first + 24*i;
            graphics::Vertex v{rdf(p+4), rdf(p+8), z};
            v.r = rdf(p+12), v.g = rdf(p+16);
            v.u = rdf(p+20);
            v.v = 1;
            strip(2*i, v);
            v.v = 0;
            strip(2*i+1, v);
        }
    } else if (path == Path::Font) {
        // 0x470200 reads a byte or a little-endian halfword, maps it to a signed
        // glyph index and looks up a 32-byte metric and UV record in the RwSList.
        const u32 font = rd32(0x0095'ef8c);
        if (!guest_ok(font)) return;
        const u32 glyphs = rd32(font + 0x134), stride = (rd32(font + 0x10) & 2) ? 2u : 1u;
        if (!guest_ok(glyphs) || !g.font_text || !guest_ram_range(g.font_text, count * stride)) return;
        const u32 metrics = rd32(glyphs), total = rd32(glyphs + 4);
        if (!total || !guest_ok(metrics) || !guest_ram_range(metrics, u64{total} * 32)) return;
        const float width = rdf(0x0095'efa4);
        fill.bounds[2] = width != 0 ? 1.0f / width : 0;
        float x = g.font_origin;
        for (u32 i = 0; i < count; ++i) {
            const u32 text = g.font_text + i*stride;
            const u32 code = stride == 1 ? guest_read<u8>(text) : guest_read<u16>(text);
            const u32 offset = code - rd32(font + 0x124);
            const u32 lookup = code < 128 ? font + 0x24 + 2*code
                               : offset < rd32(font + 0x128) ? rd32(font + 0x12c) + 2*offset : 0;
            const u32 index = lookup && guest_ram_range(lookup, 2) ? guest_read<u16>(lookup) : 0xffff;
            if (index < 0x8000 && index < total) {
                const u32 glyph = metrics + 32*index;
                const float right = x + rdf(glyph);
                for (u32 j = 0; j < 4; ++j) {
                    graphics::Vertex v{j >= 2 ? right : x, float(j & 1), z};
                    v.u = rdf(glyph + (j >= 2 ? 16 : 8));
                    v.v = rdf(glyph + ((j & 1) ? 12 : 20));
                    strip(j, v);
                }
                x = right;
            }
            x += rdf(font + 0xc);
        }
    } else {
        // PS2fill's instancer 0x470e10 alternates points from the two ends of the path.
        if (count < 4 || (count & 1)) return;
        const u32 span = (count / 2 - 1) * 24;
        if (last < span || !guest_ram_range(first, span + 24) || !guest_ram_range(last - span, span + 24)) return;
        for (u32 i = 0; i < count; ++i) {
            const u32 offset = (i / 2) * 24, p = (i & 1) ? last - offset : first + offset;
            graphics::Vertex v{rdf(p+4), rdf(p+8), z};
            if (inset != 0.0f) {
                v.x -= rdf(p+12) * inset;
                v.y -= rdf(p+16) * inset;
            }
            strip(i, v);
        }
    }
    if (!triangles.empty()) {
        g.list.set_state(state);
        g.list.draw_fill(triangles.data(), static_cast<u32>(triangles.size()), transform, fill);
    }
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
            if (i & 1) std::swap(a, b); // the last vertex stays last, as in ps2all_record
            out.push_back(vertex(a)), out.push_back(vertex(b)), out.push_back(vertex(d));
        }
    } else {
        for (u32 i = 1; i + 2 <= count; ++i) out.push_back(vertex(index_at(0))), out.push_back(vertex(index_at(i))), out.push_back(vertex(index_at(i + 1)));
    }
    if (out.empty()) return;
    // The transform: the stash's LTM (null: the vertices are in world space) then the camera's view matrix, as the object
    // set-up 0x004a2560 multiplies them (0x004c2f30), and the camera's projection constants (V-PS2ALL-TRANSFORM).
    graphics::MeshTransform t = camera_transform(camera, ltm);
    t.program = mesh_program(pd);
    // The colour: the vertex colour times the pipe data's material colour (+0x44), scaled by 128.1 / 255 / 255 when PRIM's
    // TME is set and by 1 / 255 when it is not (0x004a28dc to 0x004a2900, 0x0049cab0), as for PS2All.
    const u32 colour = rd32(pd + 0x44);
    for (u32 k = 0; k < 4; ++k) t.colour_scale[k] = float((colour >> (8 * k)) & 255) / 255.0f;
    constexpr u32 kGp = 0x007D'2CF0;
    graphics::GsState s = rw_mesh_state(g);
    const bool tme = (rd64(kGp - 0x4F30) & 0x10) != 0;
    if (!tme) s.clear_texture();
    t.colour_unit[0] = s.textured ? kTexturedUnit : 255.0f;
    // The blend: ABE when the material colour's alpha is not 255 (pipe data +0x47, the vertex alpha flag gp - 0x423c) or
    // the render state's texture has alpha (gp - 0x4238); the fixed material's alpha is 0xfe, so Im3D always blends
    // (0x004a27f8 to 0x004a282c). ALPHA_1 and TEST_1 are the render states' (rw_draw_state).
    s.blend = guest_read<u8>(pd + 0x47) != 0xFF || rd32(kGp - 0x4238) != 0;
    t.clip = (guest_read<u8>(pd + 0x28) & 2) != 0;
    if (s.fog) set_fog(t, camera);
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
