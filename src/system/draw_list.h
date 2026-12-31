#pragma once
// The native draw list (DESIGN.txt section 4, "Commands"): what bound graphics calls record on the EE thread and the
// renderer (src/render/) submits to Direct3D 11. Nothing here is the GS: there is no local memory, no register file and
// no packet. A command names a resource handle, a state or a range of the vertex pool, in the units the game's call had
// before the GS would have converted them: vertex positions in window pixels (XYOFFSET already applied, the sub-pixel
// part kept), colours and alpha in the GS's own 0-255 units where 0x80 means 1.0 as a factor, depth as the GS's Z.
//
// A frame's list is recorded between two presents and handed to the renderer at the present (or dropped when no
// renderer is attached, as in the step 3 services scenarios). Redundant state is removed at record time: a state is
// appended only when it differs from the one the previous draw used (`DrawList::set_state`).

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <optional>
#include <stdexcept>
#include <atomic>
#include <utility>
#include <vector>

#include "common/bytes.h"

namespace p3fes::graphics {

using Handle = u32; // 0 is none; render targets, textures and palettes are three namespaces, each counting from 1

// Which handle namespace a create, upload or destroy command names (Command::prim of those commands).
enum class Kind : u8 { Target, Texture, Palette };

// How the game positioned an Im2D draw. Controls belong to a menu independent of the surrounding scene.
// Projected artwork has a screen-space origin and fixed-size offsets. Anchored artwork keeps
// its offsets from the middle or an edge of the display throughout an animation. A backdrop
// covers the display at its original aspect ratio.
enum class DrawSpace : u32 { Layout, Movie, Projected, Controls, Centered, Left, Right, Backdrop };

// Added to the pixel format of a 256-entry palette upload (Command::reserved) when the entries are in the order the GS
// stores a CT32 palette in (CSM1: entries 8 to 15 and 16 to 23 swapped in every group of 32, as a TMX file keeps it):
// the renderer un-swizzles them.
constexpr u32 kCsm1 = 0x1000;

enum class Cmd : u8 {
    CreateTarget,  // handle, prim = 1 for a depth buffer, a = width, b = height (0: as large as the first use needs),
                   // c = GS pixel format (PSMCT32 ...), d = frame buffer base page (kNoBase: none)
    CreateTexture, // handle, a = width, b = height, c = pixel format (PSMCT32/24/16, PSMT8, PSMT4)
    CreatePalette, // handle, a = entries (up to 256 CT32 or 512 CT16), c = pixel format of an entry
    Destroy,       // handle, prim = Kind: the render target, texture or palette is gone
    Upload,        // handle, prim = Kind, a = x, b = y, c = width, d = height of the rectangle, address = the pixels'
                   // offset in DrawList::pool (rows packed), reserved = the pixel format, count = texture mip level
    Readback,      // synchronous end of a list: read target handle at (a,b), c x d pixels, for the waiting EE caller
    Clear,    // handle = the frame target (0: none), d = the depth target (0: none), a = RGBA8 colour in the GS's
              // units, b = flags (1 colour, 2 depth), c = depth, address = x | y << 16 and reserved = w | h << 16
              // of the rectangle (0: the whole target)
    SetState, // handle = an index into DrawList::states
    Draw,     // prim, count vertices from DrawList::vertices[a]. For widescreen, address is the Im2D owner,
              // b the DrawSpace and c the projected origin's x (float bits) for projected artwork.
    Program,  // a = the VU1 microprogram's index in knowledge/vu_code.tsv (the program the following draws run)
    Wait,     // a = what the game waits for: 1 the end of drawing, 2 a vertical blank, 3 a transfer
    Present,  // handle = the render target now shown, a = frame number, b = display width, c = display height,
              // d = x | y << 16 of the display area in the buffer. For two aligned reads of that buffer,
              // count = second height, address = second x | y << 16, reserved = background RGB | first weight << 24.
    Opaque,   // a transfer of GS packets whose builder is not bound: a = path, b = quadwords (0 unknown), address
    // step 5 (RenderWare 3D), added at the end:
    DrawMesh, // triangles of a RenderWare mesh through the VU1 equivalent (src/render/shaders/vu1_ps2all.hlsl): d (not count,
              // which is 16 bits: an expanded strip can pass 65,535) vertices from DrawList::vertices[a] in model space (position in x, y, z; s and t in u, v; the vertex colour
              // in r, g, b, a in the GS's units), drawn as a triangle list under the state of the last SetState, with
              // DrawList::meshes[b] giving the transform and c the first of its normals in DrawList::normals
    DrawFill, // a DrawMesh using fills[handle] to shade a RenderWare 2D path
    DrawCached, // a DrawMesh of a mesh the recorder keeps between frames (CachedMesh) and the list only refers to:
                // a = its index in DrawList::cached, b = the transform (DrawList::meshes), c = 1 to take the second texture
                // coordinate set for u and v, d = the vertex count, handle = the number of bones of a skinned draw (0: not
                // skinned) and reserved = the first of them. Drawn exactly as the DrawMesh DrawList::resolve_cached makes of it
};

enum class Prim : u8 { Point, Line, LineStrip, Triangle, TriangleStrip, TriangleFan, Sprite };
enum class MeshCull : u8 { None, Back, Front };

// One command: 32 bytes.
struct Command {
    Cmd op = Cmd::Wait;
    u8 prim = 0;
    u16 count = 0;
    Handle handle = 0;
    u32 a = 0, b = 0, c = 0, d = 0;
    u32 address = 0; // a guest address the command refers to, a pool offset (Upload), or 0 when none
    u32 reserved = 0;
};
static_assert(sizeof(Command) == 32);

// A vertex as the GS would receive it from the game, before fixed-point conversion: position in window pixels with
// the sub-pixel part kept, depth (the GS's Z), the perspective divisor q, texture coordinates s and t (0 to 1 over the
// texture, multiplied by q for a perspective texture: the shader divides), colour in 0-255 units (alpha 0x80 = 1.0) and
// the fog coefficient 0-255. 44 bytes. A sprite is two vertices (opposite corners; the second one's colour, depth and
// fog hold for the whole sprite).
struct Vertex {
    float x = 0, y = 0, z = 0, w = 1;
    float u = 0, v = 0;
    float r = 0, g = 0, b = 0, a = 0;
    float fog = 0;
};
static_assert(sizeof(Vertex) == 44);

// The bones of a skinned DrawMesh vertex (knowledge/vu1_programs.md V-PS2ALL-SKIN): four bone numbers a byte each (the
// first in the low byte, RpSkin's vertexBoneIndices) and their weights (vertexBoneWeights). The vertex shader weights the
// model-space position and normal through the draw's bone matrices.
struct SkinVertex {
    u32 bones = 0;
    float weights[4] = {0, 0, 0, 0};
};
static_assert(sizeof(SkinVertex) == 20);

// A decoded triangle list a recorder keeps between frames (system/rw_pipelines.cpp's mesh cache) and lists draw by
// reference (DrawList::draw_cached) instead of copying its vertices into every list. Immutable once recorded: the renderer
// keeps one GPU copy per id for as long as the mesh lives (a new mesh, even of the same contents, has a new id).
struct CachedMesh {
    // A copy can be edited before recording. It must never share the source's GPU buffers.
    CachedMesh() = default;
    CachedMesh(const CachedMesh& m)
        : vertices(m.vertices), normals(m.normals), skin(m.skin), source(m.source), uv2(m.uv2), strip_joins(m.strip_joins) {}
    CachedMesh(CachedMesh&& m) noexcept
        : vertices(std::move(m.vertices)), normals(std::move(m.normals)), skin(std::move(m.skin)),
          source(std::move(m.source)), uv2(std::move(m.uv2)), strip_joins(std::move(m.strip_joins)) {}

    std::vector<Vertex> vertices;           // a triangle list in model space
    std::vector<float> normals;             // three floats a vertex, or empty
    std::vector<SkinVertex> skin;           // a skinned geometry's bones, one a vertex, or empty
    std::vector<u16> source;                // the geometry's vertex each one was made from (for the recorder)
    std::vector<float> uv2;                 // the second texture coordinate set, two floats a vertex, or empty
    // Only the diagnostic observer needs the edges of zero-area strip
    // triangles. Keep them separate from all drawable vertex streams.
    struct Endpoint {
        std::array<float, 3> position;
        SkinVertex skin;
    };
    std::vector<std::array<Endpoint, 2>> strip_joins;
    inline static std::atomic<u64> next_id{0};
    const u64 id = ++next_id;
};

// The GS state a draw needs (DESIGN.txt section 4, "GS semantics"). Field values are the GS's own codes (ALPHA's A, B,
// C and D, TEST's methods), so that the renderer's mapping to D3D11 state is the table in knowledge/render_rules.md.
struct GsState {
    Handle frame = 0, depth = 0; // render targets; 0 when none is set
    u32 frame_mask = 0;          // FRAME.FBMSK: bits that keep the old value
    bool depth_mask = false;     // ZBUF.ZMSK: depth writes off
    // ALPHA (the blend equation ((A-B)*C>>7)+D with FIX): 0 source colour, 1 destination colour, 2 zero (A to D);
    // 0 source alpha, 1 destination alpha, 2 FIX (C).
    bool blend = false;
    u8 blend_a = 0, blend_b = 1, blend_c = 0, blend_d = 1, blend_fix = 0x80;
    bool alpha_test = false;          // TEST.ATE
    u8 alpha_method = 1;              // NEVER 0, ALWAYS 1, LESS 2, LEQUAL 3, EQUAL 4, GEQUAL 5, GREATER 6, NOTEQUAL 7
    u8 alpha_ref = 0, alpha_fail = 0; // AFAIL: KEEP 0, FB_ONLY 1, ZB_ONLY 2, RGB_ONLY 3
    bool dest_alpha_test = false;     // TEST.DATE
    u8 dest_alpha_method = 0;         // DATM
    bool depth_test = true;           // TEST.ZTE
    u8 depth_method = 3;              // ZTST: NEVER 0, ALWAYS 1, GEQUAL 2, GREATER 3
    bool fog = false;
    u8 fog_colour[3] = {};
    Handle texture = 0, palette = 0; // a texture handle, or a render target handle when texture_is_target
    bool texture_is_target = false;  // the texture is a render target read as a texture (a frame or depth buffer)
    bool scene_sample = false;      // share the scene before the first distortion pass in this display step
    // A render target read as a texture: the texture's size (TEX0's TW and TH, a camera texture raster's own size, read
    // from the target's top left corner); 0: the target's whole size.
    u16 target_texture_size[2] = {0, 0};
    u16 target_texture_pitch = 0; // pixels per row of the requested view, zero for the target's own pitch
    std::optional<u32> target_texture_psm; // absent when sampling the native target format
    bool textured = false;
    u8 function = 0;           // TEX0.TFX: MODULATE 0, DECAL 1, HIGHLIGHT 2, HIGHLIGHT2 3
    bool tcc = true;           // texture colour component: RGBA (1) or RGB (0)
    u8 wrap_s = 0, wrap_t = 0; // CLAMP.WMS/WMT: REPEAT 0, CLAMP 1, REGION_CLAMP 2, REGION_REPEAT 3
    u16 region[4] = {};        // MINU, MAXU, MINV, MAXV
    bool clamp_override = false; // rw_state only: the game sent CLAMP_1 past the driver's image (G-RW-CLAMP)
    bool bilinear = false;
    u8 mip_levels = 1;
    u8 mip_filter = 0; // 0 uses level zero, 1 selects the nearest level, 2 blends adjacent levels
    float lod_bias = 0, lod_scale = 1; // TEX1.K / 16 and 2^L (zero for fixed LOD)
    u8 ta0 = 0x00,
       ta1 = 0x80;       // TEXA.TA0 and TA1: the alpha of a 24-bit texel, and of a 16-bit texel with the bit clear/set
                         // (the values the driver's start-up packet sets: knowledge/graphics_bindings.md G-GS-DEFAULTS)
    bool aem = false;    // TEXA.AEM: a black texel's alpha is 0
    u16 clut_offset = 0; // first entry in the palette buffer (CSA * 16)
    bool gouraud = true; // SHADE: the colour is interpolated (false: the last vertex's colour)
    MeshCull mesh_cull = MeshCull::None; // face rejection by the RenderWare 3D pipeline before the GS
    s32 scissor[4] = {0, -1, 0, -1};    // inclusive x0, x1, y0, y1; negative upper bounds use the whole target
    s32 offset[2] = {0, 0};             // XYOFFSET in 1/16 pixel (informational: vertex positions are in window pixels)
    bool colour_clamp = true;           // COLCLAMP
    std::optional<u32> exact_depth;     // integer Z of a clear sprite, before any conversion to float
    u64 dimx = 0;                       // four signed 3-bit offsets per row, one nibble per pixel
    bool dither = false;                // DTHE
    bool alpha_blend_per_pixel = false; // PABE
    bool fba = false;                   // FBA: force the alpha MSB

    // A new texture selection must not inherit the previous camera's view.
    void clear_texture() {
        textured = texture_is_target = scene_sample = false;
        texture = palette = 0;
        target_texture_size[0] = target_texture_size[1] = target_texture_pitch = 0;
        target_texture_psm.reset();
        clut_offset = 0;
    }

    // RenderWare keeps all three tests together in each context's TEST image.
    void set_tests(u64 test) {
        alpha_test = test & 1;
        alpha_method = (test >> 1) & 7;
        alpha_ref = static_cast<u8>(test >> 4);
        alpha_fail = (test >> 12) & 3;
        dest_alpha_test = (test >> 14) & 1;
        dest_alpha_method = (test >> 15) & 1;
        depth_test = (test >> 16) & 1;
        depth_method = (test >> 17) & 3;
    }

    bool operator==(const GsState&) const = default;
};

struct LocalLight {
    float position[4]{}; // model space, inverse radius
    float axis[4]{};     // spot direction, minus cosine of cone angle
    float colour[4]{};   // diffuse RGB, angular factor (0 point, -1 hard, positive soft)
};
// The lighting setup allows 124 quadwords, including four for the inverse transform.
// Each local light costs at least two. Keep these out of the common mesh constants.
using LocalLights = std::array<LocalLight, 60>;
static_assert(sizeof(LocalLights) == 60 * 48);

enum class MeshPass : u32 { Base, TransformUV, Environment, Bump };

// The transform of a DrawMesh (RenderWare's PS2 camera, knowledge/vu1_programs.md V-PS2ALL-TRANSFORM): the model to
// camera space matrix (the atomic's frame times the camera's view matrix, RenderWare's row-vector convention:
// p' = p * M, 16 floats in row order). RenderWare's view matrix already holds the projection: it maps the view window to
// x / z and y / z from 0 to 1 (a parallel camera: x and y from 0 to 1), so the window position is x / z * raster_w and
// y / z * raster_h; recip_view_window and view_offset are kept for the record only. Lighting (rpGEOMETRYLIGHT,
// V-PS2ALL-LIGHTING): the atomic's LTM rows turn a model-space normal into world space; the ambient lights times the
// material's ambient coefficient, and up to four directional lights (the world direction the light travels, its colour
// times the material's diffuse coefficient) are added to the vertex colour. This is the first part of the vertex
// shader's constant buffer. vu1::projection supplies the remaining coefficients.
struct MeshTransform {
    float model_view[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float recip_view_window[2] = {1, 1}; // RwCamera::recipViewWindow
    float view_offset[2] = {0, 0};       // RwCamera::viewOffset
    float z_scale = 0, z_shift = 0;      // RwCamera::zScale and zShift: the GS depth is z_scale / z + z_shift
    float near_plane = 0, far_plane = 0;
    float raster_w = 640, raster_h = 448;
    float projection = 1; // RwCamera::projectionType: 1 perspective, 2 parallel
    float lit = 0;        // 1: the lights below are applied (the geometry is lit and has normals)
    float colour_scale[4] = {1, 1, 1, 1}; // the material colour (0 to 1) every vertex colour is multiplied by
    // The inverse LTM's transpose times s (V-PS2ALL-LIGHT-SCALE), rows of 4 (w unused).
    float normal_matrix[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    float ambient[4] = {0, 0, 0, 0};       // rgb: the ambient lights times the surface's ambient; w: directional lights
    float light_direction[4][4] = {};      // xyz: the direction each directional light travels, as its frame has it
    float light_colour[4][4] = {};         // rgb: its colour times the surface's diffuse coefficient
    // x: the GS colour of 1.0 for this mesh, 128.1 when it is textured (the texture is modulated: 0x80 is 1.0), 255 when it
    // is not (the bridge scales the material colour by 128 / 255 / 255 or by 1 / 255: V-PS2ALL-LIGHTING); y: 1 when the
    // draw is fogged (the vertex's F is computed, V-PS2ALL-FOG), z: the fog's end distance, w: its scale, so that
    // F = clamp((camera z - end) * scale, 0, 255) with scale = -255 / (end - RwCamera::fogPlane).
    float colour_unit[4] = {128, 0, 0, 0};
    // MatFX's environment map pass (V-PS2ALL-ENVMAP): rows 0 to 2 the 3 x 3 environment matrix (the atomic's LTM times
    // the inverse of the effect frame's), row 3 y the colour coefficient. Bump uses the same normal transform
    // with the displacement coefficient, reciprocal camera range and far plane in row 3 yzw.
    float env[16] = {};
    u32 local_count = 0, local_index = 0;
    u32 program = 0;
    MeshPass pass = MeshPass::Base;
    float uv[6] = {1, 0, 0, 1, 0, 0}; // right.xy, up.xy, translation.xy
    u32 clip = 0; // the object bounds require the VU's clipping loop (pipe data +0x28 bit 1)
    u32 reserved = 0;
};
static_assert(sizeof(MeshTransform) == 448);

struct FillBrush {
    float bounds[4];       // minimum x and y, reciprocal width and height
    float colour[4][4];    // top edge base and horizontal delta, then bottom edge base and delta
    float uv[4][2];       // the corresponding texture coordinates
};
static_assert(sizeof(FillBrush) == 112);

// A recorded list: commands in the order the game made the calls, the states and vertices they refer to, and the pixel
// data of its uploads.
class DrawList {
public:
    std::vector<Command> commands;
    std::vector<GsState> states;
    std::vector<Vertex> vertices;
    std::vector<MeshTransform> meshes; // the transforms of the DrawMesh commands
    std::vector<LocalLights> local_lights;
    std::vector<FillBrush> fills;
    std::vector<float> normals;        // model-space normals of DrawMesh vertices, three floats each (Command::c)
    // Skinned DrawMesh commands: their vertices' bones (Command::address is the first + 1, 0 when the mesh is not skinned)
    // and the bone matrices, 12 floats a bone in vu1_model.h's ps2all_skin layout (right, up, at, pos rows; Command::reserved
    // is the first bone, Command::handle the count). `generation` counts clears, so a recorder can tell whether matrices it
    // added are still in this list.
    std::vector<SkinVertex> skin;
    std::vector<float> bones;
    // The meshes DrawCached commands draw (Command::a), kept alive by the list; cached_vertices counts what they draw.
    std::vector<std::shared_ptr<const CachedMesh>> cached;
    u64 cached_vertices = 0;
    // For the observer, indexed by mesh transform. A first draw can use
    // copied vertices before subsequent draws use the cached GPU buffers.
    std::vector<std::shared_ptr<const CachedMesh>> strip_sources;
    inline static std::atomic<u64> generations{0};
    u64 generation = ++generations;
    std::vector<u32> upload_ends; // one end offset per copied upload
    std::vector<u8> pool; // upload data, copied when the call was made (the guest may overwrite it afterwards)
    // The frame was recorded in widescreen (an enhancement, render_rules.md R-WIDE): its display cameras were widened, so
    // the renderer draws it anamorphic and presents it at 16:9. Set by the recorder when the list is handed over.
    bool widescreen = false;
    u32 fps_millihz = 0;
    bool offscreen_tick = false; // finish the game's render targets between two display samples

    // The state the next draw uses; appended as a SetState command only when it differs from the current one.
    // Returns true when a command was appended.
    bool set_state(const GsState& state) {
        if (!states.empty() && states.back() == state) return false;
        states.push_back(state);
        Command c;
        c.op = Cmd::SetState;
        c.handle = static_cast<Handle>(states.size() - 1);
        commands.push_back(c);
        ++state_changes;
        return true;
    }
    const GsState& current_state() const {
        static const GsState none;
        return states.empty() ? none : states.back();
    }

    void add(const Command& c) { commands.push_back(c); }

    // Copies `bytes` into the pool and returns their offset.
    u32 add_pixels(const void* data, size_t bytes) {
        if (!bytes) return UINT32_MAX;
        if (bytes > UINT32_MAX - pool.size()) throw std::length_error("draw list pixel data exceeds 4 GiB");
        const u32 offset = static_cast<u32>(pool.size());
        const auto* p = static_cast<const u8*>(data);
        pool.insert(pool.end(), p, p + bytes);
        upload_ends.push_back(static_cast<u32>(pool.size()));
        return offset;
    }

    // A draw of `count` vertices copied into the vertex pool.
    void draw(Prim prim, const Vertex* v, u16 count) {
        Command c;
        c.op = Cmd::Draw;
        c.prim = static_cast<u8>(prim);
        c.count = count;
        c.a = static_cast<u32>(vertices.size());
        vertices.insert(vertices.end(), v, v + count);
        commands.push_back(c);
        ++draws;
    }

    // A mesh of count model-space vertices (a triangle list) drawn with transform; normal (three floats a vertex, or null)
    // goes to the normal pool, whose first vertex is c (kNoNormals: none).
    static constexpr u32 kNoNormals = 0xFFFF'FFFF;
    // skin (one a vertex, or null) skins the mesh with bone_count matrices from the bone pool at first_bone (add_bones).
    void draw_mesh(const Vertex* v, u32 count, const MeshTransform& transform, const float* normal = nullptr,
                   const SkinVertex* skin_of = nullptr, u32 first_bone = 0, u32 bone_count = 0) {
        Command c;
        c.op = Cmd::DrawMesh;
        c.prim = static_cast<u8>(Prim::Triangle);
        c.count = static_cast<u16>(std::min<u32>(count, 0xFFFF)); // informational; the renderer reads d
        c.a = static_cast<u32>(vertices.size());
        c.b = static_cast<u32>(meshes.size());
        c.d = count;
        c.c = kNoNormals;
        if (normal) {
            c.c = static_cast<u32>(normals.size() / 3);
            normals.insert(normals.end(), normal, normal + size_t{count} * 3);
        }
        if (skin_of && bone_count) {
            c.address = static_cast<u32>(skin.size()) + 1;
            c.reserved = first_bone, c.handle = bone_count;
            skin.insert(skin.end(), skin_of, skin_of + count);
        }
        vertices.insert(vertices.end(), v, v + count);
        meshes.push_back(transform);
        commands.push_back(c);
        ++draws;
    }

    // The same draw of a mesh the caller keeps: the list refers to it (second_uv: the second texture coordinate set takes
    // the place of the first; bone_count > 0: skinned with the matrices add_bones put at first_bone, the mesh's skin
    // vertices). Nothing of the mesh is copied.
    void draw_cached(const std::shared_ptr<const CachedMesh>& mesh, const MeshTransform& transform, bool second_uv = false,
                     u32 first_bone = 0, u32 bone_count = 0) {
        if (cached.empty() || cached.back() != mesh) cached.push_back(mesh);
        const u32 count = static_cast<u32>(mesh->vertices.size());
        Command c;
        c.op = Cmd::DrawCached;
        c.prim = static_cast<u8>(Prim::Triangle);
        c.count = static_cast<u16>(std::min<u32>(count, 0xFFFF));
        c.a = static_cast<u32>(cached.size() - 1);
        c.b = static_cast<u32>(meshes.size());
        c.c = second_uv ? 1 : 0;
        c.d = count;
        c.handle = bone_count, c.reserved = first_bone;
        meshes.push_back(transform);
        commands.push_back(c);
        ++draws;
        cached_vertices += count;
    }

    // Turns every DrawCached command into the DrawMesh it stands for, with the mesh's vertices, normals and bones copied into
    // the list: a list that is kept (a frame capture) or compared must not depend on the recorder's meshes.
    void resolve_cached() {
        for (Command& c : commands) {
            if (c.op != Cmd::DrawCached) continue;
            const CachedMesh& m = *cached.at(c.a);
            const u32 count = static_cast<u32>(m.vertices.size());
            const bool second_uv = (c.c & 1) != 0 && m.uv2.size() == size_t{count} * 2;
            c.op = Cmd::DrawMesh;
            c.a = static_cast<u32>(vertices.size());
            vertices.insert(vertices.end(), m.vertices.begin(), m.vertices.end());
            if (second_uv)
                for (u32 i = 0; i < count; ++i) vertices[c.a + i].u = m.uv2[2 * i], vertices[c.a + i].v = m.uv2[2 * i + 1];
            c.c = kNoNormals;
            if (m.normals.size() == size_t{count} * 3) {
                c.c = static_cast<u32>(normals.size() / 3);
                normals.insert(normals.end(), m.normals.begin(), m.normals.end());
            }
            if (c.handle && m.skin.size() == count) {
                c.address = static_cast<u32>(skin.size()) + 1;
                skin.insert(skin.end(), m.skin.begin(), m.skin.end());
            } else {
                c.address = 0, c.handle = 0, c.reserved = 0;
            }
        }
        cached.clear();
        cached_vertices = 0;
    }

    void draw_fill(const Vertex* v, u32 count, const MeshTransform& transform, const FillBrush& brush) {
        draw_mesh(v, count, transform);
        commands.back().op = Cmd::DrawFill;
        commands.back().handle = static_cast<u32>(fills.size());
        fills.push_back(brush);
    }

    // Adds count bone matrices (12 floats each) to the pool and returns the first one's number.
    u32 add_bones(const float* m, u32 count) {
        const u32 first = static_cast<u32>(bones.size() / 12);
        bones.insert(bones.end(), m, m + size_t{count} * 12);
        return first;
    }

    void clear_draws() {
        meshes.clear();
        strip_sources.clear();
        local_lights.clear();
        fills.clear();
        normals.clear();
        skin.clear();
        bones.clear();
        cached.clear();
        cached_vertices = 0;
        generation = ++generations;
        states.clear();
        vertices.clear();
        draws = state_changes = 0;
    }
    // Preserve resource registrations and uploads for the next submitted list. Their handles
    // remain resident even if a simulation tick has no presentation of its own.
    void discard_draws() {
        std::erase_if(commands, [](const Command& c) { return c.op > Cmd::Upload; });
        clear_draws();
    }
    void clear() {
        offscreen_tick = false;
        clear_draws();
        commands.clear();
        pool.clear();
        upload_ends.clear();
    }

    u32 draws = 0, state_changes = 0;
};

} // namespace p3fes::graphics
