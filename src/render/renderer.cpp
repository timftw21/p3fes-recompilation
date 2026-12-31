// The Direct3D 11 renderer (see renderer.h). Everything runs on the render thread's immediate context: resources are
// made from the draw list's create commands, uploads are converted to the storage formats below, primitives are expanded to
// line or triangle lists and drawn with the pixel shader of src/render/shaders/gs.hlsl on rasterizer-ordered views.
//
// Storage formats: a frame buffer or depth buffer is a R32_UINT texture holding the GS's 32-bit words; a texture is
// R32_UINT (one RGBA8 word per texel, 16- and 24-bit texels expanded, the alpha rule applied by the shader from
// TEXA) or R8_UINT (a palette index per texel, 4-bit indexes unpacked). A palette holds the GS's 1 KiB of entries.

#include "render/renderer.h"

#include <d3d11_3.h>
#include <dxgi.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <limits>
#include <chrono>
#include <mutex>
#include <set>
#include <span>
#include <thread>
#include <unordered_map>

#include "common/sha256.h"
#include "mods/textures.h"
#include "render/gs.h"
#include "render/vu1_programs.h"
#include "render/vu1_projection.h"
#include "render/wide_layout.h"

#include "gs_ps_main.h"
#include "gs_ps_main_scaled.h"
#include "gs_ps_anisotropic.h"
#include "gs_ps_msaa.h"
#include "gs_ps_msaa_scaled.h"
#include "gs_cs_resolve.h"
#include "gs_cs_target_view.h"
#include "gs_cs_fxaa.h"
#include "gs_ps_present.h"
#include "gs_vs_full.h"
#include "gs_vs_main.h"
#include "vu1_Mesh.h"
#include "vu1_MeshSkin.h"
#include "vu1_Project.h"
#include "vu1_MeshParallel.h"
#include "vu1_MeshParallelSkin.h"
#include "vu1_TransformUV.h"
#include "vu1_TransformUVSkin.h"
#include "vu1_TransformUVParallel.h"
#include "vu1_TransformUVParallelSkin.h"
#include "vu1_Environment.h"
#include "vu1_EnvironmentSkin.h"
#include "vu1_EnvironmentParallel.h"
#include "vu1_EnvironmentParallelSkin.h"
#include "vu1_Bump.h"
#include "vu1_BumpSkin.h"
#include "vu1_BumpParallel.h"
#include "vu1_BumpParallelSkin.h"
#include "vu1_Fill.h"
#include "vu1_FillParallel.h"
#include "vu1_Stroke.h"
#include "vu1_StrokeParallel.h"
#include "vu1_Font.h"
#include "vu1_FontParallel.h"
#include "vu1_Particle.h"
#include "vu1_ParticleSprite.h"
#include "vu1_ParticleRotated.h"

namespace p3fes::render {

using graphics::Cmd;
using graphics::Command;
using graphics::DrawList;
using graphics::GsState;
using graphics::Handle;
using graphics::Kind;
using graphics::Prim;
using graphics::Vertex;
using Microsoft::WRL::ComPtr;

namespace {

u64 hash_bytes(const void* data, size_t size, u64 seed = 0xCBF29CE484222325ull) {
    const auto* p = static_cast<const u8*>(data);
    u64 h = seed;
    size_t i = 0;
    for (; i + 8 <= size; i += 8) {
        u64 v;
        std::memcpy(&v, p + i, 8);
        h = (h ^ v) * 0x100000001B3ull;
        h ^= h >> 29;
    }
    for (; i < size; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
    return h ^ (h >> 32);
}

// The pixel format a depth buffer's ZBUF.PSM nibble names (0 Z32, 1 Z24, 2 Z16, 0xA Z16S), as a full PSM code.
u32 depth_psm(u32 raw) { return raw < 0x30 ? 0x30 + raw : raw; }

struct Surface {
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
};

// A render target. Its sizes are the GS's; the texture holds s pixels down for each (the internal resolution scale,
// R-SCALE: 1 is the reference) and s across, or 4 s / 3 in widescreen (R-WIDE: the anamorphic 16:9 picture). GS column
// x is the texture's columns px(x) up to px(x + 1): those whose sample point (X / (num / den)) is in it.
struct Target : Surface {
    u32 want_w = 0, want_h = 0; // what the create command said (0: size by use)
    u32 w = 0, h = 0;           // the allocated size, in the GS's pixels
    u32 s = 1;                  // the scale the texture was made at
    bool wide = false;          // ... and whether it is widescreen's
    u32 psm = 0;
    u32 num() const { return wide ? 4 * s : s; } // the texture's columns for each of the GS's: num / den
    u32 den() const { return wide ? 3 : 1; }
    u32 px(u32 x) const { return u32((u64(x) * num() + den() - 1) / den()); } // the first column of GS column x
    u32 lx(u32 x) const { return u32(u64(x) * den() / num()); }               // the GS column a column belongs to
    u32 pw() const { return px(w); } // the texture's size
    u32 ph() const { return h * s; }
    bool depth = false;
    Surface samples; // allocated on first mesh draw, one array slice per MSAA sample
    bool needs_resolve = false;
};

struct GpuTexture {
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    u32 width = 0, height = 0;
    bool indexed = false;
    std::vector<u8> pixels;
};

struct TextureRes {
    std::optional<u64> replacement_hash;
    u32 w = 0, h = 0, psm = 0;
    u32 levels = 1;
    bool indexed = false, palette4 = false;
    std::vector<u8> shadow; // the texels in the storage format (4 bytes each, or 1 for an index)
    std::shared_ptr<GpuTexture> gpu;
    bool dirty = true;
    // A texture whose content keeps changing (a movie's picture, each frame) stops going through the content cache: it
    // keeps its shadow and one GPU texture of its own, updated in place (Renderer::Impl::sync_streaming).
    u32 changes = 0; // times the content changed after a GPU copy existed
    bool streaming = false;
    u32 stream_levels = 0;
    std::shared_ptr<GpuTexture> stream;

    size_t level_offset(u32 level) const {
        size_t texels = 0;
        for (u32 i = 0; i < level; ++i) texels += size_t{std::max(1u, w >> i)} * std::max(1u, h >> i);
        return texels * (indexed ? 1 : 4);
    }
};

struct PaletteRes {
    u32 entries = 256, psm = 0;
    std::array<u32, 512> words{};
    u32 capacity() const { return psm::class_of(psm) == 2 ? 512u : 256u; }
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    bool dirty = true;
};

// What the vertex shader reads: the draw list's vertex and a flag that all three vertices of the triangle share one
// depth (then the depth is passed flat: interpolating three equal floats is not exact, and the GS's depth is an
// integer). Meshes carry a model-space normal. Textured sprites use the same space
// for the two starting coordinates and steps, and zconst for the texture unit.
struct GpuVertex {
    Vertex v;
    float zconst = 0;
    float normal[4] = {};
};
static_assert(sizeof(GpuVertex) == 64);

// Immutable buffers of one cached mesh. Both UV sets and the skin stream share the same index order.
struct MeshBuffers {
    std::weak_ptr<const graphics::CachedMesh> owner; // the buffers go when the mesh does
    ComPtr<ID3D11Buffer> vertices[2];                // the mesh's coordinates; the second coordinate set in place of them
    ComPtr<ID3D11Buffer> skin;                       // stream 1 of a skinned draw
    ComPtr<ID3D11Buffer> indices;                    // absent for a mesh with no shared vertices
    u32 count = 0;                                   // triangle corners
    u32 vertex_count = 0;                            // distinct input vertices
    u64 bytes = 0;
    u64 last_used = 0; // the number of the last list that drew the mesh
};

u32 expand16(u32 v) {
    const u32 r = (v & 31) << 3, g = ((v >> 5) & 31) << 3, b = ((v >> 10) & 31) << 3;
    return r | g << 8 | b << 16 | ((v & 0x8000) ? 0x80000000u : 0);
}

// The counts of a list into a sum (the times are added when they are known).
void add_stats(FrameStats& t, const FrameStats& f) {
    t.commands += f.commands, t.draws += f.draws, t.vertices += f.vertices, t.state_changes += f.state_changes;
    t.texture_uploads += f.texture_uploads, t.texture_cache_hits += f.texture_cache_hits;
    t.palette_uploads += f.palette_uploads, t.target_switches += f.target_switches, t.clears += f.clears;
    t.uploads += f.uploads, t.readbacks += f.readbacks, t.targets_made += f.targets_made, t.skipped_draws += f.skipped_draws;
    t.mesh_draws += f.mesh_draws, t.skinned_draws += f.skinned_draws, t.bone_uploads += f.bone_uploads;
}

} // namespace

// Each PS2All pass has the same four combinations of camera and bone input.
// The environment program uses the base transform on its first kick.
static constexpr std::span<const BYTE> mesh_code[] = {
    g_vs_Mesh, g_vs_MeshSkin, g_vs_MeshParallel, g_vs_MeshParallelSkin,
    g_vs_TransformUV, g_vs_TransformUVSkin, g_vs_TransformUVParallel, g_vs_TransformUVParallelSkin,
    g_vs_Environment, g_vs_EnvironmentSkin, g_vs_EnvironmentParallel, g_vs_EnvironmentParallelSkin,
    g_vs_Bump, g_vs_BumpSkin, g_vs_BumpParallel, g_vs_BumpParallelSkin,
    g_vs_Fill, g_vs_FillParallel, g_vs_Stroke, g_vs_StrokeParallel, g_vs_Font, g_vs_FontParallel,
    g_vs_Particle, g_vs_ParticleSprite, g_vs_ParticleRotated
};

static size_t mesh_shader(const graphics::MeshTransform& t, bool skin, bool fill) {
    const auto program = vu1::program(t.program);
    const bool parallel = program.ps2all() || program.brush() ? program.parallel : t.projection == 2;
    constexpr size_t fill_index = 4 * (static_cast<size_t>(graphics::MeshPass::Bump) + 1);
    constexpr size_t stroke_index = fill_index + 2, font_index = stroke_index + 2, particle_index = font_index + 2;
    static_assert(std::size(mesh_code) == particle_index + 3);
    if (fill) {
        const auto first = program.path == vu1::Path::Stroke ? stroke_index
                         : program.path == vu1::Path::Font ? font_index : fill_index;
        return first + size_t(parallel);
    }
    if (program.path == vu1::Path::Particle && !parallel) return particle_index;
    if (program.path == vu1::Path::Sprite) return particle_index + 1;
    if (program.path == vu1::Path::RotatedSprite) return particle_index + 2;
    const auto pass = program.path == vu1::Path::UV || program.path == vu1::Path::DualUV
                          ? graphics::MeshPass::TransformUV : t.pass;
    return 4 * static_cast<size_t>(pass) + size_t(parallel) * 2 + size_t(skin);
}

struct Renderer::Impl {
    RendererOptions options;
    DeviceInfo info;
    std::string error, first_error; // what the last list came to, and the first failure of the run (under `mutex`)
    std::string list_error;         // the list being drawn (render thread)
    std::atomic<bool> lost{false};

    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11DeviceContext3> offscreen_ctx;
    std::array<HANDLE, 4> completed{};
    size_t submission = 0;
    ComPtr<ID3D11VertexShader> vs_main, vs_full, vs_mesh[std::size(mesh_code)];
    ComPtr<ID3D11VertexShader> vs_project;
    ComPtr<ID3D11GeometryShader> stream_mesh;
    ComPtr<ID3D11InputLayout> projected_layout;
    ComPtr<ID3D11Buffer> transformed;
    static constexpr UINT kTransformedStride = 14 * sizeof(float);
    UINT transformed_capacity = 0;
    ComPtr<ID3D11PixelShader> ps_main, ps_main_scaled, ps_present; // ps_main_scaled: above 1x (R-SCALE)
    ComPtr<ID3D11PixelShader> ps_anisotropic, ps_msaa, ps_msaa_scaled;
    ComPtr<ID3D11ComputeShader> cs_resolve, cs_fxaa, cs_target_view;
    ComPtr<ID3D11Buffer> cb_target_view;
    Surface target_view;
    u32 view_w = 0, view_h = 0;
    ID3D11PixelShader* bound_ps = nullptr;
    ComPtr<ID3D11InputLayout> layout, layout_skin; // the second adds the bones of a skinned DrawMesh (stream 1)
    ComPtr<ID3D11Buffer> cb_draw, cb_present, cb_mesh, cb_fill, cb_lights, vertex_buffer;
    size_t vertex_capacity = 0;
    // Skinned DrawMesh commands (V-PS2ALL-SKIN): the bones of each expanded vertex (stream 1, filled only for skinned
    // ranges; the others are never read), and the bone matrices of the draw in a constant buffer (b2), uploaded when they
    // change (the meshes of one atomic share them).
    ComPtr<ID3D11Buffer> skin_buffer, cb_bones;
    size_t skin_capacity = 0;
    std::vector<graphics::SkinVertex> expanded_skin;
    // Meshes drawn by reference: their buffers by the mesh's id (graphics::CachedMesh), kept while the recorder's cache or a
    // queued list holds the mesh, and never past the budget (the least recently drawn go first).
    std::unordered_map<u64, MeshBuffers> mesh_gpu;
    u64 mesh_bytes = 0, list_number = 0;
    static constexpr u64 kMeshBufferLimit = 256ull << 20;
    std::vector<GpuVertex> mesh_scratch;
    std::vector<graphics::SkinVertex> skin_scratch;
    std::vector<u32> mesh_order;
    std::vector<u16> mesh_indices;
    std::array<u16, 65536> mesh_remap{};
    ID3D11Buffer* bound_vertex_buffer = nullptr; // what stream 0 holds during a list
    const float* bones_bound = nullptr;
    u32 bones_bound_count = 0;
    std::array<float, 4 + 768 * 4> bone_constants{};
    ComPtr<ID3D11RasterizerState> rasterizer;
    // The same three culling modes for each coverage pattern, indexed by kMsaa and graphics::MeshCull.
    std::array<std::array<ComPtr<ID3D11RasterizerState1>, 3>, kMsaa.size()> mesh_rasterizers;
    ComPtr<ID3D11DepthStencilState> no_depth;
    ComPtr<ID3D11BlendState> no_blend;
    ComPtr<ID3D11Texture2D> null_z;
    ComPtr<ID3D11UnorderedAccessView> null_z_uav;
    ComPtr<ID3D11Texture2D> dummy_tex;
    ComPtr<ID3D11ShaderResourceView> dummy_srv;

    std::unordered_map<Handle, Target> targets;
    std::unordered_map<Handle, TextureRes> textures;
    std::unordered_map<Handle, PaletteRes> palettes;
    std::unordered_map<const mods::Texture*, ComPtr<ID3D11ShaderResourceView>> replacements;
    std::unordered_multimap<u64, std::shared_ptr<GpuTexture>> cache;
    u64 cache_bytes = 0;
    static constexpr u64 kCacheLimit = 512ull << 20;
    // A texture whose content has changed this many times after reaching the GPU becomes a streaming one.
    static constexpr u32 kStreamAfterChanges = 3;

    // The internal resolution scale (R-SCALE) and widescreen (R-WIDE): every render target is made at them. A new scale
    // asked for (set_scale) is taken at the start of the next list, and widescreen with the first list recorded in it
    // (DrawList::widescreen); either resamples the targets that exist.
    u32 scale = 1;
    bool wide = false;
    std::atomic<u32> requested_scale{1};
    std::atomic<Filters> requested_filters{};
    Filters filters;
    size_t sample_pattern = 0;
    // What the current list asks for, and whether the card had no room for its samples or its scale. A refusal holds until
    // something else is asked for, so that not every list tries again.
    struct Asked {
        u8 msaa = 1;
        u32 scale = 1;
        bool wide = false;
        bool operator==(const Asked&) const = default;
    } asked;
    bool msaa_refused = false, scale_refused = false;
    Surface fxaa;
    u32 fxaa_w = 0, fxaa_h = 0;
    ID3D11Texture2D* filtered_source = nullptr;
    std::array<u32, 4> filtered_rect{}, filtered_mix{};
    // Widescreen's 4:3 area (R-WIDE): the render targets a present showed, and the last display area's size.
    std::set<Handle> displays;
    u32 display_w = 640, display_h = 448;
    // Render targets holding a copy of the screen (a 2D draw into them read a display buffer or another copy): an element
    // that reads one is a screen effect (R-WIDE).
    std::set<Handle> screen_copies;
    // Where widescreen puts an element of 2D drawn into a display buffer (R-WIDE): across the whole 16:9 picture (a screen
    // effect), or in the 4:3 area flush with the picture's left edge, at the middle, or flush with its right edge.
    static constexpr u8 kNoAnchor = wide::kNone, kWide = wide::kWide, kLeft = wide::kLeft, kMiddle = wide::kMiddle,
                        kRight = wide::kRight;
    static constexpr u32 kMaxScale = 8;
    static constexpr u32 kMaxTextureSize = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION; // 16,384

    // The scratch copy of a target sampled as a texture while it is also the frame being drawn.
    ComPtr<ID3D11Texture2D> scratch_tex;
    ComPtr<ID3D11ShaderResourceView> scratch_srv;
    Handle scene_copy = 0;
    u32 scratch_w = 0, scratch_h = 0;

    // The render thread.
    std::thread thread;
    inline static thread_local Impl* render_thread = nullptr;
    std::mutex mutex;
    std::recursive_mutex context_mutex; // immediate context and results, including calls made by the frame sink
    std::atomic<u32> context_waiters{0};

    // The context for a call from outside. The render thread lets such a caller go first (yield_context): while the settings
    // are open it redraws them between lists without a pause, and with the bare mutex a caller could wait for ever.
    struct ContextAccess {
        std::recursive_mutex& held;
        explicit ContextAccess(Impl& m) : held(m.context_mutex) {
            m.context_waiters.fetch_add(1);
            held.lock();
            if (m.context_waiters.fetch_sub(1) == 1) m.context_waiters.notify_all();
        }
        ~ContextAccess() { held.unlock(); }
        ContextAccess(const ContextAccess&) = delete;
        ContextAccess& operator=(const ContextAccess&) = delete;
    };
    void yield_context() const {
        for (u32 n; (n = context_waiters.load()) != 0;) context_waiters.wait(n);
    }
    std::condition_variable wake, idle;
    std::deque<DrawList> queue;
    // Lists already drawn and cleared, their vectors' capacity kept, for the recorder to fill again (Renderer::recycle):
    // a list is a few megabytes of vectors that would otherwise grow from nothing and be freed every frame.
    std::vector<DrawList> spare_lists;
    static constexpr size_t kSpareLists = 6;
    bool busy = false, stopping = false;
    Renderer* owner = nullptr; // for the frame sink's calls

    // Results. Headless runs keep every list's statistics. Play overwrites the oldest of the last kPlayStats: a session has no
    // end, and growing the vector would stall the render thread.
    static constexpr size_t kPlayStats = 64;
    std::vector<FrameStats> stats;
    size_t stats_count = 0; // lists so far
    FrameStats sum;         // over all of them
    size_t stats_at(size_t list) const { return options.sink ? list % kPlayStats : list; }
    size_t begun = 0; // commands of the current list started so far
    std::vector<ScreenshotRecord> shots;
    std::set<u64> shot_frames;
    std::set<u64> hash_frames;
    std::vector<std::pair<u64, std::string>> image_hash_list;
    FrameStats cur;
    struct Presented {
        u32 x = 0, y = 0, w = 0, h = 0;
        u32 x2 = 0, y2 = 0, h2 = 0, mix = 0;
        bool valid = false;
        Handle target = 0;
    } presented;
    bool have_presented = false;
    std::vector<u32> readback_pixels;

    // GPU timing: a disjoint query and two timestamps per list, resolved when they are ready.
    struct Timing {
        ComPtr<ID3D11Query> disjoint, begin, end;
        size_t stats_index = 0;
        bool active = false;
    };
    std::deque<Timing> timings;

    bool wait_for_gpu(HANDLE event) const {
        for (;;) {
            const DWORD status = WaitForSingleObject(event, 100);
            if (status != WAIT_TIMEOUT) return status == WAIT_OBJECT_0;
            if (FAILED(dev->GetDeviceRemovedReason())) return false;
        }
    }

    ~Impl() {
        shutdown();
        for (HANDLE event : completed) {
            if (!event) continue;
            wait_for_gpu(event);
            CloseHandle(event);
        }
    }

    void shutdown() {
        {
            std::lock_guard lock(mutex);
            stopping = true;
        }
        wake.notify_all();
        if (thread.joinable()) thread.join();
        if (options.sink && owner) options.sink->renderer_closed();
        owner = nullptr;
    }

    // ---------------------------------------------------------------------------------------------------------
    // Errors
    // ---------------------------------------------------------------------------------------------------------

    void report(std::string what) {
        if (list_error.empty()) list_error = std::move(what);
    }

    void publish_error(const std::string& what) {
        {
            std::lock_guard lock(mutex);
            const bool news = !what.empty() && what != error;
            error = what;
            if (first_error.empty()) first_error = what;
            if (!news) return;
        }
        if (options.sink && owner) options.sink->failed(*owner, what);
    }

    static std::string lost_message(HRESULT hr) {
        return std::format("the graphics device was lost (HRESULT 0x{:08x})", u32(hr));
    }

    // Drawing on a lost device fails without a word, so it is asked after every list and every failed readback.
    void check_device() {
        const HRESULT hr = dev->GetDeviceRemovedReason();
        if (SUCCEEDED(hr) || lost.exchange(true)) return;
        list_error = lost_message(hr);
        publish_error(list_error);
    }

    // ---------------------------------------------------------------------------------------------------------
    // Device
    // ---------------------------------------------------------------------------------------------------------

    bool init(std::string& why) {
        UINT flags = options.debug_layer ? D3D11_CREATE_DEVICE_DEBUG : 0;
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        D3D_FEATURE_LEVEL got{};
        ComPtr<IDXGIAdapter1> best;
        if (options.device) {
            // The device of the run before (a restart in play): its immediate context starts from the default state, as
            // a new device's does.
            dev = static_cast<ID3D11Device*>(options.device);
            if (const HRESULT gone = dev->GetDeviceRemovedReason(); FAILED(gone)) {
                why = lost_message(gone);
                return false;
            }
            dev->GetImmediateContext(&ctx);
            ctx->ClearState();
            got = dev->GetFeatureLevel();
        } else if (!options.force_warp) {
            ComPtr<IDXGIFactory1> factory;
            if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
                SIZE_T best_memory = 0;
                for (UINT i = 0;; ++i) {
                    ComPtr<IDXGIAdapter1> a;
                    if (FAILED(factory->EnumAdapters1(i, &a))) break;
                    DXGI_ADAPTER_DESC1 d{};
                    if (FAILED(a->GetDesc1(&d))) continue;
                    if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
                    if (!best || d.DedicatedVideoMemory > best_memory) best = a, best_memory = d.DedicatedVideoMemory;
                }
            }
        }
        HRESULT hr = options.device ? S_OK : E_FAIL;
        if (best) {
            hr = D3D11CreateDevice(best.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels, 2, D3D11_SDK_VERSION,
                                   &dev, &got, &ctx);
            if (FAILED(hr) && (flags & D3D11_CREATE_DEVICE_DEBUG)) {
                flags &= ~UINT(D3D11_CREATE_DEVICE_DEBUG);
                hr = D3D11CreateDevice(best.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels, 2,
                                       D3D11_SDK_VERSION, &dev, &got, &ctx);
            }
        }
        D3D11_FEATURE_DATA_D3D11_OPTIONS2 hw_options{};
        if (options.device) {
            // Its adapter is read below; a device without ROVs was a WARP device already.
        } else if (FAILED(hr) || !dev ||
            FAILED(dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &hw_options, sizeof(hw_options))) ||
            !hw_options.ROVsSupported) {
            ctx.Reset();
            dev.Reset();
            info.warp = true;
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels, 2, D3D11_SDK_VERSION, &dev,
                                   &got, &ctx);
            if (FAILED(hr) && (flags & D3D11_CREATE_DEVICE_DEBUG)) {
                flags &= ~UINT(D3D11_CREATE_DEVICE_DEBUG);
                hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels, 2, D3D11_SDK_VERSION,
                                       &dev, &got, &ctx);
            }
        }
        if (FAILED(hr) || !dev) {
            why = std::format("no Direct3D 11 device could be created (HRESULT 0x{:08x})", u32(hr));
            return false;
        }
        info.feature_level = got == D3D_FEATURE_LEVEL_11_1 ? 0x1101 : 0x1100;
        {
            ComPtr<IDXGIDevice> dxgi;
            ComPtr<IDXGIAdapter> adapter;
            DXGI_ADAPTER_DESC d{};
            if (SUCCEEDED(dev.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&d))) {
                char name[256] = {};
                for (size_t i = 0; i < std::size(d.Description) && d.Description[i]; ++i)
                    name[i] = char(d.Description[i] < 128 ? d.Description[i] : '?');
                info.adapter = name;
                info.video_memory = d.DedicatedVideoMemory;
                if (info.adapter.find("Basic Render") != std::string::npos ||
                    info.adapter.find("WARP") != std::string::npos)
                    info.warp = true;
            }
        }
        D3D11_FEATURE_DATA_D3D11_OPTIONS2 o2{};
        if (SUCCEEDED(dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &o2, sizeof(o2))))
            info.rov = o2.ROVsSupported != 0;
        if (!info.rov) {
            why = std::format("the device ({}) has no rasterizer-ordered views; the copy-of-the-target fallback of "
                              "DESIGN.txt section 4 is not built yet",
                              info.adapter);
            return false;
        }
        if (!options.sink && options.threaded && SUCCEEDED(ctx.As(&offscreen_ctx))) {
            for (HANDLE& event : completed) {
                event = CreateEventW(nullptr, FALSE, TRUE, nullptr);
                if (!event) {
                    why = "could not create the GPU completion event";
                    return false;
                }
            }
        }
        return create_pipeline(why);
    }

    bool create_pipeline(std::string& why) {
        const auto check = [&](HRESULT hr, const char* what) {
            if (SUCCEEDED(hr)) return true;
            why = std::format("{} failed (HRESULT 0x{:08x})", what, u32(hr));
            return false;
        };
        if (!check(dev->CreateVertexShader(g_vs_main, sizeof(g_vs_main), nullptr, &vs_main),
                   "CreateVertexShader(main)"))
            return false;
        if (!check(dev->CreateVertexShader(g_vs_full, sizeof(g_vs_full), nullptr, &vs_full),
                   "CreateVertexShader(full)"))
            return false;
        for (size_t i = 0; i < std::size(mesh_code); ++i)
            if (!check(dev->CreateVertexShader(mesh_code[i].data(), mesh_code[i].size(), nullptr, &vs_mesh[i]),
                       "CreateVertexShader(VU1)")) return false;
        if (!check(dev->CreatePixelShader(g_ps_main, sizeof(g_ps_main), nullptr, &ps_main), "CreatePixelShader(main)"))
            return false;
        if (!check(dev->CreatePixelShader(g_ps_main_scaled, sizeof(g_ps_main_scaled), nullptr, &ps_main_scaled),
                   "CreatePixelShader(main scaled)"))
            return false;
        if (!check(dev->CreatePixelShader(g_ps_present, sizeof(g_ps_present), nullptr, &ps_present),
                   "CreatePixelShader(present)"))
            return false;
        if (!check(dev->CreatePixelShader(g_ps_anisotropic, sizeof(g_ps_anisotropic), nullptr, &ps_anisotropic),
                   "CreatePixelShader(anisotropic)") ||
            !check(dev->CreatePixelShader(g_ps_msaa, sizeof(g_ps_msaa), nullptr, &ps_msaa), "CreatePixelShader(MSAA)") ||
            !check(dev->CreatePixelShader(g_ps_msaa_scaled, sizeof(g_ps_msaa_scaled), nullptr, &ps_msaa_scaled),
                   "CreatePixelShader(MSAA scaled)") ||
            !check(dev->CreateComputeShader(g_cs_resolve, sizeof(g_cs_resolve), nullptr, &cs_resolve), "CreateComputeShader(resolve)") ||
            !check(dev->CreateComputeShader(g_cs_target_view, sizeof(g_cs_target_view), nullptr, &cs_target_view),
                   "CreateComputeShader(target view)") ||
            !check(dev->CreateComputeShader(g_cs_fxaa, sizeof(g_cs_fxaa), nullptr, &cs_fxaa), "CreateComputeShader(FXAA)"))
            return false;
        const D3D11_INPUT_ELEMENT_DESC elements[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 1, DXGI_FORMAT_R32_FLOAT, 0, 40, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 2, DXGI_FORMAT_R32_FLOAT, 0, 44, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"NORMAL", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        // Mesh shaders use xyz of NORMAL, the 2D sprite shader uses all four components.
        if (!check(dev->CreateInputLayout(elements, 6, g_vs_Mesh, sizeof(g_vs_Mesh), &layout), "CreateInputLayout"))
            return false;
        D3D11_INPUT_ELEMENT_DESC skin_elements[8];
        std::copy_n(elements, 6, skin_elements);
        skin_elements[6] = {"BLENDINDICES", 0, DXGI_FORMAT_R32_UINT, 1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0};
        skin_elements[7] = {"BLENDWEIGHT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 4, D3D11_INPUT_PER_VERTEX_DATA, 0};
        if (!check(dev->CreateInputLayout(skin_elements, 8, g_vs_MeshSkin, sizeof(g_vs_MeshSkin), &layout_skin),
                   "CreateInputLayout(skin)"))
            return false;
        // A pass-through stream-output object made from the vertex shader's output signature. All the mesh
        // shaders write these same attributes. The flat attributes are duplicates and VSProject restores them.
        const D3D11_SO_DECLARATION_ENTRY outputs[] = {
            {0, "SV_Position", 0, 0, 4, 0}, {0, "TEXCOORD", 0, 0, 4, 0},
            {0, "TEXCOORD", 1, 0, 2, 0}, {0, "COLOR", 0, 0, 4, 0},
        };
        const D3D11_INPUT_ELEMENT_DESC inputs[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 40, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        if (!check(dev->CreateGeometryShaderWithStreamOutput(g_vs_Mesh, sizeof(g_vs_Mesh), outputs, std::size(outputs),
                    &kTransformedStride, 1, D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &stream_mesh), "CreateGeometryShaderWithStreamOutput") ||
            !check(dev->CreateVertexShader(g_vs_Project, sizeof(g_vs_Project), nullptr, &vs_project), "CreateVertexShader(project)") ||
            !check(dev->CreateInputLayout(inputs, std::size(inputs), g_vs_Project, sizeof(g_vs_Project), &projected_layout),
                   "CreateInputLayout(project)"))
            return false;
        const auto make_cb = [&](u32 bytes, ComPtr<ID3D11Buffer>& out, bool dynamic = false) {
            D3D11_BUFFER_DESC d{};
            d.ByteWidth = bytes;
            d.Usage = dynamic ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_DEFAULT;
            if (dynamic) d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            return check(dev->CreateBuffer(&d, nullptr, &out), "CreateBuffer(constants)");
        };
        if (!make_cb(sizeof(DrawConstants), cb_draw, true) || !make_cb(sizeof(PresentConstants), cb_present) ||
            !make_cb(sizeof(vu1::MeshConstants), cb_mesh, true) ||
            !make_cb(sizeof(graphics::LocalLights), cb_lights) || !make_cb(sizeof(graphics::FillBrush), cb_fill) ||
            !make_cb(8 * sizeof(u32), cb_target_view) ||
            !make_cb(static_cast<u32>(sizeof(bone_constants)), cb_bones))
            return false;
        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.ScissorEnable = TRUE;
        rd.DepthClipEnable = FALSE;
        if (!check(dev->CreateRasterizerState(&rd, &rasterizer), "CreateRasterizerState")) return false;
        ComPtr<ID3D11Device1> dev1;
        if (!check(dev.As(&dev1), "QueryInterface(ID3D11Device1)")) return false;
        D3D11_RASTERIZER_DESC1 mesh{};
        mesh.FillMode = D3D11_FILL_SOLID;
        mesh.ScissorEnable = mesh.DepthClipEnable = TRUE;
        mesh.FrontCounterClockwise = TRUE; // RenderWare front faces are counterclockwise on the render target.
        constexpr std::array cull_modes{D3D11_CULL_NONE, D3D11_CULL_BACK, D3D11_CULL_FRONT};
        for (size_t pattern = 0; pattern < kMsaa.size(); ++pattern) {
            // UAV-only drawing: the rasterizer supplies SV_Coverage, with no hardware depth or colour attachment.
            mesh.ForcedSampleCount = pattern ? kMsaa[pattern] : 0;
            for (size_t i = 0; i < cull_modes.size(); ++i) {
                mesh.CullMode = cull_modes[i];
                if (!check(dev1->CreateRasterizerState1(&mesh, &mesh_rasterizers[pattern][i]),
                           "CreateRasterizerState1(mesh)")) return false;
            }
        }
        D3D11_DEPTH_STENCIL_DESC dd{};
        if (!check(dev->CreateDepthStencilState(&dd, &no_depth), "CreateDepthStencilState")) return false;
        D3D11_BLEND_DESC bd{};
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (!check(dev->CreateBlendState(&bd, &no_blend), "CreateBlendState")) return false;
        // The 1 x 1 depth buffer a draw without one is bound to (the shader never touches it) and a dummy texture.
        {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = td.Height = 1;
            td.MipLevels = td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R32_UINT;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
            if (!check(dev->CreateTexture2D(&td, nullptr, &null_z), "CreateTexture2D(null depth)")) return false;
            if (!check(dev->CreateUnorderedAccessView(null_z.Get(), nullptr, &null_z_uav),
                       "CreateUnorderedAccessView(null)"))
                return false;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            const u32 zero = 0;
            const D3D11_SUBRESOURCE_DATA empty{&zero, sizeof(zero), 0};
            if (!check(dev->CreateTexture2D(&td, &empty, &dummy_tex), "CreateTexture2D(dummy)")) return false;
            if (!check(dev->CreateShaderResourceView(dummy_tex.Get(), nullptr, &dummy_srv),
                       "CreateShaderResourceView(dummy)"))
                return false;
        }
        if (!warm()) {
            why = "could not prepare the renderer's startup draws";
            return false;
        }
        return true;
    }

    // Exercise each embedded shader before the first frame, using the same bindings as a real draw.
    bool warm() {
        if (!ensure_vertex_buffer(3)) return false;
        const GpuVertex v[3] = {{{0, 0, 1}, 1}, {{8, 0, 1}, 1}, {{0, 8, 1}, 1}};
        upload_vertices(v, 3);
        expanded_skin.resize(3);
        if (!upload_skin()) return false;

        D3D11_TEXTURE2D_DESC td{};
        td.Width = td.Height = 8;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> out;
        ComPtr<ID3D11RenderTargetView> rtv;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &out)) ||
            FAILED(dev->CreateRenderTargetView(out.Get(), nullptr, &rtv)))
            return false;

        graphics::MeshTransform mesh;
        mesh.raster_w = mesh.raster_h = 1;
        mesh.far_plane = 2;
        const graphics::FillBrush brush{};
        const float bone[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        GsState state;
        state.frame = 1;
        for (u32 s : {1u, 2u}) {
            Target& t = targets[state.frame];
            t.s = s;
            if (!allocate_target(t, 8, 8)) return false;
            bind_common();
            DrawRange range;
            range.count = 3;
            if (!draw(state, range)) return false;
            range.mesh = &mesh;
            using graphics::MeshPass;
            for (bool parallel : {false, true}) {
                mesh.projection = parallel ? 2.0f : 1.0f;
                range.fill = &brush;
                for (const auto& group : vu1::groups) {
                    if (!vu1::Program{group.path}.brush()) continue;
                    mesh.program = group.header[parallel ? 2 : 0];
                    if (!draw(state, range)) return false;
                }
                range.fill = nullptr;
                mesh.program = 0;
                for (MeshPass pass : {MeshPass::Base, MeshPass::TransformUV, MeshPass::Environment, MeshPass::Bump}) {
                    mesh.pass = pass;
                    if (!draw(state, range)) return false;
                    range.bones = bone, range.bone_count = 1;
                    if (!draw(state, range)) return false;
                    range.bones = nullptr, range.bone_count = 0;
                }
                mesh.pass = MeshPass::Base;
            }
            mesh.projection = 1;
            for (u32 header : {0x5cc190u, 0x5ca720u, 0x77b260u}) {
                mesh.program = header;
                if (!draw(state, range)) return false;
            }
            // Prepare the optional shaders before a live switch can put them on the frame's critical path.
            GsState textured = state;
            textured.textured = textured.bilinear = true;
            textured.texture = 1;
            auto& dummy = textures[textured.texture];
            dummy.w = dummy.h = 1;
            dummy.gpu = std::make_shared<GpuTexture>();
            dummy.gpu->srv = dummy_srv;
            dummy.dirty = false;
            apply_filters({.anisotropy = 4});
            if (!draw(textured, range)) return false;
            apply_filters({.anisotropy = 4, .msaa = 4, .fxaa = true});
            if (!draw(textured, range)) return false;
            range.mesh = nullptr;
            if (!draw(state, range)) return false;
            if (!draw_present(t, {0, 0, 8, 8}, rtv.Get(), 8, 8)) return false;
            if (!convert_target_view(t, t.srv.Get(), psm::T8, 8, 8, 1, 1)) return false;
            textures.erase(textured.texture);
            targets.erase(state.frame);
            apply_filters({});
            bound_frame = nullptr;
        }
        bones_bound = nullptr;
        ctx->Flush();
        return true;
    }

    bool ensure_vertex_buffer(size_t count) {
        if (vertex_buffer && vertex_capacity >= count) return true;
        constexpr size_t limit = UINT_MAX / sizeof(GpuVertex);
        if (count > limit) return false;
        size_t cap = std::max<size_t>(count, 4096);
        cap = std::max(cap, std::min(limit, vertex_capacity * 2));
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = UINT(cap * sizeof(GpuVertex));
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        vertex_buffer.Reset();
        if (SUCCEEDED(dev->CreateBuffer(&d, nullptr, &vertex_buffer)))
            vertex_capacity = cap;
        else
            vertex_capacity = 0;
        return vertex_capacity != 0;
    }

    // The bones of the skinned vertices (stream 1), as long as the expanded list up to its last skinned range.
    bool upload_skin() {
        const size_t count = expanded_skin.size();
        if (!skin_buffer || skin_capacity < count) {
            constexpr size_t limit = UINT_MAX / sizeof(graphics::SkinVertex);
            if (count > limit) return false;
            const size_t cap = std::max({count, size_t{4096}, std::min(limit, skin_capacity * 2)});
            D3D11_BUFFER_DESC d{};
            d.ByteWidth = UINT(cap * sizeof(graphics::SkinVertex));
            d.Usage = D3D11_USAGE_DEFAULT;
            d.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            skin_buffer.Reset();
            skin_capacity = SUCCEEDED(dev->CreateBuffer(&d, nullptr, &skin_buffer)) ? cap : 0;
        }
        if (!skin_buffer) return false;
        const D3D11_BOX box{0, 0, 0, UINT(count * sizeof(graphics::SkinVertex)), 1, 1};
        ctx->UpdateSubresource(skin_buffer.Get(), 0, &box, expanded_skin.data(), 0, 0);
        return true;
    }

    // A buffer's UpdateSubresource copies the whole box: the box limits it to the vertices given.
    void upload_vertices(const GpuVertex* v, size_t count) {
        const D3D11_BOX box{0, 0, 0, UINT(count * sizeof(GpuVertex)), 1, 1};
        ctx->UpdateSubresource(vertex_buffer.Get(), 0, &box, v, 0, 0);
    }

    ComPtr<ID3D11Buffer> make_immutable_buffer(const void* data, size_t bytes, UINT bind = D3D11_BIND_VERTEX_BUFFER) {
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = UINT(bytes);
        d.Usage = D3D11_USAGE_IMMUTABLE;
        d.BindFlags = bind;
        const D3D11_SUBRESOURCE_DATA init{data, 0, 0};
        ComPtr<ID3D11Buffer> buffer;
        if (FAILED(dev->CreateBuffer(&d, &init, &buffer))) buffer.Reset();
        return buffer;
    }

    // The recorder keeps expanded triangles for CPU consumers. Recover shared vertices for the GPU so adjacent
    // triangles can reuse the vertex shader's skinning, projection and lighting. Preserve the triangle order and
    // rotate each triangle just as DrawMesh does, since D3D takes flat attributes from the leading vertex.
    void mesh_layout(const graphics::CachedMesh& m, u32 count) {
        mesh_order.clear();
        mesh_indices.clear();
        const bool indexed = m.source.size() == m.vertices.size();
        for (u32 k = 0; k < count; k += 3) {
            for (u32 i : {k + 2, k, k + 1}) {
                if (!indexed) {
                    mesh_order.push_back(i);
                    continue;
                }
                const u16 source = m.source[i];
                u16& slot = mesh_remap[source];
                // Check the inverse mapping so a previous mesh's slots need no clearing.
                if (slot >= mesh_order.size() || m.source[mesh_order[slot]] != source) {
                    slot = static_cast<u16>(mesh_order.size());
                    mesh_order.push_back(i);
                }
                mesh_indices.push_back(slot);
            }
        }
    }

    MeshBuffers* mesh_buffers_for(const std::shared_ptr<const graphics::CachedMesh>& mesh, u32 variant, bool skinned) {
        const graphics::CachedMesh& m = *mesh;
        const size_t count = m.vertices.size() / 3 * 3;
        if (!count || count > UINT_MAX / sizeof(GpuVertex)) return nullptr;
        const auto [it, fresh] = mesh_gpu.try_emplace(m.id);
        MeshBuffers& b = it->second;
        if (fresh) b.owner = mesh, b.count = static_cast<u32>(count);
        b.last_used = list_number;
        if (b.vertices[variant] && (!skinned || b.skin)) return &b;
        mesh_layout(m, b.count);
        b.vertex_count = static_cast<u32>(mesh_order.size());
        if (mesh_order.size() < count && !b.indices) {
            const size_t bytes = mesh_indices.size() * sizeof(u16);
            b.indices = make_immutable_buffer(mesh_indices.data(), bytes, D3D11_BIND_INDEX_BUFFER);
            if (!b.indices) return nullptr;
            b.bytes += bytes, mesh_bytes += bytes;
        }
        if (!b.vertices[variant]) {
            const bool has_normals = m.normals.size() == m.vertices.size() * 3;
            mesh_scratch.clear();
            for (size_t index : mesh_order) {
                GpuVertex g{m.vertices[index], 0.0f};
                if (has_normals) std::copy_n(m.normals.data() + index * 3, 3, g.normal);
                if (variant == 1) g.v.u = m.uv2[2 * index], g.v.v = m.uv2[2 * index + 1];
                mesh_scratch.push_back(g);
            }
            b.vertices[variant] = make_immutable_buffer(mesh_scratch.data(), mesh_scratch.size() * sizeof(GpuVertex));
            if (!b.vertices[variant]) return nullptr;
            b.bytes += mesh_scratch.size() * sizeof(GpuVertex), mesh_bytes += mesh_scratch.size() * sizeof(GpuVertex);
        }
        if (skinned && !b.skin) {
            skin_scratch.clear();
            for (u32 index : mesh_order) skin_scratch.push_back(m.skin[index]);
            b.skin = make_immutable_buffer(skin_scratch.data(), skin_scratch.size() * sizeof(graphics::SkinVertex));
            if (!b.skin) return nullptr;
            b.bytes += skin_scratch.size() * sizeof(graphics::SkinVertex), mesh_bytes += skin_scratch.size() * sizeof(graphics::SkinVertex);
        }
        return &b;
    }

    // Before a list: the buffers of meshes the recorder dropped (and no queued list holds) go, and when the rest pass the
    // budget so do the least recently drawn.
    void trim_mesh_buffers() {
        ++list_number;
        if (list_number % 16 == 0 || mesh_bytes > kMeshBufferLimit) {
            for (auto it = mesh_gpu.begin(); it != mesh_gpu.end();) {
                if (it->second.owner.expired()) {
                    mesh_bytes -= it->second.bytes;
                    it = mesh_gpu.erase(it);
                } else {
                    ++it;
                }
            }
        }
        if (mesh_bytes <= kMeshBufferLimit) return;
        std::vector<std::pair<u64, u64>> by_use; // (last list that drew it, id)
        by_use.reserve(mesh_gpu.size());
        for (const auto& [id, b] : mesh_gpu) by_use.emplace_back(b.last_used, id);
        std::ranges::sort(by_use);
        for (const auto& [used, id] : by_use) {
            if (mesh_bytes <= kMeshBufferLimit / 4 * 3) break;
            mesh_bytes -= mesh_gpu[id].bytes;
            mesh_gpu.erase(id);
        }
    }

    void bind_common() {
        ctx->IASetInputLayout(layout.Get());
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs_main.Get(), nullptr, 0);
        ctx->PSSetShader(ps_main.Get(), nullptr, 0);
        bound_ps = ps_main.Get();
        ID3D11Buffer* cb = cb_draw.Get();
        ctx->VSSetConstantBuffers(0, 1, &cb);
        ctx->PSSetConstantBuffers(0, 1, &cb);
        ctx->RSSetState(rasterizer.Get());
        ctx->OMSetDepthStencilState(no_depth.Get(), 0);
        ctx->OMSetBlendState(no_blend.Get(), nullptr, 0xFFFFFFFFu);
    }

    std::array<ID3D11UnorderedAccessView*, 4> bound_uavs{};

    void unbind_uavs() {
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, 0, nullptr, nullptr);
        bound_uavs = {};
    }

    // ---------------------------------------------------------------------------------------------------------
    // Resources
    // ---------------------------------------------------------------------------------------------------------

    bool make_surface(Surface& surface, u32 w, u32 h, u32 slices = 1) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w, td.Height = h;
        td.MipLevels = 1, td.ArraySize = slices;
        td.Format = DXGI_FORMAT_R32_UINT;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
        Surface fresh;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &fresh.tex)) ||
            FAILED(dev->CreateShaderResourceView(fresh.tex.Get(), nullptr, &fresh.srv)) ||
            FAILED(dev->CreateUnorderedAccessView(fresh.tex.Get(), nullptr, &fresh.uav)))
            return false;
        surface = std::move(fresh);
        return true;
    }

    static constexpr const char* kNoTargetMemory = "Not enough video memory for this internal resolution. Choose a lower one.";

    // Makes the target at least w x h of the GS's pixels, preserving each sample when it grows.
    bool allocate_target(Target& t, u32 w, u32 h) {
        if (w > 8192 || h > 8192) return false;
        w = std::max(w, 1u), h = std::max(h, 1u);
        if (t.tex && t.w >= w && t.h >= h) return true;
        Target sized = t;
        sized.w = std::max(w, t.w), sized.h = std::max(h, t.h);
        if (sized.pw() > kMaxTextureSize || sized.ph() > kMaxTextureSize) return false;
        const UINT zero[4] = {};
        const D3D11_BOX box{0, 0, 0, t.pw(), t.ph(), 1};
        if (!make_surface(sized, sized.pw(), sized.ph())) {
            report(kNoTargetMemory);
            return false;
        }
        ctx->ClearUnorderedAccessViewUint(sized.uav.Get(), zero);
        if (t.samples.tex) {
            if (!make_surface(sized.samples, sized.pw(), sized.ph(), filters.msaa)) {
                refuse_msaa();
                return allocate_target(t, w, h);
            }
            ctx->ClearUnorderedAccessViewUint(sized.samples.uav.Get(), zero);
            for (u32 n = 0; n < filters.msaa; ++n)
                ctx->CopySubresourceRegion(sized.samples.tex.Get(), n, 0, 0, 0, t.samples.tex.Get(), n, &box);
            sized.needs_resolve = true;
        } else if (t.tex) {
            ctx->CopySubresourceRegion(sized.tex.Get(), 0, 0, 0, 0, t.tex.Get(), 0, &box);
        }
        t = std::move(sized);
        ++cur.targets_made;
        return true;
    }

    // Only targets involved in multisampled drawing need the extra storage. Broadcast the previous contents
    // once so a mesh can be drawn over a background or a partially populated depth buffer.
    bool ensure_samples(Target& t) {
        if (t.samples.tex) return true;
        if (!make_surface(t.samples, t.pw(), t.ph(), filters.msaa)) return false;
        for (u32 n = 0; n < filters.msaa; ++n)
            ctx->CopySubresourceRegion(t.samples.tex.Get(), n, 0, 0, 0, t.tex.Get(), 0, nullptr);
        return true;
    }

    // No room for the samples: what is drawn from here on goes without MSAA.
    void refuse_msaa() {
        msaa_refused = true;
        report("MSAA buffer allocation failed. Lower MSAA or the internal resolution.");
        Filters without = filters;
        without.msaa = 1;
        apply_filters(without);
    }

    void dispatch(ID3D11ComputeShader* shader, UINT slot, ID3D11ShaderResourceView* input,
                  ID3D11UnorderedAccessView* output, u32 w, u32 h) {
        unbind_uavs();
        ID3D11ShaderResourceView* none[2] = {};
        ctx->PSSetShaderResources(0, 2, none);
        ctx->CSSetShader(shader, nullptr, 0);
        ctx->CSSetShaderResources(slot, 1, &input);
        ctx->CSSetUnorderedAccessViews(4, 1, &output, nullptr);
        ctx->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
        ID3D11UnorderedAccessView* no_output = nullptr;
        ctx->CSSetUnorderedAccessViews(4, 1, &no_output, nullptr);
        ctx->CSSetShaderResources(slot, 1, none);
    }

    // Reading a target as a texture, as display pixels or on the CPU needs a single word per pixel.
    // Keep the array for later draws, including draws which read their own destination.
    void resolve(Target& t) {
        if (!t.needs_resolve) return;
        if (t.depth)
            ctx->CopySubresourceRegion(t.tex.Get(), 0, 0, 0, 0, t.samples.tex.Get(), 0, nullptr);
        else
            dispatch(cs_resolve.Get(), 2, t.samples.srv.Get(), t.uav.Get(), t.pw(), t.ph());
        t.needs_resolve = false;
    }

    void apply_filters(Filters next) {
        filtered_source = nullptr;
        if (next == filters) return;
        if (next.msaa != filters.msaa) {
            for (auto& [handle, target] : targets) {
                resolve(target);
                target.samples = {};
            }
            sample_pattern = std::ranges::find(kMsaa, next.msaa) - kMsaa.begin();
        }
        if (!next.fxaa) fxaa = {};
        filters = next;
    }

    Target* use_target(Handle h, u32 min_w, u32 min_h) {
        const auto it = targets.find(h);
        if (it == targets.end()) return nullptr;
        Target& t = it->second;
        if (!t.tex) t.s = scale, t.wide = wide;
        if (!allocate_target(t, std::max(t.want_w, min_w), std::max(t.want_h, min_h))) return nullptr;
        return &t;
    }

    // A new internal resolution scale (R-SCALE) or widescreen (R-WIDE), at the start of a list: every target is made again
    // at them and its pixels resampled from the old texture's nearest (from 1 to s each GS pixel is repeated; from s to 1
    // the top left pixel of each block is kept, which is the GS's own sample). The scale is lowered until every target
    // fits D3D11's limit. Without the memory for it the targets stay as they are.
    void apply_scale(const DrawList& list) {
        const bool want_wide = asked.wide;
        u32 want = asked.scale;
        // A target can first appear or grow on any list. At 1x (also 2x in 4:3) even 8192 x 8192 fits.
        if (want > (want_wide ? 1u : 2u)) {
            u32 w = 1, h = 1;
            const auto include = [&](u64 x, u64 y) {
                if (x <= 8192 && y <= 8192) w = std::max(w, u32(x)), h = std::max(h, u32(y));
            };
            for (const auto& [handle, t] : targets) include(std::max(t.w, t.want_w), std::max(t.h, t.want_h));
            for (const Command& c : list.commands) {
                switch (c.op) {
                case Cmd::CreateTarget: include(c.a, c.b); break;
                case Cmd::SetState:
                    if (c.handle < list.states.size()) {
                        const auto& sc = list.states[c.handle].scissor;
                        include(std::clamp(sc[1], -1, 8191) + 1, std::clamp(sc[3], -1, 8191) + 1);
                    }
                    break;
                case Cmd::Clear:
                    if (c.reserved) include((c.address & 0xffff) + (c.reserved & 0xffff), (c.address >> 16) + (c.reserved >> 16));
                    break;
                case Cmd::Upload:
                    if (Kind(c.prim) == Kind::Target) include(u64(c.a) + c.c, u64(c.b) + c.d);
                    break;
                case Cmd::Present:
                    include((c.d & 0xffff) + u64(c.b), (c.d >> 16) + u64(c.c));
                    if (c.count) include((c.address & 0xffff) + u64(c.b), (c.address >> 16) + u64(c.count));
                    break;
                default: break;
                }
            }
            want = std::min({want, kMaxTextureSize / h, want_wide ? kMaxTextureSize * 3 / (4 * w) : kMaxTextureSize / w});
        }
        if (scale_refused || (want == scale && want_wide == wide)) return;
        const auto refuse = [&] {
            scale_refused = true;
            report(kNoTargetMemory);
        };
        unbind_uavs();
        bound_frame = nullptr;
        scratch_tex.Reset(), scratch_srv.Reset();
        scratch_w = scratch_h = 0;
        // Keep the previous mode usable if any allocation or readback fails.
        std::vector<std::pair<Target*, Target>> replacements;
        for (auto& [handle, t] : targets) {
            if (!t.tex) continue;
            std::vector<u32> old;
            const u32 old_w = t.pw(), old_h = t.ph();
            if (!read_physical(t, 0, 0, old_w, old_h, old)) return refuse();
            Target fresh;
            fresh.s = want, fresh.wide = want_wide;
            fresh.want_w = t.want_w, fresh.want_h = t.want_h, fresh.psm = t.psm, fresh.depth = t.depth;
            if (!allocate_target(fresh, t.w, t.h)) return refuse();
            // Fractional widescreen blocks can differ by a column. Resample inside each GS pixel so its
            // first column always comes from that same pixel, including when returning to 4:3.
            const u32 nw = fresh.pw(), nh = fresh.ph();
            std::vector<u32> columns(nw), words(size_t(nw) * nh);
            for (u32 i = 0; i < t.w; ++i) {
                const u32 src = t.px(i), dst = fresh.px(i);
                const u32 from = t.px(i + 1) - src, to = fresh.px(i + 1) - dst;
                for (u32 x = 0; x < to; ++x) columns[dst + x] = src + x * from / to;
            }
            for (u32 y = 0; y < nh; ++y) {
                const u32* row = old.data() + size_t(y) * t.s / fresh.s * old_w;
                for (u32 x = 0; x < nw; ++x) words[size_t(y) * nw + x] = row[columns[x]];
            }
            ctx->UpdateSubresource(fresh.tex.Get(), 0, nullptr, words.data(), nw * 4, 0);
            replacements.emplace_back(&t, std::move(fresh));
        }
        for (auto& [target, fresh] : replacements) *target = std::move(fresh);
        scale = want, wide = want_wide;
    }

    void evict_cache() {
        if (cache_bytes <= kCacheLimit) return;
        for (auto it = cache.begin(); it != cache.end() && cache_bytes > kCacheLimit / 2;) {
            if (it->second.use_count() == 1)
                cache_bytes -= it->second->pixels.size() * 2, it = cache.erase(it);
            else
                ++it;
        }
    }

    // A streaming texture (TextureRes::streaming) has one DEFAULT texture of its own, updated in place from the shadow it
    // keeps: no hash, no comparison with the cache, no new texture and no copy of the old texels at each change. The
    // commands run in order on the immediate context, so a draw issued before an update still samples the old texels.
    bool sync_streaming(TextureRes& t) {
        const size_t bytes = t.level_offset(t.levels);
        if (t.shadow.size() < bytes) t.shadow.resize(bytes, 0);
        const auto pitch = [&](u32 level) { return std::max(1u, std::max(t.w, 1u) >> level) * (t.indexed ? 1u : 4u); };
        if (!t.stream || t.stream->width != t.w || t.stream->height != t.h || t.stream->indexed != t.indexed ||
            t.stream_levels != t.levels) {
            auto g = std::make_shared<GpuTexture>();
            D3D11_TEXTURE2D_DESC td{};
            td.Width = std::max(t.w, 1u), td.Height = std::max(t.h, 1u);
            td.MipLevels = t.levels, td.ArraySize = 1;
            td.Format = t.indexed ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R32_UINT;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            std::array<D3D11_SUBRESOURCE_DATA, 7> sd{};
            for (u32 level = 0; level < t.levels; ++level)
                sd[level].pSysMem = t.shadow.data() + t.level_offset(level), sd[level].SysMemPitch = pitch(level);
            if (FAILED(dev->CreateTexture2D(&td, sd.data(), &g->tex)) ||
                FAILED(dev->CreateShaderResourceView(g->tex.Get(), nullptr, &g->srv)))
                return false;
            g->width = t.w, g->height = t.h, g->indexed = t.indexed;
            t.stream = std::move(g);
            t.stream_levels = t.levels;
        } else {
            for (u32 level = 0; level < t.levels; ++level)
                ctx->UpdateSubresource(t.stream->tex.Get(), level, nullptr, t.shadow.data() + t.level_offset(level),
                                       pitch(level), 0);
        }
        t.gpu = t.stream;
        t.dirty = false;
        ++cur.texture_uploads;
        return true;
    }

    // Makes the GPU texture of a texture resource current (content hash lookup first: an identical texture is shared).
    bool sync_texture(TextureRes& t) {
        if (!t.dirty && t.gpu) return true;
        t.replacement_hash.reset();
        if (t.gpu && !t.streaming && ++t.changes >= kStreamAfterChanges) t.streaming = true;
        if (t.streaming) return sync_streaming(t);
        if (t.shadow.empty()) t.shadow.assign(size_t(t.w) * t.h * (t.indexed ? 1 : 4), 0);
        u64 h = hash_bytes(t.shadow.data(), t.shadow.size());
        h = hash_bytes(&t.w, 4, h), h = hash_bytes(&t.h, 4, h), h = hash_bytes(&t.indexed, 1, h);
        const auto [begin, end] = cache.equal_range(h);
        for (auto it = begin; it != end; ++it) {
            const auto& cached = it->second;
            if (cached->width != t.w || cached->height != t.h || cached->indexed != t.indexed ||
                cached->pixels != t.shadow) continue;
            t.gpu = cached;
            std::vector<u8>().swap(t.shadow);
            t.dirty = false;
            ++cur.texture_cache_hits;
            return true;
        }
        auto g = std::make_shared<GpuTexture>();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = std::max(t.w, 1u), td.Height = std::max(t.h, 1u);
        td.MipLevels = t.levels, td.ArraySize = 1;
        td.Format = t.indexed ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R32_UINT;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        std::array<D3D11_SUBRESOURCE_DATA, 7> sd{};
        for (u32 level = 0; level < t.levels; ++level) {
            sd[level].pSysMem = t.shadow.data() + t.level_offset(level);
            sd[level].SysMemPitch = std::max(1u, td.Width >> level) * (t.indexed ? 1 : 4);
        }
        if (FAILED(dev->CreateTexture2D(&td, sd.data(), &g->tex)) ||
            FAILED(dev->CreateShaderResourceView(g->tex.Get(), nullptr, &g->srv)))
            return false;
        g->width = t.w, g->height = t.h, g->indexed = t.indexed;
        cache.emplace(h, g);
        g->pixels = std::move(t.shadow);
        cache_bytes += g->pixels.size() * 2;
        t.dirty = false;
        t.gpu = g;
        ++cur.texture_uploads;
        evict_cache();
        return true;
    }

    ID3D11ShaderResourceView* replacement_view(TextureRes& t, Handle current_palette, DrawConstants& k) {
        const auto& pack = options.replacements;
        if (!pack) return nullptr;
        const auto format = mods::texture_format(t.psm, t.w, t.h);
        if (!pack->uses(format)) return nullptr;
        if (!t.replacement_hash) {
            const auto& pixels = t.streaming ? t.shadow : t.gpu->pixels;
            t.replacement_hash = mods::texture_hash(t.psm, t.w, t.h, pixels);
        }
        u64 palette = 0;
        if (t.indexed) {
            const auto& p = palettes.at(current_palette);
            palette = mods::palette_hash(std::span(p.words).first(p.capacity()), k.cluto, t.palette4);
        }
        const auto* image = pack->find({format, *t.replacement_hash, palette});
        if (!image) return nullptr;
        auto [it, fresh] = replacements.try_emplace(image);
        if (fresh) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = image->width;
            td.Height = image->height;
            td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
            td.Format = static_cast<DXGI_FORMAT>(image->dxgi);
            td.Usage = D3D11_USAGE_IMMUTABLE;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA data{image->pixels.data(), image->pitch, 0};
            ComPtr<ID3D11Texture2D> texture;
            if (SUCCEEDED(dev->CreateTexture2D(&td, &data, &texture)))
                dev->CreateShaderResourceView(texture.Get(), nullptr, &it->second);
        }
        if (!it->second) return nullptr;
        k.flags |= flag::Replacement;
        k.tnum = image->width / t.w;
        k.tsy = image->height / t.h;
        k.max_level = 0;
        pack->draws.fetch_add(1, std::memory_order_relaxed);
        return it->second.Get();
    }

    bool sync_palette(PaletteRes& p) {
        if (!p.srv) {
            p.tex.Reset();
            D3D11_TEXTURE2D_DESC td{};
            td.Width = p.capacity(), td.Height = 1;
            td.MipLevels = td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R32_UINT;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(dev->CreateTexture2D(&td, nullptr, &p.tex)) ||
                FAILED(dev->CreateShaderResourceView(p.tex.Get(), nullptr, &p.srv)))
                return false;
            p.dirty = true;
        }
        if (p.dirty) {
            ctx->UpdateSubresource(p.tex.Get(), 0, nullptr, p.words.data(), p.capacity() * 4, 0);
            p.dirty = false;
            ++cur.palette_uploads;
        }
        return true;
    }

    // Bits of a 32-bit destination word replaced by a transfer.
    static u32 upload_mask(u32 format) {
        switch (format) {
        case psm::CT24:
        case psm::Z24: return 0x00ffffff;
        case psm::T8H: return 0xff000000;
        case psm::T4HL: return 0x0f000000;
        case psm::T4HH: return 0xf0000000;
        default: return ~0u;
        }
    }

    // Converts `src` (w x h of pixel format `format`, rows packed) into `dst` words or indexes for a texture or target
    // and writes it at (x, y). The destination format selects byte or word storage.
    static void convert_into(std::span<u8> dst, u32 dst_w, u32 dst_h, u32 dst_format, u32 x, u32 y, u32 w, u32 h,
                             u32 format, const u8* src, size_t src_size) {
        if (x >= dst_w || y >= dst_h) return;
        const bool indexed_dst = psm::indexed(dst_format);
        const u32 mask = upload_mask(format);
        const size_t texel = indexed_dst ? 1 : 4;
        for (u32 r = 0; r < std::min(h, dst_h - y); ++r) {
            u8* row = dst.data() + (size_t(y + r) * dst_w + x) * texel;
            const u32 columns = std::min(w, dst_w - x);
            if (!indexed_dst && (format == psm::CT32 || format == psm::Z32)) {
                // Whole rows: the texels the source holds are copied and the rest read as 0, as texel by texel below.
                const size_t first = size_t(r) * w * 4, want = size_t(columns) * 4;
                const size_t have = first < src_size ? std::min((src_size - first) / 4 * 4, want) : 0;
                if (have) std::memcpy(row, src + first, have);
                if (have < want) std::memset(row + have, 0, want - have);
                continue;
            }
            for (u32 c = 0; c < columns; ++c) {
                const size_t pixel = size_t(r) * w + c;
                if (indexed_dst) {
                    if (format == psm::CT32 &&
                        (dst_format == psm::T8H || dst_format == psm::T4HL || dst_format == psm::T4HH)) {
                        const u8 a = pixel < src_size / 4 ? src[pixel * 4 + 3] : 0;
                        row[c] = dst_format == psm::T8H ? a : dst_format == psm::T4HH ? a >> 4 : a & 15;
                    } else if (format == psm::T4 || format == psm::T4HL || format == psm::T4HH) {
                        const size_t at = pixel / 2;
                        const u8 b = at < src_size ? src[at] : 0;
                        row[c] = (pixel & 1) ? (b >> 4) : (b & 15);
                    } else {
                        row[c] = pixel < src_size ? src[pixel] : 0;
                    }
                } else {
                    u32 v = 0;
                    if (format == psm::CT32 || format == psm::Z32) {
                        if (pixel * 4 + 4 <= src_size) std::memcpy(&v, src + pixel * 4, 4);
                    } else if (format == psm::CT24 || format == psm::Z24) {
                        if (pixel * 3 + 3 <= src_size)
                            v = src[pixel * 3] | src[pixel * 3 + 1] << 8 | src[pixel * 3 + 2] << 16;
                    } else if (format == psm::CT16 || format == psm::CT16S || format == psm::Z16 ||
                               format == psm::Z16S) {
                        u16 s = 0;
                        if (pixel * 2 + 2 <= src_size) std::memcpy(&s, src + pixel * 2, 2);
                        v = format == psm::Z16 || format == psm::Z16S ? s : expand16(s);
                    } else if (format == psm::T8H) {
                        if (pixel < src_size) v = u32(src[pixel]) << 24;
                    } else if (format == psm::T4HL || format == psm::T4HH) {
                        if (pixel / 2 < src_size) {
                            const u32 nibble = (src[pixel / 2] >> (4 * (pixel & 1))) & 15;
                            v = nibble << (format == psm::T4HL ? 24 : 28);
                        }
                    }
                    if (mask != ~0u) {
                        u32 old;
                        std::memcpy(&old, row + c * 4, 4);
                        v |= old & ~mask;
                    }
                    std::memcpy(row + c * 4, &v, 4);
                }
            }
        }
    }

    void do_upload(const DrawList& list, const Command& c) {
        ++cur.uploads;
        if (c.c == 0 || c.d == 0) return;
        if (c.address >= list.pool.size()) throw std::runtime_error("texture upload starts outside the draw list");
        const u8* src = list.pool.data() + c.address;
        const auto end = std::upper_bound(list.upload_ends.begin(), list.upload_ends.end(), c.address);
        const size_t size = (end == list.upload_ends.end() ? list.pool.size() : std::min<size_t>(*end, list.pool.size())) - c.address;
        const Kind kind = static_cast<Kind>(c.prim);
        if (kind == Kind::Texture) {
            const auto it = textures.find(c.handle);
            if (it == textures.end())
                return report(std::format("upload to missing texture {} at command {}", c.handle, begun));
            TextureRes& t = it->second;
            const u32 level = c.count;
            if (level > 6 || !(std::max(t.w, t.h) >> level)) throw std::runtime_error("invalid texture mip level");
            const bool replace_all = t.levels == 1 && level == 0 && !c.a && !c.b && c.c >= t.w && c.d >= t.h &&
                                     (t.indexed || upload_mask(c.reserved) == ~0u);
            if (t.shadow.empty() && t.gpu && !replace_all) t.shadow = t.gpu->pixels;
            t.levels = std::max(t.levels, level + 1);
            t.shadow.resize(t.level_offset(t.levels));
            convert_into(std::span(t.shadow).subspan(t.level_offset(level)), std::max(1u, t.w >> level),
                         std::max(1u, t.h >> level), t.psm, c.a, c.b, c.c, c.d, c.reserved, src, size);
            t.dirty = true;
        } else if (kind == Kind::Palette) {
            const auto it = palettes.find(c.handle);
            if (it == palettes.end())
                return report(std::format("upload to missing palette {} at command {}", c.handle, begun));
            PaletteRes& p = it->second;
            const u32 entries = u32(std::min<u64>(u64(c.c) * c.d, p.capacity()));
            const u32 format = c.reserved & 0xFFF;
            const bool csm1 = (c.reserved & graphics::kCsm1) != 0 && entries == 256;
            for (u32 i = 0; i < entries; ++i) {
                u32 v = 0;
                if (format == psm::CT16 || format == psm::CT16S) {
                    u16 s = 0;
                    if (i * 2 + 2 <= size) std::memcpy(&s, src + i * 2, 2);
                    v = expand16(s);
                } else if (format == psm::CT24) {
                    if (i * 3 + 3 <= size) v = src[i * 3] | src[i * 3 + 1] << 8 | src[i * 3 + 2] << 16;
                } else if (i * 4 + 4 <= size) {
                    std::memcpy(&v, src + i * 4, 4);
                }
                // CSM1 swaps bits 3 and 4 of an eight-bit index within the selected bank.
                const u32 index = csm1 ? ((i & 0xE7u) | ((i & 0x08u) << 1) | ((i & 0x10u) >> 1)) : i;
                p.words[(c.a + index) & (p.capacity() - 1)] = v;
            }
            p.dirty = true;
        } else if (kind == Kind::Target) {
            if (u64(c.a) + c.c > 8192 || u64(c.b) + c.d > 8192)
                throw std::runtime_error("target upload exceeds the supported extent");
            Target* t = use_target(c.handle, c.a + c.c, c.b + c.d);
            if (!t) throw std::runtime_error(std::format("upload to missing target {} at command {}", c.handle, begun));
            if (scene_copy == c.handle) scene_copy = 0;
            std::vector<u8> words(size_t(c.c) * c.d * 4, 0);
            convert_into(words, c.c, c.d, psm::CT32, 0, 0, c.c, c.d, c.reserved, src, size);
            // A scaled target (R-SCALE, R-WIDE) takes each GS pixel's word over its whole block.
            const u32 s = t->s, x0 = t->px(c.a), pw = t->px(c.a + c.c) - x0, ph = c.d * s;
            const bool mapped = s > 1 || t->wide;
            // The GS column of each of the rectangle's columns.
            std::vector<u32> column;
            if (mapped) {
                column.resize(pw);
                for (u32 x = 0; x < pw; ++x) column[x] = std::min(t->lx(x0 + x) - c.a, c.c - 1);
            }
            std::vector<u8> scaled;
            if (mapped) {
                scaled.resize(size_t(pw) * ph * 4);
                for (u32 y = 0; y < ph; ++y)
                    for (u32 x = 0; x < pw; ++x)
                        std::memcpy(scaled.data() + (size_t(y) * pw + x) * 4, words.data() + (size_t(y / s) * c.c + column[x]) * 4, 4);
            }
            std::vector<u8>& out = mapped ? scaled : words;
            const D3D11_BOX box{x0, c.b * s, 0, x0 + pw, (c.b + c.d) * s, 1};
            const u32 mask = upload_mask(c.reserved);
            const bool ms = t->samples.tex != nullptr;
            ID3D11Texture2D* dest = ms ? t->samples.tex.Get() : t->tex.Get();
            std::vector<u32> old;
            for (u32 n = 0; n < (ms ? filters.msaa : 1u); ++n) {
                if (mask != ~0u) {
                    if (!read_surface(dest, n, box, old)) throw std::runtime_error("partial-word target upload failed");
                    // Each pixel and sample can have a different colour or alpha to preserve.
                    for (size_t k = 0; k < old.size(); ++k) {
                        u32 word;
                        std::memcpy(&word, out.data() + k * 4, 4);
                        word = (word & mask) | (old[k] & ~mask);
                        std::memcpy(out.data() + k * 4, &word, 4);
                    }
                }
                ctx->UpdateSubresource(dest, n, &box, out.data(), pw * 4, 0);
            }
            t->needs_resolve = ms;
            if (t->tex.Get() == filtered_source) filtered_source = nullptr;
        } else {
            throw std::runtime_error("unknown upload destination kind");
        }
    }

    // ---------------------------------------------------------------------------------------------------------
    // Primitive expansion: everything is drawn as a triangle list
    // ---------------------------------------------------------------------------------------------------------

    static void push3(std::vector<GpuVertex>& out, const Vertex& a, const Vertex& b, const Vertex& c) {
        const float zc = a.z == b.z && b.z == c.z ? 1.0f : 0.0f;
        out.push_back({a, zc}), out.push_back({b, zc}), out.push_back({c, zc});
    }

    static void emit_quad(std::vector<GpuVertex>& out, const Vertex& a, const Vertex& b, const Vertex& c,
                          const Vertex& d) {
        push3(out, a, b, c);
        push3(out, b, d, c);
    }

    static void emit_triangle(std::vector<GpuVertex>& out, Vertex a, Vertex b, Vertex c, bool gouraud) {
        if (!gouraud) {
            a.r = b.r = c.r, a.g = b.g = c.g, a.b = b.b = c.b, a.a = b.a = c.a;
        }
        push3(out, a, b, c);
    }

    // GS sprites step S in X and T in Y from the first corner. Starting a second
    // interpolator at the far corner would give different texels on exact boundaries.
    static void emit_sprite(std::vector<GpuVertex>& out, const Vertex& p, const Vertex& q, bool textured) {
        GpuVertex a{q, 1.0f}; // second colour, Z, fog and Q apply throughout
        a.v.x = p.x, a.v.y = p.y;
        if (textured) {
            const float largest = std::max({std::abs(p.u), std::abs(p.v), std::abs(p.w),
                                            std::abs(q.u), std::abs(q.v), std::abs(q.w)});
            // Align the masked significands to a common exponent. The setup has
            // 14 fractional bits, the slope ten more and the divider keeps two.
            const float unit = std::ldexp(1.0f, largest > 0 ? std::ilogb(largest) - 14 : 0);
            const auto fixed = [unit](float x) {
                const float masked = std::bit_cast<float>(std::bit_cast<u32>(x) & 0xffffff00u);
                return std::floor(masked / unit);
            };
            const auto step = [](float a, float b, float delta) {
                const float span = std::floor(b * 16) - std::floor(a * 16);
                return span ? float(std::trunc(double(delta) * 16384 / span)) : 0.0f;
            };
            a.v.u = fixed(p.u), a.v.v = fixed(p.v), a.v.w = fixed(q.w) * unit;
            a.zconst = unit;
            a.normal[0] = std::floor(p.x * 16), a.normal[1] = std::floor(p.y * 16);
            a.normal[2] = step(p.x, q.x, fixed(q.u) - a.v.u);
            a.normal[3] = step(p.y, q.y, fixed(q.v) - a.v.v);
        }
        GpuVertex b = a, c = a, d = a;
        b.v.x = d.v.x = q.x;
        c.v.y = d.v.y = q.y;
        out.insert(out.end(), {a, b, c, b, d, c});
    }

    // `v` is `count` vertices of a primitive type; appends triangles (and line pairs at the reference). Returns nothing:
    // the caller measured `out.size()`. With `thick` (any scale above 1, or widescreen) a line is a quad one GS pixel wide
    // across its minor axis (R-SCALE), so that it stays as thick as the GS draws it.
    static void expand(std::vector<GpuVertex>& out, Prim prim, const Vertex* v, u32 count, const GsState& s, bool thick = false) {
        switch (prim) {
        case Prim::Triangle:
            for (u32 i = 0; i + 3 <= count; i += 3) emit_triangle(out, v[i], v[i + 1], v[i + 2], s.gouraud);
            break;
        case Prim::TriangleStrip:
            for (u32 i = 0; i + 3 <= count; ++i) emit_triangle(out, v[i], v[i + 1], v[i + 2], s.gouraud);
            break;
        case Prim::TriangleFan:
            for (u32 i = 1; i + 2 <= count; ++i) emit_triangle(out, v[0], v[i], v[i + 1], s.gouraud);
            break;
        case Prim::Sprite:
            for (u32 i = 0; i + 2 <= count; i += 2) emit_sprite(out, v[i], v[i + 1], s.textured);
            break;
        case Prim::Point:
            for (u32 i = 0; i < count; ++i) {
                Vertex a = v[i], b = v[i], c = v[i], d = v[i];
                const float x = std::floor(v[i].x + 0.5f), y = std::floor(v[i].y + 0.5f);
                a.x = c.x = x, b.x = d.x = x + 1, a.y = b.y = y, c.y = d.y = y + 1;
                emit_quad(out, a, b, c, d);
            }
            break;
        case Prim::Line:
        case Prim::LineStrip: {
            const u32 step = prim == Prim::Line ? 2 : 1;
            for (u32 i = 0; i + 2 <= count; i += step) {
                const Vertex &p = v[i], &q = v[i + 1];
                Vertex first = p;
                if (!s.gouraud)
                    first.r = q.r, first.g = q.g, first.b = q.b, first.a = q.a;
                if (thick) {
                    const bool x_major = std::fabs(q.x - first.x) >= std::fabs(q.y - first.y);
                    Vertex a2 = first, b2 = q;
                    (x_major ? a2.y : a2.x) += 1.0f;
                    (x_major ? b2.y : b2.x) += 1.0f;
                    emit_quad(out, first, q, a2, b2);
                    continue;
                }
                const float flat_z = first.z == q.z ? 1.0f : 0.0f;
                out.push_back({first, flat_z});
                out.push_back({q, flat_z});
            }
            break;
        }
        }
    }

    // ---------------------------------------------------------------------------------------------------------
    // Drawing
    // ---------------------------------------------------------------------------------------------------------

    struct DrawRange {
        u32 first = 0, count = 0;
        bool lines = false;
        bool sprite = false;
        const Vertex* quad = nullptr; // four corners of a nearest-filtered 2D strip
        u8 anchor = 0;       // R-WIDE: where a 2D draw into a display buffer goes (Anchor; 0 none: anamorphic)
        bool extend = false; // stretch the outer edge of a horizontal texture strip
        float origin_x = 0;  // the point mapped onto the wide picture for a fixed-size sprite
        float zoom = 1;      // uniform enlargement of the movie quad
        const graphics::MeshTransform* mesh = nullptr; // a DrawMesh: drawn through the VU1 equivalent vertex shader
        const graphics::FillBrush* fill = nullptr;
        const graphics::LocalLights* lights = nullptr;
        const float* bones = nullptr;                  // a skinned DrawMesh: its bone matrices (12 floats a bone)
        u32 bone_count = 0;
        // Cached meshes start at zero in their own buffer, or at first in the list's transformed buffer.
        ID3D11Buffer* buffer = nullptr;
        ID3D11Buffer* skin_buffer = nullptr;
        ID3D11Buffer* index_buffer = nullptr;
        u32 vertex_count = 0;
    };
    // The expanded vertices and the draw ranges of the list being drawn, kept between lists (their capacity) like the spare lists.
    std::vector<GpuVertex> expanded;
    std::vector<DrawRange> ranges;

    // The bone matrices of a skinned draw into b2, transposed to three rows a bone (vu1_ps2all.hlsl's Bones).
    void bind_bones(const float* bones, u32 count) {
        count = std::min<u32>(count, 256);
        if (bones != bones_bound || count != bones_bound_count) {
            bone_constants[0] = float(count);
            for (u32 b = 0; b < count; ++b) {
                const float* m = bones + 12 * b; // right, up, at, pos (x y z each)
                float* r = bone_constants.data() + 4 + 12 * b;
                for (u32 j = 0; j < 3; ++j) r[4 * j] = m[j], r[4 * j + 1] = m[3 + j], r[4 * j + 2] = m[6 + j], r[4 * j + 3] = m[9 + j];
            }
            ctx->UpdateSubresource(cb_bones.Get(), 0, nullptr, bone_constants.data(), 0, 0);
            bones_bound = bones, bones_bound_count = count;
            ++cur.bone_uploads;
        }
        ID3D11Buffer* cb = cb_bones.Get();
        ctx->VSSetConstantBuffers(2, 1, &cb);
    }

    // An axis-aligned, one-texel-per-pixel strip can be translated between game ticks. Keep the texture
    // grid attached to its corners, including when the artwork is flipped or turned a quarter turn.
    static void set_pixel_grid(DrawConstants& k, const Vertex* v) {
        const float x = std::min(v[0].x, v[3].x), y = std::min(v[0].y, v[3].y);
        const float w = std::round(std::abs(v[3].x - v[0].x)), h = std::round(std::abs(v[3].y - v[0].y));
        const float q = v[0].w;
        if (w < 1 || h < 1 || !q) return;
        const Vertex* corner[4] = {};
        for (unsigned i = 0; i < 4; ++i) {
            const float dx = v[i].x - x, dy = v[i].y - y;
            // Compare at GS subpixel precision. Subtracting two translated positions can lose a low bit.
            const unsigned index = (dx > w / 2 ? 1 : 0) | (dy > h / 2 ? 2 : 0);
            if (corner[index] || v[i].w != q || std::round(dx * 16) != (index & 1 ? w * 16 : 0) ||
                std::round(dy * 16) != (index & 2 ? h * 16 : 0)) return;
            corner[index] = &v[i];
        }
        const auto& a = *corner[0];
        const auto& b = *corner[1];
        const auto& c = *corner[2];
        const auto& d = *corner[3];
        const bool straight = a.u == c.u && b.u == d.u && a.v == b.v && c.v == d.v;
        const bool turned = a.u == b.u && c.u == d.u && a.v == c.v && b.v == d.v;
        if (!straight && !turned) return;
        if (std::round(std::abs((d.u - a.u) / q) * k.texw * 16) != (turned ? h : w) * 16 ||
            std::round(std::abs((d.v - a.v) / q) * k.texh * 16) != (turned ? w : h) * 16) return;

        // Same ST precision as VSMain, before interpolation.
        const auto st = [](float f) { return std::bit_cast<float>(std::bit_cast<u32>(f) & 0xffffff00u); };
        k.grid_xy[0] = x, k.grid_xy[1] = y;
        k.grid_st[0] = st(a.u), k.grid_st[1] = st(a.v);
        k.grid_dx[0] = (st(b.u) - st(a.u)) / w, k.grid_dx[1] = (st(b.v) - st(a.v)) / w;
        k.grid_dy[0] = (st(c.u) - st(a.u)) / h, k.grid_dy[1] = (st(c.v) - st(a.v)) / h;
        k.flags |= flag::PixelGrid;
    }

    // A change in memory layout must be applied before filtering. Use a separate
    // view, so the original target (including depth) remains available to the draw.
    bool convert_target_view(const Target& t, ID3D11ShaderResourceView* src, u32 view, u32 w, u32 h,
                             u32 source_pitch, u32 view_pitch) {
        if (view_w != w || view_h != h) {
            if (!make_surface(target_view, w, h)) return false;
            view_w = w, view_h = h;
        }
        const u32 params[] = {t.psm, view, source_pitch, view_pitch, t.num(), t.den(), t.s, 0};
        ctx->UpdateSubresource(cb_target_view.Get(), 0, nullptr, params, 0, 0);
        ID3D11Buffer* cb = cb_target_view.Get();
        ctx->CSSetConstantBuffers(4, 1, &cb);
        dispatch(cs_target_view.Get(), 0, src, target_view.uav.Get(), w, h);
        return true;
    }

    // Give each draw fresh storage while earlier draws are still using their constants.
    template <class T>
    void write_constants(ID3D11Buffer* buffer, const T& constants) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            throw std::runtime_error("could not map draw constants");
        std::memcpy(mapped.pData, &constants, sizeof(T));
        ctx->Unmap(buffer, 0);
    }

    void bind_mesh(const DrawRange& range) {
        const vu1::MeshConstants constants{*range.mesh, vu1::projection(*range.mesh)};
        write_constants(cb_mesh.Get(), constants);
        if (range.lights) {
            ctx->UpdateSubresource(cb_lights.Get(), 0, nullptr, range.lights, 0, 0);
            ID3D11Buffer* lights = cb_lights.Get();
            ctx->VSSetConstantBuffers(4, 1, &lights);
        }
        ID3D11Buffer* sb = range.skin_buffer ? range.skin_buffer : skin_buffer.Get();
        const bool skinned = range.bones && range.bone_count && sb;
        ctx->IASetInputLayout(skinned ? layout_skin.Get() : layout.Get());
        if (skinned) {
            bind_bones(range.bones, range.bone_count);
            ++cur.skinned_draws;
            const UINT stride = sizeof(graphics::SkinVertex), offset = 0;
            ctx->IASetVertexBuffers(1, 1, &sb, &stride, &offset);
        }
        ID3D11VertexShader* shader = vs_mesh[mesh_shader(*range.mesh, skinned, range.fill != nullptr)].Get();
        if (range.fill) {
            ctx->UpdateSubresource(cb_fill.Get(), 0, nullptr, range.fill, 0, 0);
            ID3D11Buffer* brush_cb = cb_fill.Get();
            ctx->VSSetConstantBuffers(3, 1, &brush_cb);
        }
        ctx->VSSetShader(shader, nullptr, 0);
        ID3D11Buffer* mesh_cb = cb_mesh.Get();
        ctx->VSSetConstantBuffers(1, 1, &mesh_cb);
    }

    // The VU calculations only depend on the mesh and its constants. Run them once per distinct vertex
    // before the ordered pixel operations, keeping every triangle, texture read and target write in place.
    void transform_meshes() {
        size_t count = 0;
        for (const auto& r : ranges) count += r.vertex_count;
        if (!count || count > (1u << 20)) return; // use the direct path for unusually large lists
        if (count > transformed_capacity) {
            const UINT capacity = std::bit_ceil(static_cast<UINT>(count));
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = capacity * kTransformedStride;
            desc.BindFlags = D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_STREAM_OUTPUT;
            ComPtr<ID3D11Buffer> buffer;
            if (FAILED(dev->CreateBuffer(&desc, nullptr, &buffer))) return;
            transformed = std::move(buffer);
            transformed_capacity = capacity;
        }
        DrawConstants pre{};
        pre.pw = 0; // defer viewport conversion until the draw's destination is known
        write_constants(cb_draw.Get(), pre);
        const UINT stride = sizeof(GpuVertex), offset = 0;
        ID3D11Buffer* output = transformed.Get();
        ctx->SOSetTargets(1, &output, &offset);
        ctx->GSSetShader(stream_mesh.Get(), nullptr, 0);
        ctx->PSSetShader(nullptr, nullptr, 0);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
        u32 first = 0;
        for (auto& r : ranges) {
            if (!r.vertex_count) continue;
            ctx->IASetVertexBuffers(0, 1, &r.buffer, &stride, &offset);
            bind_mesh(r);
            ctx->Draw(r.vertex_count, 0);
            ++cur.draws;
            ++cur.state_changes;
            r.buffer = output;
            r.first = first;
            first += r.vertex_count;
        }
        ctx->SOSetTargets(0, nullptr, nullptr);
        ctx->GSSetShader(nullptr, nullptr, 0);
        bound_vertex_buffer = nullptr;
        bind_common();
    }

    // Binds what a draw with `s` needs and draws `range` of the expanded vertex buffer. False when it cannot draw.
    bool draw(const GsState& s, DrawRange range) {
        if (range.count == 0) return true;
        const auto unavailable = [&](const char* kind, Handle handle) {
            report(std::format("draw at command {} cannot use {} {}", begun, kind, handle));
            return false;
        };
        // A target made before its size was known (height 0) is as large as the scissor needs.
        const u32 min_w = u32(std::clamp(s.scissor[1], -1, 8191) + 1);
        const u32 min_h = u32(std::clamp(s.scissor[3], -1, 8191) + 1);
        Target* fbt = s.frame ? use_target(s.frame, min_w, min_h) : nullptr;
        if (s.frame && !fbt) return unavailable("frame target", s.frame);
        Target* zt = s.depth ? use_target(s.depth, fbt ? fbt->w : min_w, fbt ? fbt->h : min_h) : nullptr;
        if (s.depth && !zt) return unavailable("depth target", s.depth);
        if ((!fbt && !zt) || (fbt && fbt == zt)) return unavailable("frame/depth attachment", s.frame);
        const Target& viewport = fbt ? *fbt : *zt;

        // The texture and palette.
        const TextureInfo* texture_info = nullptr;
        TextureInfo ti;
        ID3D11ShaderResourceView* tex_srv = dummy_srv.Get();
        ID3D11ShaderResourceView* pal_srv = dummy_srv.Get();
        u32 palette_format = 0;
        const Target* texture_target = nullptr; // a render target read as a texture is sampled at its own scale
        TextureRes* resource = nullptr;
        if (s.textured && s.texture) {
            if (s.texture_is_target) {
                Target* tt = use_target(s.texture, 0, 0);
                if (tt) {
                    const bool reuse_scene = s.scene_sample && scene_copy == s.texture &&
                                             scratch_w == tt->pw() && scratch_h == tt->ph();
                    if (!reuse_scene) resolve(*tt);
                    ti.width = s.target_texture_size[0] ? s.target_texture_size[0] : tt->w;
                    ti.height = s.target_texture_size[1] ? s.target_texture_size[1] : tt->h;
                    const u32 view = s.target_texture_psm.value_or(tt->psm);
                    if (!psm::surface(tt->psm) || (!psm::surface(view) && !psm::indexed(view))) {
                        report(std::format("draw at command {} cannot view target {} in format {:#x} as {:#x}",
                                           begun, s.texture, tt->psm, view));
                        return false;
                    }
                    ti.format = psm::class_of(view);
                    ti.indexed = psm::indexed(view);
                    ti.palette4 = view == psm::T4 || view == psm::T4HL || view == psm::T4HH;
                    const bool plain_index = view == psm::T4 || view == psm::T8;
                    const bool high = ti.indexed && !plain_index;
                    ti.index_shift = high ? (view == psm::T4HH ? 28u : 24u) : 0u;
                    // CT24 and high-byte indices have the same word addresses as CT32.
                    const u32 layout = high ? psm::CT32 : view;
                    const u32 pitch = (std::max(1u, tt->want_w ? tt->want_w : tt->w) + 63) / 64;
                    const u32 requested = s.target_texture_pitch ? s.target_texture_pitch : plain_index ? ti.width : pitch * 64;
                    const u32 pages = plain_index ? (requested + 127) / 128 : (requested + 63) / 64;
                    const bool convert = plain_index || (layout & ~1u) != (tt->psm & ~1u) || pitch != pages;
                    ti.packed16 = (tt->depth || convert) && ti.format == 2;
                    texture_info = &ti;
                    tex_srv = tt->srv.Get();
                    texture_target = tt;
                    if (s.scene_sample || (!convert && (tt == fbt || tt == zt) && !tt->samples.tex)) {
                        // Overlapping distortion masks must all see the same undistorted RGB.
                        // Keep one resolved copy even when MSAA has a separate colour surface.
                        if (!reuse_scene) {
                            if (!copy_to_scratch(*tt)) return unavailable("copy of target", s.texture);
                            scene_copy = s.scene_sample ? s.texture : 0;
                        }
                        tex_srv = scratch_srv.Get();
                    }
                    if (convert) {
                        if (!convert_target_view(*tt, tex_srv, layout, ti.width, ti.height, pitch, pages))
                            return unavailable("view of target", s.texture);
                        tex_srv = target_view.srv.Get();
                        texture_target = nullptr; // the converted view is at GS resolution
                    }
                }
            } else if (const auto it = textures.find(s.texture); it != textures.end()) {
                TextureRes& t = it->second;
                if (!sync_texture(t)) return unavailable("texture", s.texture);
                resource = &t;
                ti.width = t.w, ti.height = t.h, ti.format = psm::class_of(t.psm), ti.indexed = t.indexed,
                ti.palette4 = t.palette4;
                ti.packed16 = t.psm == psm::Z16 || t.psm == psm::Z16S;
                ti.levels = t.levels;
                texture_info = &ti;
                tex_srv = t.gpu->srv.Get();
            }
        }
        if (ti.indexed) {
            const auto pit = palettes.find(s.palette);
            if (pit == palettes.end() || !sync_palette(pit->second)) return unavailable("palette", s.palette);
            pal_srv = pit->second.srv.Get();
            palette_format = psm::class_of(pit->second.psm);
        }

        if (s.textured && !texture_info) return unavailable(s.texture_is_target ? "target texture" : "texture", s.texture);
        DrawConstants k = make_constants(s, texture_info, palette_format, viewport.w, viewport.h, fbt ? fbt->psm : psm::CT32,
                                               zt ? zt->psm : psm::Z32, zt != nullptr);
        auto* replacement = resource && options.replacements ? replacement_view(*resource, s.palette, k) : nullptr;
        if (range.mesh && !s.gouraud) k.flags |= flag::FlatMesh;
        if (range.mesh && resource && s.bilinear && !replacement) k.anisotropy = filters.anisotropy;
        // Once either attachment holds multiple samples, even a single-coverage sprite must test, blend and
        // mask against each one. Pure 2D targets stay on the original path.
        const bool ms = filters.msaa > 1 && (range.mesh || (fbt && fbt->samples.tex) || (zt && zt->samples.tex));
        if (ms) {
            k.samples = filters.msaa;
            if ((fbt && !ensure_samples(*fbt)) || (zt && !ensure_samples(*zt))) {
                refuse_msaa();
                return draw(s, range); // from the start: which copy of a target the texture reads depends on its samples
            }
        }
        // The enhancements' mapping (R-SCALE, R-WIDE); every target is at the renderer's scale and widescreen (apply_scale).
        // In widescreen a 2D element in a display buffer (anchor_elements) that is not a screen effect keeps the GS's
        // proportions, s pixels across for each GS pixel, flush with the picture's left edge, in the middle or flush with
        // its right edge. Extend centred flat fills and texture strips, leaving offscreen corners of side art
        // alone so clipping preserves the slope of diagonals.
        const u32 sc = viewport.s;
        const bool mapped = sc > 1 || viewport.wide;
        const u8 anchor = viewport.wide && fbt ? range.anchor : u8(kNoAnchor);
        const bool in_43 = anchor == kLeft || anchor == kMiddle || anchor == kRight;
        const bool edges = in_43 && (range.extend || (anchor == kMiddle && (!s.textured || !s.texture)));
        const u32 spare = in_43 ? viewport.px(display_w) - display_w * sc : 0; // the picture's columns beyond the 4:3 area
        const u32 area_x0 = anchor == kRight ? spare : anchor == kMiddle ? spare / 2 : 0;
        k.sx = in_43 ? float(sc) : float(viewport.num()) / float(viewport.den());
        k.sy = float(sc);
        k.ox = float(area_x0);
        if (anchor == wide::kPosition) {
            // Only the origin moves across the wide picture. Sprite and gauge offsets stay in GS pixels.
            k.ox = std::round(range.origin_x * (k.sx - k.sy));
            k.sx = k.sy;
        } else if (anchor == wide::kMovie || anchor == wide::kCover) {
            k.sx = k.sy = anchor == wide::kCover ? float(viewport.px(display_w)) / display_w : range.zoom * sc;
            k.ox = (viewport.px(display_w) - display_w * k.sx) * 0.5f;
            k.oy = (display_h * sc - display_h * k.sy) * 0.5f;
        }
        if (range.sprite) k.flags |= flag::Sprite;
        if (range.quad && !replacement && k.sx == sc && k.sy == sc) set_pixel_grid(k, range.quad);
        if (edges) k.edges = 1, k.edge_lo = 0.0f, k.edge_hi = float(display_w);
        k.pw = viewport.pw(), k.ph = viewport.ph();
        if (texture_target) k.tnum = texture_target->num(), k.tden = texture_target->den(), k.tsy = texture_target->s;
        write_constants(cb_draw.Get(), k);
        ID3D11PixelShader* ps = mapped || replacement ? ps_main_scaled.Get() : ps_main.Get();
        if (ms) {
            // Mesh UVs for ordinary textures do not depend on the destination size.
            const bool scaled_fetch = replacement || (mapped && (texture_target || !range.mesh));
            ps = scaled_fetch ? ps_msaa_scaled.Get() : ps_msaa.Get();
        } else if (k.anisotropy > 1) {
            ps = ps_anisotropic.Get();
        }
        if (ps != bound_ps) {
            ctx->PSSetShader(ps, nullptr, 0);
            bound_ps = ps;
        }
        ++cur.state_changes;

        std::array<ID3D11UnorderedAccessView*, 4> uavs{};
        if (ms) {
            uavs[2] = fbt ? fbt->samples.uav.Get() : nullptr;
            uavs[3] = zt ? zt->samples.uav.Get() : nullptr;
        } else {
            uavs[0] = fbt ? fbt->uav.Get() : nullptr;
            uavs[1] = zt ? zt->uav.Get() : null_z_uav.Get();
        }
        // A material change usually keeps both outputs. Only break a possible read/write alias on a target switch.
        if (bound_uavs != uavs) {
            ID3D11ShaderResourceView* none[2] = {};
            ctx->PSSetShaderResources(0, 2, none);
            ctx->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, filters.msaa > 1 ? 4 : 2, uavs.data(), nullptr);
            bound_uavs = uavs;
        }
        ID3D11ShaderResourceView* srvs[2] = {tex_srv, pal_srv};
        ctx->PSSetShaderResources(0, 2, srvs);
        if (options.replacements) ctx->PSSetShaderResources(3, 1, &replacement);
        if (bound_frame != fbt) ++cur.target_switches;
        bound_frame = fbt;

        const D3D11_VIEWPORT vp{0, 0, float(viewport.pw()), float(viewport.ph()), 0, 1};
        ctx->RSSetViewports(1, &vp);
        const s32 x0 = std::clamp(s.scissor[0], 0, s32(viewport.w));
        const s32 y0 = std::clamp(s.scissor[2], 0, s32(viewport.h));
        const s32 x1 = s.scissor[1] < 0 ? s32(viewport.w) : s32(std::min(min_w, viewport.w));
        const s32 y1 = s.scissor[3] < 0 ? s32(viewport.h) : s32(std::min(min_h, viewport.h));
        if (x1 <= x0 || y1 <= y0) return true;
        if (fbt) {
            fbt->needs_resolve = ms;
            if (fbt->tex.Get() == filtered_source) filtered_source = nullptr;
        }
        if (zt && !s.depth_mask) zt->needs_resolve = ms;
        const auto column = [&](s32 x) {
            if (edges && x <= 0) return 0;
            if (edges && x >= s32(display_w)) return s32(viewport.pw());
            return in_43 ? x * s32(sc) + s32(area_x0) : s32(viewport.px(u32(x)));
        };
        const D3D11_RECT rect{column(x0), y0 * s32(sc), std::min(column(x1), s32(viewport.pw())), y1 * s32(sc)};
        ctx->RSSetScissorRects(1, &rect);
        const bool projected = range.vertex_count && range.buffer == transformed.Get();
        if (ID3D11Buffer* vb = range.buffer ? range.buffer : vertex_buffer.Get(); vb != bound_vertex_buffer) {
            const UINT stride = projected ? kTransformedStride : sizeof(GpuVertex), offset = 0;
            ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
            bound_vertex_buffer = vb;
        }
        if (range.mesh) {
            if (projected) {
                ctx->IASetInputLayout(projected_layout.Get());
                ctx->VSSetShader(vs_project.Get(), nullptr, 0);
            } else {
                bind_mesh(range);
            }
            ctx->RSSetState(mesh_rasterizers[sample_pattern].at(static_cast<size_t>(s.mesh_cull)).Get());
            if (range.index_buffer) {
                ctx->IASetIndexBuffer(range.index_buffer, DXGI_FORMAT_R16_UINT, 0);
                ctx->DrawIndexed(range.count, 0, static_cast<INT>(range.first));
            } else {
                ctx->Draw(range.count, range.first);
            }
            ctx->VSSetShader(vs_main.Get(), nullptr, 0);
            ctx->RSSetState(rasterizer.Get());
            ctx->IASetInputLayout(layout.Get());
            ++cur.mesh_draws;
        } else {
            if (range.lines) ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
            ctx->Draw(range.count, range.first);
            if (range.lines) ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        }
        ++cur.draws;
        return true;
    }

    Target* bound_frame = nullptr;

    // Some menus draw a sidebar as an unlit mesh behind the 2D controls. Keep a narrow vertical rectangle at
    // the corner at the same scale as the controls, including while it grows to full height.
    u8 panel_anchor(const DrawList& list, const Command& c, const DrawRange& r, const GsState& s) const {
        if (r.count != 6 || r.bones || r.fill || s.textured || !s.depth_mask || s.fog || r.mesh->lit != 0 ||
            !displays.contains(s.frame)) return kNoAnchor;
        const auto& t = *r.mesh;
        const auto& m = t.model_view;
        const Vertex* vertices = c.op == Cmd::DrawCached ? list.cached[c.a]->vertices.data() : list.vertices.data() + c.a;
        // The projected corners must use just two columns and two rows, to the nearest display pixel.
        float x0 = 0, x1 = 0, y0 = 0, y1 = 0;
        for (u32 i = 0; i < r.count; ++i) {
            const Vertex& v = vertices[i];
            const auto coord = [&](unsigned j) { return v.x * m[j] + v.y * m[j + 4] + v.z * m[j + 8] + m[j + 12]; };
            const float w = t.projection == 2.0f ? 1.0f : coord(2);
            if (w <= 0) return kNoAnchor;
            const float x = std::round(coord(0) * t.raster_w / w), y = std::round(coord(1) * t.raster_h / w);
            if (!i) x0 = x1 = x, y0 = y1 = y;
            if ((x0 != x1 && x != x0 && x != x1) || (y0 != y1 && y != y0 && y != y1)) return kNoAnchor;
            x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
        }
        if (y1 <= 0 || y0 >= float(display_h) || (y0 > 0 && y1 < float(display_h))) return kNoAnchor;
        const float width = x1 - x0;
        if (width <= 0 || width > float(display_w) / 4 || width >= y1 - y0) return kNoAnchor;
        if (x0 == 0) return kLeft;
        if (x1 == float(display_w)) return kRight;
        return kNoAnchor;
    }

    // Screen effects can span lists and a change of aspect ratio. Track copies in command order, including
    // when the current picture is 4:3, and forget them when a different image takes over the handle.
    static bool reads_screen(const GsState& s, const std::set<Handle>& shown, const std::set<Handle>& copies) {
        return s.texture_is_target && s.textured && s.texture && (shown.contains(s.texture) || copies.contains(s.texture));
    }

    bool replaces_image(const Command& c) const {
        if (c.op == Cmd::Clear) {
            if (!(c.b & 1)) return false;
            if (!c.reserved) return true;
            if (c.address) return false;
        } else if (c.op != Cmd::Upload || Kind(c.prim) != Kind::Target || c.a || c.b || upload_mask(c.reserved) != ~0u) {
            return false;
        }
        const auto it = targets.find(c.handle);
        if (it == targets.end()) return false;
        const auto& t = it->second;
        const u32 w = c.op == Cmd::Clear ? c.reserved & 0xffff : c.c;
        const u32 h = c.op == Cmd::Clear ? c.reserved >> 16 : c.d;
        return w && h && w >= std::max(t.w, t.want_w) && h >= std::max(t.h, t.want_h);
    }

    // Place one run when its first draw or sidebar reaches the display. Earlier commands have resolved the
    // display size and the images each handle refers to, including targets made or reused within this list.
    std::vector<wide::Draw> element_run;
    std::vector<size_t> element_commands;

    void anchor_elements(const DrawList& list, size_t first, u32 state_index, bool sidebar = false) {
        const Handle frame = list.states[state_index].frame;
        element_run.clear();
        element_commands.clear();
        for (size_t i = first; i < list.commands.size(); ++i) {
            const Command& c = list.commands[i];
            if (c.op == Cmd::SetState) {
                state_index = c.handle;
                continue;
            }
            if (c.op != Cmd::Draw) {
                if (c.op == Cmd::Upload) {
                    if (screen_copies.contains(c.handle) && replaces_image(c)) break;
                    continue;
                }
                if (c.op == Cmd::Program || c.op == Cmd::Wait || c.op == Cmd::Readback || c.op == Cmd::CreateTexture ||
                    c.op == Cmd::CreatePalette || c.op == Cmd::Opaque ||
                    (c.op == Cmd::Destroy && Kind(c.prim) != Kind::Target))
                    continue;
                break;
            }
            const DrawRange& r = ranges[i];
            if (state_index >= list.states.size() || !r.count) continue;
            const GsState& s = list.states[state_index];
            if (s.frame != frame) break;
            wide::Draw d;
            d.texture = s.textured ? s.texture : 0;
            switch (graphics::DrawSpace(c.b)) {
            case graphics::DrawSpace::Layout: break;
            case graphics::DrawSpace::Controls: d.controls = true; break;
            case graphics::DrawSpace::Left: d.anchor = wide::kLeft; break;
            case graphics::DrawSpace::Centered: d.anchor = wide::kMiddle; break;
            case graphics::DrawSpace::Right: d.anchor = wide::kRight; break;
            case graphics::DrawSpace::Backdrop: d.anchor = wide::kCover; break;
            case graphics::DrawSpace::Movie: d.anchor = wide::kMovie; break;
            case graphics::DrawSpace::Projected:
                d.anchor = wide::kPosition;
                d.origin_x = std::bit_cast<float>(c.c);
                break;
            }
            // With this blend, zero source alpha leaves RGB unchanged. Only MODULATE or vertex-only
            // alpha guarantees that a textured sprite with zero vertex alpha is hidden.
            const bool source_alpha = s.blend && !s.alpha_blend_per_pixel && s.blend_c == 0 && s.blend_d == 1;
            // Hidden menu controls can have depth writes enabled but fail the alpha test without
            // writing depth. Outside a menu, transparent tiles still define the extent of a map.
            const bool hidden_control = d.controls && s.alpha_test && s.alpha_fail != 2 &&
                                        !model::compare(s.alpha_method, 0, s.alpha_ref);
            d.transparent = source_alpha && (s.depth_mask || hidden_control) && (!d.texture || !s.tcc || s.function == 0);
            d.alpha_only = (s.frame_mask & 0x00ffffffu) == 0x00ffffffu && s.frame_mask != ~0u && s.depth_mask;
            // A bar can have its depth mask between the frame and fill. Keep all three in the same run.
            d.depth_only = source_alpha && !d.texture && s.depth && s.depth_test && !s.depth_mask;
            d.x0 = d.y0 = std::numeric_limits<float>::max(), d.x1 = d.y1 = std::numeric_limits<float>::lowest();
            for (u32 k = r.first; k < r.first + r.count; ++k) {
                const Vertex& v = expanded[k].v;
                d.depth_only &= v.a == 0.0f;
                d.transparent &= v.a == 0.0f;
                d.x0 = std::min(d.x0, v.x), d.x1 = std::max(d.x1, v.x), d.y0 = std::min(d.y0, v.y), d.y1 = std::max(d.y1, v.y);
            }
            d.reads_screen = reads_screen(s, displays, screen_copies);
            const Vertex& first_vertex = expanded[r.first].v;
            if (s.depth_mask && s.depth_method == 1) {
                d.owner = c.address;
                d.background = first_vertex.z == 0 && !d.screen_layer();
            }
            if (s.depth && s.depth_test && s.depth_method >= 2 && s.depth_mask) d.plane = std::round(first_vertex.z);
            d.wipe = !d.texture && s.depth && s.depth_test && s.depth_method == 1 && !s.depth_mask;
            d.grid = c.prim == u8(Prim::Triangle) && r.count > 6;
            // Bars, lines and their shadows use a repeated texel column. Check the span in texels, since
            // the game uses both equal U coordinates and the two boundaries of the same column.
            if (d.texture && !d.screen_layer() && d.x1 - d.x0 >= display_w / 2 && (d.x0 <= 0 || d.x1 >= display_w)) {
                // Use the submitted endpoints. Expanded sprites carry texture steps in place of the far UV.
                const Vertex* v = list.vertices.data() + c.a;
                if (const auto it = textures.find(d.texture); it != textures.end() && v->w != 0) {
                    float lo = v->u, hi = lo;
                    bool constant_q = true;
                    for (u32 k = 1; k < c.count; ++k) {
                        constant_q &= v[k].w == v->w;
                        lo = std::min(lo, v[k].u), hi = std::max(hi, v[k].u);
                    }
                    d.strip = constant_q && std::round((hi - lo) * it->second.w * 16 / std::abs(v->w)) <= 16;
                }
            }
            element_run.push_back(d);
            element_commands.push_back(i);
        }
        wide::place_run(element_run, float(display_w), float(display_h), sidebar);
        for (size_t i = 0; i < element_run.size(); ++i) {
            DrawRange& r = ranges[element_commands[i]];
            const wide::Draw& d = element_run[i];
            r.anchor = d.anchor;
            r.extend = d.strip;
            r.origin_x = d.origin_x;
            if (r.anchor == wide::kMovie && d.x1 > d.x0 && d.y1 > d.y0) {
                // Fit the movie manager's centred quad, excluding its letterbox, without changing its aspect.
                r.zoom = std::min(display_w * (4.0f / 3.0f) / (d.x1 - d.x0), display_h / (d.y1 - d.y0));
            }
        }
    }

    bool copy_to_scratch(Target& t) {
        if (!scratch_srv || scratch_w != t.pw() || scratch_h != t.ph()) {
            scratch_w = t.pw(), scratch_h = t.ph();
            D3D11_TEXTURE2D_DESC td{};
            td.Width = scratch_w, td.Height = scratch_h;
            td.MipLevels = td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R32_UINT;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            scratch_tex.Reset(), scratch_srv.Reset();
            if (FAILED(dev->CreateTexture2D(&td, nullptr, &scratch_tex)) ||
                FAILED(dev->CreateShaderResourceView(scratch_tex.Get(), nullptr, &scratch_srv)))
                return false;
        }
        const D3D11_BOX box{0, 0, 0, t.pw(), t.ph(), 1};
        ctx->CopySubresourceRegion(scratch_tex.Get(), 0, 0, 0, 0, t.tex.Get(), 0, &box);
        return true;
    }

    // ---------------------------------------------------------------------------------------------------------
    // The presentation pass
    // ---------------------------------------------------------------------------------------------------------

    ComPtr<ID3D11Texture2D> staging;
    u32 staging_w = 0, staging_h = 0;
    DXGI_FORMAT staging_format = DXGI_FORMAT_UNKNOWN;

    bool ensure_staging(u32 w, u32 h, DXGI_FORMAT format) {
        if (staging && staging_w >= w && staging_h >= h && staging_format == format) return true;
        staging_w = w, staging_h = h;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = staging_w, td.Height = staging_h;
        td.MipLevels = td.ArraySize = 1;
        td.Format = format;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        staging.Reset();
        staging_format = format;
        return SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &staging));
    }

    // The words of a rectangle of the target's texture (in its own pixels: scale x scale for each of the GS's).
    bool read_physical(Target& t, u32 x, u32 y, u32 w, u32 h, std::vector<u32>& words) {
        if (!w || !h || x >= t.pw() || y >= t.ph() || w > t.pw() - x || h > t.ph() - y) return false;
        resolve(t);
        return read_surface(t.tex.Get(), 0, {x, y, 0, x + w, y + h, 1}, words);
    }

    bool read_surface(ID3D11Texture2D* tex, u32 slice, const D3D11_BOX& box, std::vector<u32>& words) {
        const u32 w = box.right - box.left, h = box.bottom - box.top;
        if (!ensure_staging(w, h, DXGI_FORMAT_R32_UINT)) return false;
        words.resize(size_t(w) * h);
        ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, tex, slice, &box);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return check_device(), false;
        for (u32 r = 0; r < h; ++r)
            std::memcpy(words.data() + size_t(r) * w, static_cast<const u8*>(m.pData) + size_t(r) * m.RowPitch, w * 4);
        ctx->Unmap(staging.Get(), 0);
        return true;
    }

    // The words of a rectangle of the GS's pixels: at a scale above 1 or in widescreen, the top left pixel of each block
    // (its sample point is the GS pixel's, R-SCALE).
    bool read_words(Target& t, u32 x, u32 y, u32 w, u32 h, std::vector<u32>& words) {
        if (!w || !h || x >= t.w || y >= t.h || w > t.w - x || h > t.h - y) return false;
        if (t.s == 1 && !t.wide) return read_physical(t, x, y, w, h, words);
        std::vector<u32> block;
        const u32 s = t.s, x0 = t.px(x);
        const u32 pitch = t.px(x + w - 1) - x0 + 1;
        if (!read_physical(t, x0, y * s, pitch, (h - 1) * s + 1, block)) return false;
        words.resize(size_t(w) * h);
        for (u32 r = 0; r < h; ++r)
            for (u32 c = 0; c < w; ++c) words[size_t(r) * w + c] = block[size_t(r) * s * pitch + (t.px(x + c) - x0)];
        return true;
    }

    struct PresentConstants {
        std::array<u32, 4> source;
        float output[4];
        std::array<u32, 4> mix;
    };

    // The window, screenshots and fingerprints all use the same filtered display area. Keep FXAA out of
    // the game's own render targets so feedback effects never read the post-processed picture.
    ID3D11ShaderResourceView* display_source(Target& t, const Presented& p, u32 out_w, u32 out_h, bool native = false) {
        resolve(t);
        PresentConstants pc{{t.px(p.x), p.y * t.s, t.px(p.x + p.w) - t.px(p.x), p.h * t.s},
                            {float(out_w), float(out_h), float(t.pw()), float(t.ph())},
                            {t.px(p.x2), p.y2 * t.s, native ? 0 : p.h2 * t.s, p.mix}};
        ctx->UpdateSubresource(cb_present.Get(), 0, nullptr, &pc, 0, 0);
        if (native || !filters.fxaa) return t.srv.Get();
        if (filtered_source != t.tex.Get() || filtered_rect != pc.source || filtered_mix != pc.mix) {
            if (!fxaa.tex || fxaa_w != t.pw() || fxaa_h != t.ph()) {
                if (!make_surface(fxaa, t.pw(), t.ph())) throw std::runtime_error("FXAA buffer allocation failed");
                fxaa_w = t.pw(), fxaa_h = t.ph();
            }
            ID3D11Buffer* cb = cb_present.Get();
            ctx->CSSetConstantBuffers(1, 1, &cb);
            dispatch(cs_fxaa.Get(), 0, t.srv.Get(), fxaa.uav.Get(), pc.source[2], pc.source[3]);
            filtered_source = t.tex.Get();
            filtered_rect = pc.source;
            filtered_mix = pc.mix;
        }
        if (pc.mix[2]) { // FXAA has already combined the two reads.
            pc.mix[2] = 0;
            ctx->UpdateSubresource(cb_present.Get(), 0, nullptr, &pc, 0, 0);
        }
        return fxaa.srv.Get();
    }

    // Draws the display area (x, y, w, h, in the GS's pixels) of a target, stretched to out_w x out_h, into a render
    // target view (the presentation pass). A scaled target's area is the scaled pixels. Render thread only.
    bool draw_present(Target& t, const Presented& p, ID3D11RenderTargetView* rtv, u32 out_w, u32 out_h, bool native = false) {
        if (!rtv) return false;
        bind_common();
        ID3D11ShaderResourceView* srv = display_source(t, p, out_w, out_h, native);
        unbind_uavs();
        ID3D11ShaderResourceView* none[2] = {nullptr, nullptr};
        ctx->PSSetShaderResources(0, 2, none);
        ID3D11RenderTargetView* rtvs[1] = {rtv};
        ctx->OMSetRenderTargets(1, rtvs, nullptr);
        const D3D11_VIEWPORT vp{0, 0, float(out_w), float(out_h), 0, 1};
        ctx->RSSetViewports(1, &vp);
        const D3D11_RECT rect{0, 0, LONG(out_w), LONG(out_h)};
        ctx->RSSetScissorRects(1, &rect);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs_full.Get(), nullptr, 0);
        ctx->PSSetShader(ps_present.Get(), nullptr, 0);
        ID3D11Buffer* cbp = cb_present.Get();
        ctx->PSSetConstantBuffers(1, 1, &cbp);
        ctx->PSSetShaderResources(0, 1, &srv);
        ctx->Draw(3, 0);
        ctx->PSSetShaderResources(0, 2, none);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        bind_common();
        return true;
    }

    bool stage_present(Target& t, Presented p, u32 out_w, u32 out_h, bool native) {
        if (p.x >= t.w || p.y >= t.h || out_w == 0 || out_h == 0) return false;
        p.w = std::min(p.w, t.w - p.x), p.h = std::min(p.h, t.h - p.y);
        if (p.w == 0 || p.h == 0) return false;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = out_w, td.Height = out_h;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> out;
        ComPtr<ID3D11RenderTargetView> rtv;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &out)) ||
            FAILED(dev->CreateRenderTargetView(out.Get(), nullptr, &rtv)))
            return false;
        if (!draw_present(t, p, rtv.Get(), out_w, out_h, native)) return false;
        if (!ensure_staging(out_w, out_h, DXGI_FORMAT_R8G8B8A8_UNORM)) return false;
        const D3D11_BOX box{0, 0, 0, out_w, out_h, 1};
        ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, out.Get(), 0, &box);
        return true;
    }

    bool present_pass(Target& t, Presented p, u32 out_w, u32 out_h, std::vector<u8>& rgba, bool native = false) {
        if (!stage_present(t, p, out_w, out_h, native)) return false;
        rgba.resize(size_t(out_w) * out_h * 4);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return check_device(), false;
        for (u32 r = 0; r < out_h; ++r)
            std::memcpy(rgba.data() + size_t(r) * out_w * 4, static_cast<const u8*>(m.pData) + size_t(r) * m.RowPitch,
                        out_w * 4);
        ctx->Unmap(staging.Get(), 0);
        return true;
    }

    // The 4:3 size a display area is presented at: the width stays, the height is 3/4 of it. A scaled target's area is
    // its width times the scale (R-SCALE); in widescreen it is 4 / 3 as wide again and shown at 16:9 (R-WIDE).
    static void presentation_size(u32 w, u32 h, u32& out_w, u32& out_h) {
        out_w = w;
        out_h = std::max<u32>((w * 3 + 2) / 4, 1);
        (void)h;
    }
    static void presentation_size(const Target& t, u32 w, u32 h, u32& out_w, u32& out_h) {
        if (!t.wide) return presentation_size(w * t.s, h * t.s, out_w, out_h);
        out_w = t.px(w);
        out_h = std::max<u32>((out_w * 9 + 8) / 16, 1);
    }
    // The size of the `_native.png` screenshot: the display area at 1x, no stretch (16:9's width in widescreen).
    static void native_size(const Target& t, u32 w, u32 h, u32& out_w, u32& out_h) {
        out_w = t.wide ? (w * 4 + 2) / 3 : w;
        out_h = h;
    }

    // Copy the same pixels as a screenshot at the requested present. Mapping immediately would drain every
    // outstanding frame on the GPU and hold up unrelated lists. Keep at most three readbacks in flight.
    struct PendingHash {
        ComPtr<ID3D11Texture2D> pixels;
        u32 width, height;
        size_t result;
    };
    std::deque<PendingHash> pending_hashes;

    void hash_presented(u64 frame, const Presented& p) {
        image_hash_list.emplace_back(frame, "unavailable");
        const auto it = targets.find(p.target);
        if (p.valid && it != targets.end() && it->second.tex) {
            u32 ow, oh;
            presentation_size(it->second, p.w, p.h, ow, oh);
            if (pending_hashes.size() == 3) finish_hash(true);
            if (stage_present(it->second, p, ow, oh, false))
                pending_hashes.push_back({std::move(staging), ow, oh, image_hash_list.size() - 1});
        }
    }

    void finish_hash(bool block) {
        const PendingHash& h = pending_hashes.front();
        D3D11_MAPPED_SUBRESOURCE m{};
        const HRESULT hr = ctx->Map(h.pixels.Get(), 0, D3D11_MAP_READ, block ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (!block && hr == DXGI_ERROR_WAS_STILL_DRAWING) return;
        if (SUCCEEDED(hr)) {
            Sha256 hash;
            for (u32 y = 0; y < h.height; ++y)
                hash.update({static_cast<const u8*>(m.pData) + size_t(y) * m.RowPitch, h.width * 4});
            ctx->Unmap(h.pixels.Get(), 0);
            image_hash_list[h.result].second = hex(hash.finish());
        } else {
            check_device();
            report("could not read the displayed image for its fingerprint");
        }
        pending_hashes.pop_front();
    }

    void take_screenshot(u64 frame, const Presented& p) {
        ScreenshotRecord rec;
        rec.frame = frame;
        const auto it = targets.find(p.target);
        if (!p.valid || it == targets.end() || !it->second.tex) {
            rec.error = "invalid presentation target or display area";
            shots.push_back(rec);
            return;
        }
        u32 ow, oh;
        presentation_size(it->second, p.w, p.h, ow, oh);
        std::vector<u8> rgba;
        if (!present_pass(it->second, p, ow, oh, rgba)) {
            rec.error = "the presentation pass failed";
            shots.push_back(rec);
            return;
        }
        rec.path = options.screenshot_dir / std::format("frame_{:06d}.png", frame);
        rec.width = ow, rec.height = oh;
        rec.ok = write_png(rec.path, ow, oh, rgba.data(), rec.error);
        // The native image too: the display area at 1x, no stretch (a scaled target's averaged down to it).
        std::vector<u8> native;
        u32 nw, nh;
        native_size(it->second, p.w, p.h, nw, nh);
        if (present_pass(it->second, p, nw, nh, native, true)) {
            std::string why;
            if (!write_png(options.screenshot_dir / std::format("frame_{:06d}_native.png", frame),
                           nw, nh, native.data(), why)) {
                rec.ok = false;
                rec.error = why;
            }
        } else {
            rec.ok = false;
            rec.error = "native screenshot readback failed";
        }
        shots.push_back(std::move(rec));
    }

    // ---------------------------------------------------------------------------------------------------------
    // Executing a list
    // ---------------------------------------------------------------------------------------------------------

    void start_timing(Timing& t) {
        D3D11_QUERY_DESC q{};
        q.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
        dev->CreateQuery(&q, &t.disjoint);
        q.Query = D3D11_QUERY_TIMESTAMP;
        dev->CreateQuery(&q, &t.begin);
        dev->CreateQuery(&q, &t.end);
        if (t.disjoint && t.begin && t.end) {
            ctx->Begin(t.disjoint.Get());
            ctx->End(t.begin.Get());
            t.active = true;
        }
    }

    void finish_timing(Timing& t) {
        if (t.active) {
            t.active = false;
            ctx->End(t.end.Get());
            ctx->End(t.disjoint.Get());
        }
    }

    // Resolves the timings that are ready (all of them when `block`).
    void resolve_timings(bool block) {
        const auto read = [&](ID3D11Query* query, auto& value) {
            HRESULT hr;
            while ((hr = ctx->GetData(query, &value, sizeof(value), block ? 0 : D3D11_ASYNC_GETDATA_DONOTFLUSH)) == S_FALSE) {
                if (!block) break;
                std::this_thread::yield();
            }
            return hr;
        };
        while (!timings.empty()) {
            Timing& t = timings.front();
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
            UINT64 b = 0, e = 0;
            if (t.disjoint && t.begin && t.end) {
                HRESULT hr = read(t.disjoint.Get(), dj);
                if (hr == S_OK && !dj.Disjoint && dj.Frequency) {
                    hr = read(t.begin.Get(), b);
                    if (hr == S_OK) hr = read(t.end.Get(), e);
                    if (hr == S_OK && e >= b) {
                        const double ms = 1000.0 * double(e - b) / double(dj.Frequency);
                        sum.gpu_ms = std::max(sum.gpu_ms, 0.0) + ms;
                        if (stats_count - t.stats_index <= stats.size()) stats[stats_at(t.stats_index)].gpu_ms = ms;
                    }
                }
                if (hr == S_FALSE) return; // Keep the whole set until both timestamps are available.
            }
            timings.pop_front();
        }
    }

    // The commands that make, fill and drop resources; anything else is ignored.
    void resource_command(const DrawList& list, const Command& c) {
        switch (c.op) {
        case Cmd::CreateTarget: {
            if (scene_copy == c.handle) scene_copy = 0;
            if (have_presented && presented.target == c.handle) have_presented = false;
            displays.erase(c.handle);
            screen_copies.erase(c.handle);
            Target t;
            t.want_w = c.a, t.want_h = c.b;
            t.depth = c.prim == 1;
            t.psm = t.depth ? depth_psm(c.c) : c.c;
            targets[c.handle] = std::move(t);
            break;
        }
        case Cmd::CreateTexture: {
            if (c.a > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || c.b > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)
                throw std::runtime_error("texture exceeds the Direct3D dimension limit");
            TextureRes t;
            t.w = std::max(c.a, 1u), t.h = std::max(c.b, 1u), t.psm = c.c;
            t.indexed = psm::indexed(c.c);
            t.palette4 = c.c == psm::T4 || c.c == psm::T4HL || c.c == psm::T4HH;
            textures[c.handle] = std::move(t);
            break;
        }
        case Cmd::CreatePalette: {
            PaletteRes p;
            p.entries = c.a, p.psm = c.c;
            palettes[c.handle] = std::move(p);
            break;
        }
        case Cmd::Destroy:
            switch (static_cast<Kind>(c.prim)) {
            case Kind::Target:
                if (scene_copy == c.handle) scene_copy = 0;
                if (have_presented && presented.target == c.handle) have_presented = false;
                targets.erase(c.handle);
                displays.erase(c.handle);
                screen_copies.erase(c.handle);
                break;
            case Kind::Texture: textures.erase(c.handle); break;
            case Kind::Palette: palettes.erase(c.handle); break;
            }
            break;
        case Cmd::Upload:
            do_upload(list, c);
            if (replaces_image(c)) screen_copies.erase(c.handle);
            break;
        default: break;
        }
    }

    void execute(DrawList& list, u64& frame_counter, Timing& timing) {
        const auto cpu_started = std::chrono::steady_clock::now();
        cur = FrameStats{};
        cur.commands = list.commands.size();
        Filters next = requested_filters.load(std::memory_order_relaxed);
        if (const Asked now{next.msaa, requested_scale.load(std::memory_order_relaxed), list.widescreen}; now != asked)
            asked = now, msaa_refused = scale_refused = false;
        if (msaa_refused) next.msaa = 1;
        apply_filters(next);
        apply_scale(list);

        // Pass 1: the expanded triangle list of every draw and clear, in command order. The meshes drawn by reference have
        // their own buffers and only a range here.
        expanded.clear();
        expanded_skin.clear();
        expanded.reserve(list.vertices.size() * 2 + 64);
        ranges.assign(list.commands.size(), DrawRange{});
        u64 referenced_vertices = 0;
        trim_mesh_buffers();
        {
            u32 state_index = ~0u;
            for (size_t i = 0; i < list.commands.size(); ++i) {
                const Command& c = list.commands[i];
                if (c.op == Cmd::SetState) {
                    state_index = c.handle;
                } else if (c.op == Cmd::Draw && state_index < list.states.size()) {
                    DrawRange r;
                    r.first = static_cast<u32>(expanded.size());
                    const bool thick = scale > 1 || wide;
                    r.lines = !thick && (c.prim == u8(Prim::Line) || c.prim == u8(Prim::LineStrip));
                    r.sprite = c.prim == u8(Prim::Sprite);
                    if (!c.count) continue;
                    if (size_t(c.a) + c.count > list.vertices.size()) throw std::runtime_error("invalid draw vertex range");
                    const auto& state = list.states[state_index];
                    const Vertex* v = list.vertices.data() + c.a;
                    const bool extra = list.fps_millihz && !list.offscreen_tick;
                    const bool whole = v->x == std::floor(v->x) && v->y == std::floor(v->y);
                    if ((extra || (scale > 1 && whole)) && state.textured && !state.texture_is_target &&
                        !state.bilinear && c.prim == u8(Prim::TriangleStrip) && c.count == 4)
                        r.quad = v;
                    expand(expanded, static_cast<Prim>(c.prim), v, c.count, state, thick);
                    r.count = static_cast<u32>(expanded.size()) - r.first;
                    ranges[i] = r;
                } else if ((c.op == Cmd::DrawMesh || c.op == Cmd::DrawFill) && state_index < list.states.size() && c.b < list.meshes.size()) {
                    // Model-space triangles: the vertex shader transforms them, so the flat-depth hint is off.
                    DrawRange r;
                    r.first = static_cast<u32>(expanded.size());
                    if (!c.d) continue;
                    if (size_t(c.a) + c.d > list.vertices.size()) throw std::runtime_error("invalid mesh vertex range");
                    const Vertex* v = list.vertices.data() + c.a;
                    const bool has_normals = c.c != graphics::DrawList::kNoNormals &&
                                             (size_t{c.c} + c.d) * 3 <= list.normals.size();
                    const float* n = has_normals ? list.normals.data() + size_t{c.c} * 3 : nullptr;
                    for (u32 k = 0; k + 3 <= c.d; k += 3) { // d: the 32-bit vertex count of a DrawMesh
                        for (u32 m = 0; m < 3; ++m) {
                            const u32 index = k + (m + 2) % 3; // D3D takes flat attributes from the leading vertex.
                            GpuVertex g{v[index], 0.0f};
                            if (n) std::copy_n(n + size_t(index) * 3, 3, g.normal);
                            expanded.push_back(g);
                        }
                    }
                    r.count = static_cast<u32>(expanded.size()) - r.first;
                    r.mesh = &list.meshes[c.b];
                    if (r.mesh->local_count) r.lights = &list.local_lights.at(r.mesh->local_index);
                    if (c.op == Cmd::DrawFill) r.fill = &list.fills.at(c.handle);
                    // A skinned mesh: its vertices' bones into stream 1 at the same places, and its bone matrices.
                    if (c.address != 0 && size_t{c.address} - 1 + r.count <= list.skin.size() &&
                        (size_t{c.reserved} + c.handle) * 12 <= list.bones.size()) {
                        expanded_skin.resize(r.first);
                        const auto* skin = list.skin.data() + (c.address - 1);
                        for (u32 k = 0; k < r.count; k += 3) {
                            expanded_skin.push_back(skin[k + 2]);
                            expanded_skin.push_back(skin[k]);
                            expanded_skin.push_back(skin[k + 1]);
                        }
                        r.bones = list.bones.data() + size_t{c.reserved} * 12, r.bone_count = c.handle;
                    }
                    ranges[i] = r;
                } else if (c.op == Cmd::DrawCached && state_index < list.states.size() && c.b < list.meshes.size() &&
                           c.a < list.cached.size()) {
                    const std::shared_ptr<const graphics::CachedMesh>& mesh = list.cached[c.a];
                    if (!mesh) throw std::runtime_error("missing cached mesh");
                    const bool skinned = c.handle != 0 && mesh->skin.size() == mesh->vertices.size() &&
                                         (size_t{c.reserved} + c.handle) * 12 <= list.bones.size();
                    if (mesh->vertices.size() < 3) continue;
                    // Same fallback as DrawList::resolve_cached when the mesh only has one UV set.
                    const u32 variant = mesh->uv2.size() == mesh->vertices.size() * 2 ? c.c & 1u : 0u;
                    MeshBuffers* gpu = mesh_buffers_for(mesh, variant, skinned);
                    if (!gpu) throw std::runtime_error("mesh vertex buffer allocation failed");
                    DrawRange r;
                    r.count = gpu->count;
                    r.buffer = gpu->vertices[variant].Get();
                    r.index_buffer = gpu->indices.Get();
                    r.vertex_count = gpu->vertex_count;
                    r.mesh = &list.meshes[c.b];
                    if (r.mesh->local_count) r.lights = &list.local_lights.at(r.mesh->local_index);
                    if (skinned) {
                        r.skin_buffer = gpu->skin.Get();
                        r.bones = list.bones.data() + size_t{c.reserved} * 12, r.bone_count = c.handle;
                    }
                    referenced_vertices += r.count;
                    ranges[i] = r;
                } else if (c.op == Cmd::Clear) {
                    // A clear is a sprite over the rectangle (the whole target when the size is 0).
                    DrawRange r;
                    r.first = static_cast<u32>(expanded.size());
                    float w = float(c.reserved & 0xFFFF), h = float(c.reserved >> 16);
                    float x = float(c.address & 0xFFFF), y = float(c.address >> 16);
                    if (!c.reserved) x = y = 0, w = h = 8192; // the whole target: the scissor clips it
                    if (!w || !h) continue;
                    Vertex v[2];
                    v[0].x = x, v[0].y = y;
                    v[1].x = x + w, v[1].y = y + h;
                    v[1].z = float(c.c);
                    v[1].r = float(c.a & 255), v[1].g = float((c.a >> 8) & 255), v[1].b = float((c.a >> 16) & 255),
                    v[1].a = float(c.a >> 24);
                    GsState none;
                    expand(expanded, Prim::Sprite, v, 2, none);
                    r.count = static_cast<u32>(expanded.size()) - r.first;
                    ranges[i] = r;
                }
            }
        }
        cur.vertices = expanded.size() + referenced_vertices;
        if (!expanded.empty()) {
            if (!ensure_vertex_buffer(expanded.size())) throw std::runtime_error("vertex buffer allocation failed");
            upload_vertices(expanded.data(), expanded.size());
        }
        if (!expanded_skin.empty() && !upload_skin()) throw std::runtime_error("skin vertex buffer allocation failed");
        bones_bound = nullptr, bones_bound_count = 0;
        bind_common();
        {
            const UINT stride = sizeof(GpuVertex), offset = 0;
            ID3D11Buffer* vb = vertex_buffer.Get();
            ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
            bound_vertex_buffer = vb;
        }
        bound_frame = nullptr;

        // Pass 2: the commands.
        scene_copy = 0;
        if (!list.offscreen_tick) start_timing(timing);
        transform_meshes();
        u32 state_index = ~0u;
        for (size_t i = 0; i < list.commands.size(); ++i) {
            const Command& c = list.commands[i];
            begun = i + 1;
            switch (c.op) {
            case Cmd::CreateTarget:
            case Cmd::CreateTexture:
            case Cmd::CreatePalette:
            case Cmd::Destroy:
            case Cmd::Upload: resource_command(list, c); break;
            case Cmd::Readback: {
                const auto it = targets.find(c.handle);
                unbind_uavs();
                if (i + 1 != list.commands.size() || it == targets.end() || !it->second.tex ||
                    !read_words(it->second, c.a, c.b, c.c, c.d, readback_pixels))
                    throw std::runtime_error(std::format("readback failed for target {} at ({}, {}) size {} x {}",
                                                         c.handle, c.a, c.b, c.c, c.d));
                ++cur.readbacks;
                break;
            }
            case Cmd::SetState: state_index = c.handle; break;
            case Cmd::Clear:
                if (ranges[i].count) {
                    GsState s;
                    s.frame = (c.b & 1) ? c.handle : 0;
                    s.depth = (c.b & 2) ? c.d : 0;
                    s.exact_depth = c.c;
                    s.depth_test = false;
                    s.blend = false;
                    s.colour_clamp = true;
                    s.frame_mask = (c.b & 1) ? 0 : 0xFFFFFFFFu;
                    s.depth_mask = !(c.b & 2);
                    const Handle extent = s.frame ? s.frame : s.depth;
                    if (!extent) break;
                    if (!targets.contains(extent)) {
                        report(std::format("clear at command {} has no target {}", begun, extent));
                        ++cur.skipped_draws;
                        break;
                    }
                    // A clear's rectangle sizes a target nothing sized yet; the whole target is its allocated size.
                    const u32 rw = c.reserved & 0xFFFF, rh = c.reserved >> 16;
                    Target* ct =
                        use_target(extent, rw ? (c.address & 0xFFFF) + rw : 0, rh ? (c.address >> 16) + rh : 0);
                    const u32 tw = ct ? ct->w : 0, th = ct ? ct->h : 0;
                    if (tw == 0 || th == 0) {
                        ++cur.skipped_draws;
                        break;
                    }
                    s.scissor[0] = s.scissor[2] = 0;
                    s.scissor[1] = s32(tw) - 1, s.scissor[3] = s32(th) - 1;
                    if (scene_copy == s.frame || scene_copy == s.depth) scene_copy = 0;
                    if (!draw(s, ranges[i])) ++cur.skipped_draws;
                    else if (replaces_image(c)) screen_copies.erase(c.handle);
                    ++cur.clears;
                }
                break;
            case Cmd::Draw:
                if (state_index < list.states.size() && ranges[i].count) {
                    const GsState& s = list.states[state_index];
                    if (wide && ranges[i].anchor == kNoAnchor && s.frame && displays.contains(s.frame))
                        anchor_elements(list, i, state_index);
                    // Adjacent draws with the same state are already contiguous lists of independent primitives.
                    // Keep individual draws for feedback, pixel-grid alignment and widescreen placement.
                    DrawRange r = ranges[i];
                    if (!wide && !r.quad && !s.texture_is_target) {
                        while (i + 1 < list.commands.size() && list.commands[i + 1].op == Cmd::Draw) {
                            const DrawRange& next = ranges[i + 1];
                            if (next.quad || next.lines != r.lines || next.sprite != r.sprite || next.first != r.first + r.count) break;
                            r.count += next.count;
                            ++i;
                        }
                    }
                    if (!draw(s, r)) ++cur.skipped_draws;
                    else if (reads_screen(s, displays, screen_copies) && s.frame && !displays.contains(s.frame))
                        screen_copies.insert(s.frame);
                }
                break;
            case Cmd::Present: {
                cur.present = true;
                frame_counter = c.a;
                cur.frame = c.a;
                Presented p;
                p.target = c.handle;
                p.w = c.b, p.h = c.c, p.x = c.d & 0xFFFF, p.y = c.d >> 16;
                p.x2 = c.address & 0xFFFF, p.y2 = c.address >> 16, p.h2 = c.count, p.mix = c.reserved;
                const u64 right = u64(p.h2 ? std::max(p.x, p.x2) : p.x) + p.w;
                const u64 bottom = std::max(u64(p.y) + p.h, u64(p.y2) + p.h2);
                if (right <= 8192 && bottom <= 8192) {
                    if (Target* t = use_target(p.target, u32(right), u32(bottom))) {
                        if (!p.w) p.w = t->w - p.x;
                        if (!p.h) p.h = t->h - p.y;
                        p.valid = p.w && p.h;
                        // Include the resolve and FXAA in the frame's GPU time even in headless runs.
                        if (p.valid && filters.fxaa) display_source(*t, p, 0, 0);
                        else resolve(*t);
                    }
                }
                presented = p;
                have_presented = p.valid;
                if (p.valid) displays.insert(p.target), display_w = p.w, display_h = p.h;
                cur.present = p.valid;
                if (!hash_frames.empty() && hash_frames.contains(c.a)) {
                    unbind_uavs();
                    hash_presented(c.a, p);
                }
                if (!options.screenshot_dir.empty() &&
                    (shot_frames.contains(c.a) || (options.screenshot_every && c.a % options.screenshot_every == 0))) {
                    unbind_uavs();
                    take_screenshot(c.a, p);
                }
                // A diagnostic: P3FES_DUMP_TARGET=<present>:<handle> writes that render target as it is at the present, its
                // colour and its alpha (doubled) as two PNGs in the screenshot folder.
                if (static const char* dump = std::getenv("P3FES_DUMP_TARGET"); dump && !options.screenshot_dir.empty()) {
                    const u64 at = std::strtoull(dump, nullptr, 10);
                    const char* colon = std::strchr(dump, ':');
                    const auto it = colon ? targets.find(static_cast<Handle>(std::strtoul(colon + 1, nullptr, 10))) : targets.end();
                    if (c.a == at && it != targets.end() && it->second.tex) {
                        unbind_uavs();
                        std::vector<u32> words;
                        if (read_physical(it->second, 0, 0, it->second.pw(), it->second.ph(), words)) {
                            std::vector<u8> colour(words.size() * 4), alpha(words.size() * 4);
                            for (size_t k = 0; k < words.size(); ++k) {
                                for (u32 b = 0; b < 3; ++b) colour[4 * k + b] = static_cast<u8>(words[k] >> (8 * b));
                                colour[4 * k + 3] = 255;
                                const u8 a = static_cast<u8>(std::min<u32>((words[k] >> 24) * 2, 255));
                                alpha[4 * k] = alpha[4 * k + 1] = alpha[4 * k + 2] = a, alpha[4 * k + 3] = 255;
                            }
                            std::string error;
                            const auto name = std::format("target_{}_{:06d}", it->first, c.a);
                            write_png(options.screenshot_dir / (name + "_rgb.png"), it->second.pw(), it->second.ph(), colour.data(), error);
                            write_png(options.screenshot_dir / (name + "_alpha.png"), it->second.pw(), it->second.ph(), alpha.data(), error);
                        }
                    }
                }
                break;
            }
            case Cmd::DrawMesh:
            case Cmd::DrawFill:
            case Cmd::DrawCached:
                if (state_index < list.states.size() && ranges[i].count) {
                    const GsState& s = list.states[state_index];
                    if (wide) {
                        ranges[i].anchor = panel_anchor(list, c, ranges[i], s);
                        if (ranges[i].anchor != kNoAnchor) anchor_elements(list, i + 1, state_index, true);
                    }
                    if (!draw(s, ranges[i])) ++cur.skipped_draws;
                }
                break;
            case Cmd::Program:
            case Cmd::Wait:
            case Cmd::Opaque: break;
            }
        }
        unbind_uavs();
        finish_timing(timing);
        if (list.offscreen_tick) return; // no displayed frame to associate with these draws
        if (!cur.frame) cur.frame = frame_counter;
        timing.stats_index = stats_count;
        if (options.sink && stats.size() == kPlayStats) stats[stats_at(stats_count)] = cur;
        else stats.push_back(cur);
        ++stats_count;
        add_stats(sum, cur);
        timings.push_back(std::move(timing));
        resolve_timings(false);
        if (!pending_hashes.empty()) finish_hash(false);
        // Without a swap chain there is no presentation queue to bound GPU work in flight. Let the render
        // thread sleep on completion instead of hitting the driver's resource limit in bursts.
        if (offscreen_ctx) {
            HANDLE event = completed[submission++ % completed.size()];
            if (!wait_for_gpu(event)) throw std::runtime_error("GPU completion wait failed");
            offscreen_ctx->Flush1(D3D11_CONTEXT_TYPE_ALL, event);
        } else {
            ctx->Flush();
        }
        const double cpu_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - cpu_started).count();
        stats[stats_at(stats_count - 1)].cpu_ms = cpu_ms;
        sum.cpu_ms = std::max(sum.cpu_ms, 0.0) + cpu_ms;
        // An unusual list does not make its buffers stay for the rest of the run.
        if (expanded.capacity() > (size_t{1} << 21)) std::vector<GpuVertex>().swap(expanded);
    }

    // ---------------------------------------------------------------------------------------------------------
    // The render thread
    // ---------------------------------------------------------------------------------------------------------

    u64 frame_counter = 0;

    void run_list(DrawList& list) {
        std::lock_guard context_lock(context_mutex);
        if (lost.load(std::memory_order_relaxed)) return;
        FrameSink* const sink = options.sink;
        Timing timing;
        begun = 0;
        list_error.clear();
        try {
            if (sink && owner) sink->before_list(*owner, list);
            execute(list, frame_counter, timing);
            if (sink && owner) sink->after_list(*owner, list, cur.present);
        } catch (const std::exception& e) {
            finish_timing(timing);
            ctx->SOSetTargets(0, nullptr, nullptr);
            ctx->GSSetShader(nullptr, nullptr, 0);
            unbind_uavs();
            report(e.what());
            // The recorder counts the list's textures as delivered and will not send them again.
            for (; begun < list.commands.size(); ++begun) {
                try {
                    resource_command(list, list.commands[begun]);
                } catch (const std::exception&) {
                    // reported above: the first failure names the cause
                }
            }
        }
        check_device();
        publish_error(list_error);
    }

    void thread_main() {
        render_thread = this;
        for (;;) {
            DrawList list;
            {
                std::unique_lock lock(mutex);
                if (options.sink && owner) {
                    // With a window the thread also looks after it between lists (the overlay, a resize).
                    while (!stopping && queue.empty()) {
                        const auto ready = [&] { return stopping || !queue.empty(); };
                        const u32 interval = options.sink->idle_interval_ms();
                        if (interval ? wake.wait_for(lock, std::chrono::milliseconds(interval), ready) : ready()) break;
                        lock.unlock();
                        try {
                            yield_context();
                            std::lock_guard context_lock(context_mutex);
                            options.sink->idle(*owner);
                        } catch (const std::exception& e) {
                            publish_error(e.what());
                        }
                        lock.lock();
                    }
                } else {
                    wake.wait(lock, [&] { return stopping || !queue.empty(); });
                }
                if (queue.empty()) return;
                list = std::move(queue.front());
                queue.pop_front();
                busy = true;
            }
            wake.notify_all();
            yield_context();
            run_list(list);
            // Cleared here, on this thread: the cached meshes the list held are released and the vectors keep their capacity.
            list.clear();
            if (list.pool.capacity() > (size_t{16} << 20)) std::vector<u8>().swap(list.pool); // a movie's or a large texture's pixels
            {
                std::lock_guard lock(mutex);
                busy = false;
                if (spare_lists.size() < kSpareLists) spare_lists.push_back(std::move(list));
            }
            idle.notify_all();
        }
    }
};

// -------------------------------------------------------------------------------------------------------------
// The public interface
// -------------------------------------------------------------------------------------------------------------

Renderer::Renderer() : impl_(std::make_unique<Impl>()) {}
Renderer::~Renderer() = default;

std::unique_ptr<Renderer> Renderer::create(const RendererOptions& options, std::string& error) {
    std::unique_ptr<Renderer> r(new Renderer());
    r->impl_->options = options;
    r->set_filters(options.filters);
    r->impl_->requested_scale.store(std::clamp(options.scale, 1u, Impl::kMaxScale));
    for (const u64 f : options.screenshot_frames) r->impl_->shot_frames.insert(f);
    for (const u64 f : options.hash_frames) r->impl_->hash_frames.insert(f);
    if (!r->impl_->init(error)) return nullptr;
    r->impl_->owner = r.get();
    if (options.threaded) r->impl_->thread = std::thread([impl = r->impl_.get()] { impl->thread_main(); });
    return r;
}

const DeviceInfo& Renderer::device() const { return impl_->info; }

void Renderer::set_scale(u32 scale) { impl_->requested_scale.store(std::clamp(scale, 1u, Impl::kMaxScale)); }

void Renderer::set_filters(Filters filters) {
    if (!std::ranges::contains(kMsaa, filters.msaa)) filters.msaa = 1;
    if (!std::ranges::contains(kAnisotropy, filters.anisotropy)) filters.anisotropy = 1;
    impl_->requested_filters.store(filters, std::memory_order_relaxed);
}

Filters Renderer::filters() const {
    const Impl::ContextAccess context(*impl_);
    return impl_->filters;
}

u32 Renderer::scale() const {
    const Impl::ContextAccess context(*impl_);
    return impl_->scale;
}

bool Renderer::widescreen() const {
    const Impl::ContextAccess context(*impl_);
    return impl_->wide;
}

bool Renderer::read_target_scaled(Handle target, u32 x, u32 y, u32 w, u32 h, std::vector<u32>& words) {
    wait_idle();
    Impl& m = *impl_;
    const Impl::ContextAccess context(m);
    const auto it = m.targets.find(target);
    if (it == m.targets.end() || !it->second.tex) return false;
    return m.read_physical(it->second, x, y, w, h, words);
}

void Renderer::submit(graphics::DrawList&& list) {
    Impl& m = *impl_;
    if (!m.options.threaded) {
        m.run_list(list);
        return;
    }
    std::unique_lock lock(m.mutex);
    m.wake.wait(lock, [&] { return m.queue.size() < 6; });
    m.queue.push_back(std::move(list));
    lock.unlock();
    m.wake.notify_all();
}

bool Renderer::submit_readback(graphics::DrawList&& list, std::vector<u32>& pixels) {
    if (list.commands.empty() || list.commands.back().op != Cmd::Readback) return false;
    const Command request = list.commands.back();
    submit(std::move(list));
    wait_idle();
    Impl& m = *impl_;
    const Impl::ContextAccess context(m);
    if (device_lost() || !m.list_error.empty() || m.readback_pixels.size() != u64(request.c) * request.d) return false;
    pixels.swap(m.readback_pixels);
    m.readback_pixels.clear();
    return true;
}

bool Renderer::recycle(graphics::DrawList& list) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    if (m.spare_lists.empty()) return false;
    list = std::move(m.spare_lists.back());
    m.spare_lists.pop_back();
    return true;
}

void Renderer::wait_idle() {
    Impl& m = *impl_;
    // A frame sink already owns the immediate context. Waiting for the current list here would wait on itself.
    if (Impl::render_thread == &m) return;
    if (m.options.threaded) {
        std::unique_lock lock(m.mutex);
        m.idle.wait(lock, [&] { return m.queue.empty() && !m.busy; });
    }
    const Impl::ContextAccess context(m);
    m.resolve_timings(true);
    while (!m.pending_hashes.empty()) m.finish_hash(true);
}

bool Renderer::read_target(Handle target, u32 x, u32 y, u32 w, u32 h, std::vector<u32>& words) {
    wait_idle();
    Impl& m = *impl_;
    const Impl::ContextAccess context(m);
    const auto it = m.targets.find(target);
    if (it == m.targets.end() || !it->second.tex) return false;
    return m.read_words(it->second, x, y, w, h, words);
}

bool Renderer::present_image(Handle target, u32 x, u32 y, u32 w, u32 h, u32 out_w, u32 out_h, std::vector<u8>& rgba) {
    wait_idle();
    Impl& m = *impl_;
    const Impl::ContextAccess context(m);
    const auto it = m.targets.find(target);
    if (it == m.targets.end() || !it->second.tex) return false;
    return m.present_pass(it->second, {x, y, w, h}, out_w, out_h, rgba);
}

bool Renderer::screenshot_last(const fs::path& path, std::string& error) {
    wait_idle();
    Impl& m = *impl_;
    const Impl::ContextAccess context(m);
    if (!m.have_presented) {
        error = "nothing was presented";
        return false;
    }
    const auto it = m.targets.find(m.presented.target);
    if (it == m.targets.end() || !it->second.tex) {
        error = "the presented render target does not exist";
        return false;
    }
    u32 ow, oh;
    Impl::presentation_size(it->second, m.presented.w, m.presented.h, ow, oh);
    std::vector<u8> rgba;
    if (!m.present_pass(it->second, m.presented, ow, oh, rgba)) {
        error = "the presentation pass failed";
        return false;
    }
    return write_png(path, ow, oh, rgba.data(), error);
}

bool Renderer::has_presented() const {
    const Impl::ContextAccess context(*impl_);
    return impl_->have_presented;
}

// ---- for the frame sink (render thread only) ----

void* Renderer::d3d_device() const { return impl_->dev.Get(); }
void* Renderer::d3d_context() const { return impl_->ctx.Get(); }

bool Renderer::presented_size(u32& width, u32& height) const {
    const Impl& m = *impl_;
    if (!m.have_presented || m.presented.w == 0) return false;
    const auto it = m.targets.find(m.presented.target);
    if (it == m.targets.end()) return false;
    Impl::presentation_size(it->second, m.presented.w, m.presented.h, width, height);
    return true;
}

bool Renderer::draw_presented(void* render_target_view, u32 width, u32 height) {
    Impl& m = *impl_;
    if (!m.have_presented) return false;
    const auto it = m.targets.find(m.presented.target);
    if (it == m.targets.end() || !it->second.tex) return false;
    Impl::Presented p = m.presented;
    p.w = std::min(p.w, it->second.w > p.x ? it->second.w - p.x : 0);
    p.h = std::min(p.h, it->second.h > p.y ? it->second.h - p.y : 0);
    if (p.w == 0 || p.h == 0 || width == 0 || height == 0) return false;
    return m.draw_present(it->second, p, static_cast<ID3D11RenderTargetView*>(render_target_view), width, height);
}

bool Renderer::capture_presented(std::vector<u8>& rgba, u32& width, u32& height) {
    Impl& m = *impl_;
    if (!m.have_presented) return false;
    const auto it = m.targets.find(m.presented.target);
    if (it == m.targets.end() || !it->second.tex) return false;
    Impl::presentation_size(it->second, m.presented.w, m.presented.h, width, height);
    return m.present_pass(it->second, m.presented, width, height, rgba);
}

FrameStats Renderer::recent_stats(size_t lag) const {
    const Impl& m = *impl_;
    return lag < m.stats.size() ? m.stats[m.stats_at(m.stats_count - 1 - lag)] : FrameStats{};
}

std::vector<FrameStats> Renderer::frame_stats() const {
    Impl& m = *impl_;
    const Impl::ContextAccess context(m);
    std::vector<FrameStats> all = m.stats;
    std::ranges::rotate(all, all.begin() + std::ptrdiff_t(m.stats_at(m.stats_count))); // the oldest first
    return all;
}

std::vector<ScreenshotRecord> Renderer::screenshots() const {
    const Impl::ContextAccess context(*impl_);
    return impl_->shots;
}

std::vector<std::pair<u64, std::string>> Renderer::image_hashes() const {
    const Impl::ContextAccess context(*impl_);
    return impl_->image_hash_list;
}

void* Renderer::thread_handle() const { return impl_->thread.joinable() ? impl_->thread.native_handle() : nullptr; }

u64 Renderer::video_memory_in_use() const {
    const Impl& m = *impl_;
    if (!m.dev) return 0;
    ComPtr<IDXGIDevice> dxgi_device;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIAdapter3> adapter3;
    if (FAILED(m.dev.As(&dxgi_device)) || FAILED(dxgi_device->GetAdapter(&adapter)) || FAILED(adapter.As(&adapter3))) return 0;
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if (FAILED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) return 0;
    return info.CurrentUsage;
}

std::string Renderer::last_error() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->error;
}

std::string Renderer::first_error() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->first_error;
}

bool Renderer::device_lost() const { return impl_->lost.load(std::memory_order_relaxed); }

FrameStats Renderer::totals() const {
    const Impl::ContextAccess context(*impl_);
    return impl_->sum;
}

} // namespace p3fes::render
