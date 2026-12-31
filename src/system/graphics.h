#pragma once
// The graphics bindings' state (DESIGN.txt sections 3 and 4; knowledge/graphics_bindings.md has every rule with its
// source and what is UNVERIFIED): the virtual display that answers the GS's privileged registers, the DMAC registers
// the native services answer (status, control and the scratchpad channels), the native draw list the bound calls
// record, and the presents that end a frame. There is no GS local memory, no GS register file for drawing, no VIF, no
// GIF and no microprogram here: a transfer of GS packets is a record of where it went and who sent it.

#include <array>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <unordered_map>
#include <string>
#include <vector>

#include "common/file.h"
#include "common/json.h"
#include "render/renderer.h"
#include "system/draw_list.h"

namespace p3fes::system {

class Services;

// TEX1 filtering selected by the device table at 0x007bccc0 and the PS2All helper at 0x0049ca50.
constexpr bool rw_bilinear(u32 mode) { return mode == 2 || mode == 4 || mode == 6; }
constexpr u8 rw_mip_filter(u32 mode) { return mode == 3 || mode == 4 ? 1 : mode == 5 || mode == 6 ? 2 : 0; }

// The GS's privileged registers (ps2tek): what the game wrote, and what a read answers.
struct GsRegisters {
    u64 pmode = 0, smode1 = 0, smode2 = 0, srfsh = 0, synch1 = 0, synch2 = 0, syncv = 0;
    std::array<u64, 2> dispfb{}, display{};
    u64 extbuf = 0, extdata = 0, extwrite = 0, bgcolor = 0, busdir = 0, siglblid = 0;
    u64 writes = 0, reads = 0, resets = 0;
};

// What DISPFBn selected the last time it was written (ps2tek: FBP in 2,048-word pages, FBW in 64-pixel units).
struct DisplayBuffer {
    bool valid = false;
    u32 fbp = 0, fbw = 0, psm = 0, dbx = 0, dby = 0;
    bool operator==(const DisplayBuffer&) const = default;
};

// One DMAC channel of the scratchpad (8: from the scratchpad, 9: to it) as the registers were written.
struct DmacChannel {
    u32 chcr = 0, madr = 0, qwc = 0, tadr = 0, sadr = 0;
    u64 transfers = 0, bytes = 0;
};

// A render target the bound calls created: a frame or depth buffer at a place in the GS's memory the game names.
struct TargetRecord {
    graphics::Handle handle = 0;
    u32 base = 0, width_blocks = 0, format = 0, width = 0, height = 0;
    bool depth = false;
};

// The summary of one present (and of the frame it ends). Counts are of what was recorded since the previous present.
struct FrameSummary {
    u64 frame = 0;  // 1 for the first present
    u64 cycles = 0; // virtual time of the present, in EE cycles
    u64 vblank = 0; // the vertical blank count at the present
    u32 draws = 0, vertices = 0, state_changes = 0, targets = 0, textures = 0, palettes = 0, uploads = 0, readbacks = 0,
        clears = 0, waits = 0, programs = 0, opaque_transfers = 0;
    u64 opaque_qwords = 0;             // quadwords of the opaque transfers whose size the call gave
    std::map<u32, u32> packet_builders; // the functions that opened packets this frame, with their counts
    std::map<u32, u32> opaque_senders; // the functions that sent this frame's opaque transfers, with their counts
    u64 commands = 0;
    DisplayBuffer buffer; // the buffer now shown
    u32 circuit = 0;      // 0 DISPFB1, 1 DISPFB2
    graphics::Handle target = 0;
};

struct GraphicsOptions {
    fs::path knowledge;  // where knowledge/vu_code.tsv is: the microprogram uploads
    u64 frame_limit = 0; // end the run after this many presents (run --frames), 0: none
    bool trace_calls = false;
    bool stop_on_opaque = false; // run --stop-on-opaque
    // p3fes-tool only: told of every GIF or VIF1 transfer as it starts (path, address, quadwords given, sender), before the
    // packets can change (the VU1 reference machine, src/diagnostics/vu1_machine.h). Never set in play.
    std::function<void(u32, u32, u32, u32)> transfer_observer;
    // p3fes-tool only: given each frame's draw list at its present, before the renderer takes it. Never set in play.
    std::function<void(const graphics::DrawList&)> present_observer;
};

struct GraphicsState {
    GraphicsOptions options;
    GsRegisters gs;
    u64 vsint_cleared_fields = 0; // CSR.VSINT is set by a vertical blank and cleared by a write of 1
    std::array<DisplayBuffer, 2> shown;

    // The DMAC's global registers.
    u32 dmac_ctrl = 0, dmac_pcr = 0, dmac_sqwc = 0, dmac_rbsr = 0, dmac_rbor = 0, dmac_stadr = 0,
        dmac_enabler = 0x1201, dmac_enablew = 0;
    std::array<DmacChannel, 2> spr; // channel 8 and channel 9
    u64 stat_reads = 0, stat_writes = 0, bc0_tests = 0;
    std::array<u32, 2> vif_err{}; // VIF0_ERR and VIF1_ERR as written (the error masks)

    // Drawing. state is what the GS's registers hold between draws (the draw environment's frame, depth, scissor and
    // tests, and what the bound draw calls set): it persists across presents, the list does not.
    graphics::DrawList list;
    graphics::GsState state, state2; // the first and the second context's registers (G-DRAWENV-2)
    std::vector<TargetRecord> targets;
    std::vector<u32> vu_headers;       // the upload headers of knowledge/vu_code.tsv, in file order
    std::map<u32, u32> programs_seen;  // header -> times uploaded
    u32 texture_count = 0;             // texture handles handed out
    u32 palette_count = 0;             // palette handles handed out
    std::map<u32, u64> indirect_calls; // target -> calls, with run --trace-calls
    FrameSummary current;              // counts since the last present
    std::vector<FrameSummary> frames;  // the first four presents and the latest
    u64 presents = 0, display_sets = 0;
    graphics::Handle shown_target = 0;

    // Totals over the run.
    u64 draw_env_clears = 0, display_setup_packets = 0, draw_env2_calls = 0;
    u64 draw_env_calls = 0, draw_env_nonstandard = 0, sync_calls = 0, queue_runs = 0, queue_sends = 0, vsync_flips = 0,
        transfers_gif = 0, transfers_vif1 = 0, transfers_other = 0;
    u32 first_present_cycles = 0;

    // The renderer the presents hand their draw lists to (null: the lists are dropped, as in the services' selftests).
    std::unique_ptr<render::Renderer> renderer;
    // The driver's one store-image request, set from libgraph arguments, never from the packet.
    struct StoreImage {
        u32 request = 0, block = 0, pitch = 0, format = 0, x = 0, y = 0, w = 0, h = 0;
    } store_image;
    std::vector<u32> readback_pixels;
    bool screenshot_last = false;
    fs::path screenshot_dir;
    // Where the opaque transfers came from: the address the game's queue handed over, by the function that sent them.
    std::map<u32, u64> opaque_by_sender;

    // The game's own display variables as the driver last set them (0x00965748 and the next ones), read at each
    // present.
    u32 driver_width = 0, driver_height = 0, driver_depth = 0, driver_flags = 0;

    // RenderWare's device, as the observed standard functions saw it (system/graphics.cpp rw_*): the rasters by their
    // address in guest memory, and the render states as the GS state a draw would use.
    struct RasterRecord {
        graphics::Handle handle = 0;
        u32 width = 0, height = 0, depth = 0, type = 0, format = 0, psm = 0, lock_mode = 0;
        u32 address = 0;              // the RwRaster in guest memory
        graphics::Handle palette = 0; // the palette made for a PAL8 or PAL4 raster (0 until its first palette unlock)
        bool is_target = false;       // a camera, depth or camera texture raster: a render target handle, not a texture
        std::array<u64, 7> pixel_hash{}; // last upload of each mip level, including write unlocks
        u64 palette_hash = 0;
        u8 available_levels = 0; // levels supplied to the renderer
    };
    std::map<u32, RasterRecord> rasters;
    graphics::GsState rw_state;
    u32 rw_texture_raster = 0; // guest raster selected by the RenderWare state setter
    u32 rw_source_blend = 2, rw_dest_blend = 1; // rwBLENDONE and rwBLENDZERO
    bool rw_vertex_alpha = false;               // rwRENDERSTATEVERTEXALPHAENABLE
    u64 rw_alpha_last = 0;                      // the driver's last valid ALPHA_1 image (G-RW-BLEND)
    bool rw_alpha_seen = false;
    struct Camera {
        u32 address = 0;
        graphics::Handle frame = 0,
                         depth = 0; // the render targets of the camera's frame buffer and depth buffer rasters
        bool active = false;        // between CameraBeginUpdate and CameraEndUpdate
    } camera;
    // Widescreen (an enhancement, knowledge/graphics_bindings.md G-WIDE): this frame's mode, taken from
    // widescreen_requested() at each present so that a frame's cameras and its list agree, and the view windows of the
    // display cameras it widened (the four words at camera +0x68: the game's and the ones written in their place).
    bool widescreen = false;
    u32 menu_draw = 0; // current panel's draw callback during the menu walk at 0x003c5760
    graphics::DrawSpace velvet_space = graphics::DrawSpace::Layout; // current Velvet Room panel or widget
    struct WideCamera {
        u32 address = 0;
        std::array<u32, 4> game{}, ours{};
    };
    std::vector<WideCamera> wide_cameras; // display cameras, saved with the guest view windows on a partial step
    u64 wide_camera_syncs = 0, wide_camera_resyncs = 0;
    std::map<u32, u64> packet_opens_by_builder; // the functions that opened a packet in the driver's buffer, by count
    std::map<u64, u64> rw_unmapped_states; // (state << 32 | value) of the render states nothing maps, by count
    // Rasters set as the texture that RasterCreate never made: sets, the setter's caller and the header's first 10 words at the first set.
    struct UnknownRaster { u64 sets = 0; u32 caller = 0; u32 header[10] = {}; };
    std::map<u32, UnknownRaster> unknown_texture_rasters;
    u64 adopted_rasters = 0; // rasters the game built without RasterCreate, taken from their own header (G-RW-ADOPT)
    u32 helper_caller = 0; // the caller of the last run of 0x004ec100 or 0x004f1020 (rw_helper_enter)
    std::map<u32, u64> enqueue_by_caller; // the functions that closed a packet into the driver's queue (0x004d4df0)
    std::map<u32, u64> clear_colours;     // the colours camera clears used (GS units, R in the low byte), by count
    u64 rw_camera_begins = 0, rw_camera_ends = 0, rw_camera_clears = 0, game_image_uploads = 0, im2d_draws = 0, resident_uploads = 0;
    u64 reinterpreted_uploads = 0; // 4-bit and 8-bit rasters converted from the GS order at upload (R-REINTERPRET-T4/T8)
    u64 rw_creates = 0, rw_destroys = 0, rw_locks = 0, rw_unlocks = 0, rw_state_sets = 0, rw_states_unmapped = 0,
        rw_blends_unmapped = 0;
    // Step 5 (RenderWare 3D, system/rw_pipelines.cpp): the PS2All bridge's meshes drawn, left undrawn because their
    // geometry is native (no vertex arrays), or because a pointer was not in guest memory; the triangles drawn.
    u64 ps2all_draws = 0, ps2all_native = 0, ps2all_skipped = 0, ps2all_triangles = 0;
    // The decoded triangle lists of the meshes drawn, by a hash of their sources (system/rw_pipelines.cpp). A mesh's first
    // sighting is copied into the draw list; every later one (a cache hit) refers to it (DrawList::draw_cached), and the
    // renderer keeps its vertices on the GPU.
    using Ps2AllMesh = graphics::CachedMesh;
    std::unordered_map<u64, std::shared_ptr<const Ps2AllMesh>> ps2all_cache;
    std::deque<u64> ps2all_order;
    // Skinning (V-PS2ALL-SKIN): the atomic whose bone matrices RenderWare's skin set-up 0x0046b510 last put in the matrix
    // cache (observed), a serial of those set-ups, and where the last set's matrices went in the draw list's bone pool (the
    // list's generation tells whether they are still there). The bone buffer is reused.
    u32 skin_atomic = 0;
    u64 skin_serial = 0, skin_done_serial = ~0ull, skin_list_generation = ~0ull;
    u32 skin_first_bone = 0, skin_bone_count = 0;
    std::vector<float> skin_bones;
    u64 ps2all_bone_sets = 0;
    // MatFX (V-PS2ALL-MATFX): second coordinate set for an uncached draw.
    std::vector<graphics::Vertex> matfx_dual_vertices;
    u64 ps2all_dual_passes = 0, ps2all_env_passes = 0, ps2all_bump_passes = 0, ps2all_uv_transformed = 0, ps2all_blended[2] = {};
    u64 ps2all_lit = 0, ps2all_local_lights[3]{}; // lit meshes and applied point, spot and soft spot lights
    u64 ps2all_fogged = 0;                       // meshes drawn with fog (V-PS2ALL-FOG)
    std::vector<float> particle_offsets; // signed corner size and rotation for the VU-expanded particle paths
    u32 font_text = 0; // PS2font's string and pen before the instancer advances them
    float font_origin = 0;
    std::vector<graphics::Vertex> im3d_vertices; // RenderWare Im3D (G-RW-IM3D): the triangles of the current draw
    u64 im3d_draws = 0, im3d_triangles = 0, im3d_skipped = 0;
    u64 ps2all_skinned = 0, ps2all_skin_vertices = 0; // skinned meshes and the vertices skinned (V-PS2ALL-SKIN)
    u64 ps2all_cache_hits = 0, ps2all_cache_misses = 0;
    std::map<u32, u64> ps2all_flags; // the geometry flags of the meshes drawn, by count
    // Meshes by the Atlus bridge index their material selects (0x0046ea80: the extension at the offset in the word at
    // gp - 0x45b8, its word +0x80; 0 the stock bridge) and by whether the geometry has two coordinate sets.
    std::map<u32, u64> ps2all_bridge_index;
    u64 ps2all_skip_reason[4] = {}; // atomic, mesh or header; geometry, frame or camera; native; vertices or indices or material
    std::vector<RasterRecord> rw_create_samples; // the first creations, to check the structure's offsets

    void load_programs();
};

// The state of the run in progress (Services::graphics).
GraphicsState& graphics_state();
void present_step(GraphicsState& g);

// Widescreen (G-WIDE): asked for from any thread (the play window's settings, run --widescreen); the game takes it at its
// next present.
void request_widescreen(bool on);
bool widescreen_requested();

// What a stop for an unmodelled hardware register reports: HardwareReached naming it, from native code.
[[noreturn]] void stop_hardware(u32 pc, u32 address, u32 size, bool store);

void write_graphics_report(JsonWriter& out, const GraphicsState& g);

// The hooks the generated code and the runtime call for the registers the native services answer (cpu/runtime.h):
// installed when the services come up and removed when they go.
void install_graphics_hooks(Services& services);
void remove_graphics_hooks();

} // namespace p3fes::system
