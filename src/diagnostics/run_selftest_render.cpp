// run --selftest render: the Direct3D 11 renderer (src/render/) draws known draw lists offscreen and the pixels are
// compared with exact expected values: some computed by hand from the GS's equations, the rest from the exact model in
// src/render/gs.h on thousands of random states (the check `p3fes-tool gs --check-state` of DESIGN.txt section 8 makes
// on the GPU). Nothing here needs the guest code, the disc or a packet.

#include <d3d11on12.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#undef near
#undef far

#include <atomic>
#include <chrono>
#include <cmath>
#include <future>
#include <print>
#include <thread>

#include "diagnostics/run.h"
#include "render/gs.h"
#include "render/gs_layout.h"
#include "render/renderer.h"
#include "render/vu1_model.h"
#include "render/wide_layout.h"

namespace p3fes {

namespace {

using graphics::Cmd;
using graphics::Command;
using graphics::DrawList;
using graphics::GsState;
using graphics::Handle;
using graphics::Kind;
using graphics::Prim;
using graphics::Vertex;
using render::Renderer;
namespace psm = render::psm;
namespace model = render::model;

struct Result {
    std::string name;
    bool ok = false;
    std::string detail;
};

u32 word(int r, int g, int b, int a) {
    return u32(r & 255) | u32(g & 255) << 8 | u32(b & 255) << 16 | u32(a & 255) << 24;
}

std::string hex8(u32 v) { return std::format("0x{:08x}", v); }

// A draw list of one scene: a frame target (handle 1), a depth target (handle 2), uploads, states and sprites.
class Scene {
public:
    DrawList list;
    u32 width, height;

    Scene(u32 w, u32 h, u32 frame_psm = psm::CT32, u32 depth_psm = psm::Z32) : width(w), height(h) {
        Command c;
        c.op = Cmd::CreateTarget;
        c.handle = 1, c.a = w, c.b = h, c.c = frame_psm;
        list.add(c);
        c.handle = 2, c.prim = 1, c.c = depth_psm;
        list.add(c);
    }

    GsState base() const {
        GsState s;
        s.frame = 1, s.depth = 2;
        s.scissor[0] = 0, s.scissor[1] = s32(width) - 1, s.scissor[2] = 0, s.scissor[3] = s32(height) - 1;
        s.depth_test = false;
        s.depth_mask = true; // no depth writes
        return s;
    }
    void set(const GsState& s) { list.set_state(s); }

    void fill(Handle target, u32 value) {
        std::vector<u32> words(size_t(width) * height, value);
        upload(Kind::Target, target, 0, 0, width, height, psm::CT32, words.data(), words.size() * 4);
    }
    void upload(Kind kind, Handle h, u32 x, u32 y, u32 w, u32 hh, u32 format, const void* data, size_t bytes, u16 level = 0) {
        Command c;
        c.op = Cmd::Upload;
        c.prim = u8(kind);
        c.count = level;
        c.handle = h, c.a = x, c.b = y, c.c = w, c.d = hh, c.reserved = format;
        c.address = list.add_pixels(data, bytes);
        list.add(c);
    }
    void texture(Handle h, u32 w, u32 hh, u32 format, const void* data, size_t bytes) {
        Command c;
        c.op = Cmd::CreateTexture;
        c.handle = h, c.a = w, c.b = hh, c.c = format;
        list.add(c);
        upload(Kind::Texture, h, 0, 0, w, hh, format, data, bytes);
    }
    void palette(Handle h, u32 entries, u32 format, const void* data, size_t bytes) {
        Command c;
        c.op = Cmd::CreatePalette;
        c.handle = h, c.a = entries, c.c = format;
        list.add(c);
        upload(Kind::Palette, h, 0, 0, entries, 1, format, data, bytes);
    }
    // A sprite over [x0, x1) x [y0, y1) with a colour in the GS's units and texture coordinates over 0..1.
    void sprite(float x0, float y0, float x1, float y1, float r, float g, float b, float a, float z = 0, float u0 = 0,
                float v0 = 0, float u1 = 1, float v1 = 1) {
        Vertex v[2];
        v[0].x = x0, v[0].y = y0, v[0].u = u0, v[0].v = v0;
        v[1].x = x1, v[1].y = y1, v[1].u = u1, v[1].v = v1;
        for (Vertex& q : v) q.r = r, q.g = g, q.b = b, q.a = a, q.z = z;
        list.draw(Prim::Sprite, v, 2);
    }
};

std::unique_ptr<Renderer> g_renderer;
u32 g_unread_scenes = 0;

// Draws the scene and reads back the frame (and depth) words. A scene that cannot be read back is counted and leaves
// zeros, so that a check can look at its pixels.
bool run_scene(Scene& scene, std::vector<u32>& frame, std::vector<u32>* depth = nullptr) {
    g_renderer->submit(std::move(scene.list));
    const bool ok = g_renderer->read_target(1, 0, 0, scene.width, scene.height, frame) &&
                    (!depth || g_renderer->read_target(2, 0, 0, scene.width, scene.height, *depth));
    if (!ok) {
        ++g_unread_scenes;
        frame.assign(size_t(scene.width) * scene.height, 0);
        if (depth) depth->assign(frame.size(), 0);
    }
    return ok;
}

u32 at(const std::vector<u32>& v, u32 w, u32 x, u32 y) { return v[size_t(y) * w + x]; }

// R-COLOUR-ROUND: of an interpolated colour, alpha or fog value the integer part counts, rising or falling, and a constant
// stays what it is over a whole display.
void check_interpolation(const auto& expect) {
    Vertex v[4];
    v[1].x = 16, v[2].y = 16;
    for (Vertex& q : v) q.r = 100, q.g = 200, q.b = 77, q.a = 40;
    v[2].r = 200, v[2].g = 100, v[2].a = 140; // 6.25 a row
    Scene colours(16, 16);
    colours.set(colours.base());
    colours.list.draw(Prim::Triangle, v, 3);
    std::vector<u32> f;
    const bool drawn = run_scene(colours, f);
    std::string wrong;
    for (u32 y = 0; y < 16; ++y) {
        const int step = int(y * 25 / 4), fall = int((y * 25 + 3) / 4);
        if (at(f, 16, 0, y) != word(100 + step, 200 - fall, 77, 40 + step))
            wrong += std::format(" row {} {}", y, hex8(at(f, 16, 0, y)));
    }
    expect(drawn && wrong.empty(), "interpolated colour and alpha are truncated, not rounded", wrong);

    Scene fogged(16, 16);
    GsState s = fogged.base();
    s.fog = true; // to black
    fogged.set(s);
    for (Vertex& q : v) q.r = q.g = q.b = 255;
    v[2].fog = 100;
    fogged.list.draw(Prim::Triangle, v, 3);
    const bool fog_drawn = run_scene(fogged, f);
    wrong.clear();
    for (u32 y = 0; y < 16; ++y)
        if (const u32 want = (y * 25 / 4) * 255 >> 8; (at(f, 16, 0, y) & 255) != want)
            wrong += std::format(" row {} {} not {}", y, at(f, 16, 0, y) & 255, want);
    expect(fog_drawn && wrong.empty(), "the interpolated fog value is truncated, not rounded", wrong);

    Scene ramp(2, 128);
    ramp.set(ramp.base());
    Vertex slope[3]{};
    slope[1].x = 128, slope[2].y = 128, slope[2].a = 1;
    ramp.list.draw(Prim::Triangle, slope, 3);
    expect(run_scene(ramp, f) && (at(f, 2, 0, 127) >> 24) == 0, "alpha 127/128 stays below the first integer");

    Scene constant(640, 448);
    constant.set(constant.base());
    const u32 colour = word(1, 77, 254, 129);
    for (u32 i = 0; i < 4; ++i) {
        v[i] = {}, v[i].x = i & 1 ? 640.0f : 0.0f, v[i].y = i & 2 ? 448.0f : 0.0f;
        v[i].r = 1, v[i].g = 77, v[i].b = 254, v[i].a = 129;
    }
    constant.list.draw(Prim::TriangleStrip, v, 4);
    expect(run_scene(constant, f) && std::ranges::all_of(f, [&](u32 w) { return w == colour; }),
           "a constant colour survives interpolation over the whole display");
}

// R-ZTEST: a draw with TEST.ZTE clear writes no depth.
void check_depth_without_test(const auto& expect) {
    Scene sc(4, 1);
    sc.fill(2, 5);
    GsState s = sc.base();
    s.depth_test = s.depth_mask = false;
    sc.set(s);
    sc.sprite(0, 0, 2, 1, 1, 2, 3, 4, 9);
    std::vector<u32> f, d;
    const bool ok = run_scene(sc, f, &d);
    expect(ok && f[0] == word(1, 2, 3, 4) && d[0] == 5, "a draw without TEST.ZTE leaves the depth buffer alone",
           std::format("{} depth {}", hex8(f[0]), d[0]));
}

struct ErrorSink : render::FrameSink {
    u32 presented = 0;
    std::vector<std::string> heard;
    void after_list(Renderer&, const DrawList&, bool shown) override { presented += shown; }
    void failed(Renderer&, const std::string& message) override { heard.push_back(message); }
};

void add_present(DrawList& list, u32 number, u32 size) {
    Command c;
    c.op = Cmd::Present;
    c.handle = 1, c.a = number, c.b = c.c = size;
    list.add(c);
}

// R-ERRORS: a list that fails delivers the textures behind the failure, and says so until a good list. A sink's renderer
// (play) keeps a bounded history.
void check_failed_list(const auto& expect, bool warp) {
    ErrorSink sink;
    render::RendererOptions options;
    options.threaded = false, options.force_warp = warp, options.sink = &sink;
    std::string error;
    auto r = Renderer::create(options, error);
    if (!r) return expect(false, "a renderer with a sink is created", error);
    const u32 texel = 0x80332211;
    Scene bad(8, 8);
    Command c;
    c.op = Cmd::Upload, c.prim = u8(Kind::Texture), c.handle = 1, c.c = c.d = 1, c.address = 1u << 20; // no such pixels
    bad.list.add(c);
    bad.texture(2, 1, 1, psm::CT32, &texel, 4);
    add_present(bad.list, 1, 8);
    r->submit(std::move(bad.list));
    const std::string first = r->last_error();
    expect(!first.empty() && r->first_error() == first && sink.presented == 0 && sink.heard == std::vector{first},
           "a list that fails sets the renderer's error and tells the sink", first);
    DrawList next;
    GsState s = bad.base();
    s.textured = true, s.texture = 2, s.function = 1;
    next.set_state(s);
    Vertex v[2];
    v[1].x = v[1].y = 8;
    next.draw(Prim::Sprite, v, 2);
    add_present(next, 2, 8);
    r->submit(std::move(next));
    std::vector<u32> f;
    const bool read = r->read_target(1, 0, 0, 8, 8, f);
    expect(read && f[0] == texel && sink.presented == 1, "the next list draws with a texture the failed list brought",
           read ? hex8(f[0]) : "");
    expect(r->last_error().empty() && r->first_error() == first && sink.heard.size() == 1,
           "a good list clears the last error, and the first one stays");
    for (u32 n = 3; n <= 200; ++n) {
        DrawList list;
        add_present(list, n, 8);
        r->submit(std::move(list));
    }
    const auto stats = r->frame_stats();
    expect(stats.size() == 64 && stats.front().frame == 137 && stats.back().frame == 200 && r->recent_stats(3).frame == 197 &&
               r->totals().commands == 3 + 198, // the good lists
           "with a sink the renderer keeps the last 64 lists' statistics and the totals of all",
           std::format("{} kept, {} commands", stats.size(), r->totals().commands));
}

// Play: while the settings are open the render thread composes them between lists without a pause. Another thread's call
// must be next all the same, or quitting waits for the end-of-run report for seconds, or for ever.
struct BusySink : render::FrameSink {
    std::atomic<bool> busy{true};
    std::atomic<u32> compositions{0};
    void idle(Renderer&) override {
        // Working, not sleeping, up to the end: only then does a bare mutex mostly go back to the thread that let it go.
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(1);
        while (busy.load() && std::chrono::steady_clock::now() < end) {}
        ++compositions;
    }
    u32 idle_interval_ms() const override { return busy.load() ? 0 : 8; }
};

void check_busy_sink(const auto& expect, bool warp) {
    constexpr u32 kCalls = 50;
    BusySink sink;
    render::RendererOptions options;
    options.threaded = true, options.force_warp = warp, options.sink = &sink;
    std::string error;
    auto r = Renderer::create(options, error);
    if (!r) return expect(false, "a threaded renderer with a sink is created", error);
    while (sink.compositions.load() < 3) std::this_thread::yield();
    const u32 before = sink.compositions.load();
    auto calls = std::async(std::launch::async, [&] {
        for (u32 i = 0; i < kCalls; ++i) (void)r->scale();
        return sink.compositions.load() - before;
    });
    const bool answered = calls.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    if (!answered) sink.busy.store(false); // lets the calls through
    const u32 waited = calls.get();
    sink.busy.store(false);
    expect(answered && waited <= 2 * kCalls, "a call from another thread waits for one composition at most, however busy the sink is",
           std::format("{} calls, {} compositions", kCalls, waited));
}

// R-ERRORS: a lost device is noticed, and a new renderer refuses it. Direct3D 11 on the software renderer's Direct3D 12 device
// can be removed without touching the machine's own.
void check_lost_device(const auto& expect) {
    using Microsoft::WRL::ComPtr;
    const HMODULE d3d12 = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    void* const entry = d3d12 ? reinterpret_cast<void*>(GetProcAddress(d3d12, "D3D12CreateDevice")) : nullptr;
    const auto create = reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(entry);
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<ID3D12Device5> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D11Device> d3d11;
    const D3D12_COMMAND_QUEUE_DESC desc{};
    constexpr D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_1;
    bool made = create && SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
                SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))) &&
                SUCCEEDED(create(adapter.Get(), level, IID_PPV_ARGS(&device))) &&
                SUCCEEDED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue))) &&
                SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    if (made) {
        IUnknown* queues[] = {queue.Get()};
        made = SUCCEEDED(D3D11On12CreateDevice(device.Get(), 0, &level, 1, queues, 1, 0, &d3d11, nullptr, nullptr));
    }
    if (!made) return expect(false, "a Direct3D 11 device on the software Direct3D 12 device is created");
    ErrorSink sink;
    render::RendererOptions options;
    options.threaded = false, options.sink = &sink, options.device = d3d11.Get();
    std::string error;
    auto r = Renderer::create(options, error);
    if (!r) return expect(false, "a renderer draws on a device it is given", error);
    const auto draw = [&](u32 n) {
        Scene sc(8, 8);
        sc.set(sc.base());
        sc.sprite(0, 0, 8, 8, 1, 2, 3, 4);
        add_present(sc.list, n, 8);
        r->submit(std::move(sc.list));
    };
    draw(1);
    expect(!r->device_lost() && r->last_error().empty() && sink.presented == 1, "a renderer draws on a device it is given",
           r->last_error());
    r->wait_idle();
    queue->Signal(fence.Get(), 1); // the software renderer does not survive a removal in the middle of its work
    fence->SetEventOnCompletion(1, nullptr);
    device->RemoveDevice();
    draw(2), draw(3);
    expect(r->device_lost() && r->last_error().contains("device was lost") && sink.heard.size() == 1 && sink.presented <= 2,
           "a lost device is noticed at the next list and reported once", r->last_error());
    r.reset();
    r = Renderer::create(options, error);
    expect(!r && error.contains("device was lost"), "a renderer refuses a lost device", error);
}

} // namespace

int render_selftest(const Paths& paths, bool warp, JsonWriter& out) {
    std::vector<Result> results;
    const auto expect = [&](bool ok, std::string name, std::string detail = {}) {
        results.push_back({std::move(name), ok, std::move(detail)});
    };
    out.begin_object();
    bool all = true;
    const auto flush = [&] {
        for (const Result& r : results) {
            out.begin_object().field("check", r.name).field("ok", r.ok);
            if (!r.detail.empty()) out.field("detail", r.detail);
            out.end_object();
            std::println(stderr, "{} {}{}{}", r.ok ? "ok    " : "FAILED", r.name, r.ok || r.detail.empty() ? "" : ": ",
                         r.ok ? "" : r.detail);
            all &= r.ok;
        }
        results.clear();
    };

    render::RendererOptions options;
    options.threaded = false;
    options.force_warp = warp || std::getenv("P3FES_WARP"); // the same cases on WARP
    g_unread_scenes = 0;
    std::string error;
    g_renderer = Renderer::create(options, error);
    if (!g_renderer) {
        out.key("checks").begin_array();
        expect(false, "a Direct3D 11 device with rasterizer-ordered views is created", error);
        flush();
        out.end_array().field("ok", false).end_object();
        return 1;
    }
    const render::DeviceInfo& device = g_renderer->device();
    out.key("device").begin_object();
    out.field("adapter", device.adapter).field("warp", device.warp).field("rasterizer_ordered_views", device.rov);
    out.field("feature_level", std::format("0x{:x}", device.feature_level)).end_object();
    out.key("checks").begin_array();
    expect(device.rov, "the device supports rasterizer-ordered views", device.adapter);

    const std::vector<u32> blank16(16 * 16, 0);
    GsState s;

    // ---- coverage: a flat sprite covers the pixels whose centres are inside, and only those ----
    {
        Scene sc(16, 16);
        s = sc.base();
        sc.set(s);
        sc.sprite(2, 3, 6, 5, 10, 20, 30, 0x80);
        std::vector<u32> f;
        const bool ok = run_scene(sc, f);
        expect(ok, "a draw list renders and the target reads back");
        if (ok) {
            u32 inside = 0, outside = 0;
            for (u32 y = 0; y < 16; ++y)
                for (u32 x = 0; x < 16; ++x) {
                    const bool in = x >= 2 && x < 6 && y >= 3 && y < 5;
                    (in ? (at(f, 16, x, y) == word(10, 20, 30, 0x80) ? inside : outside)
                        : (at(f, 16, x, y) == 0 ? inside : outside))++;
                }
            expect(
                inside == 256 && outside == 0,
                "a sprite from (2,3) to (6,5) covers exactly pixels 2..5 by 3..4 with its colour and leaves the rest",
                std::format("{} right, {} wrong", inside, outside));
        }
    }

    // ---- the colour of a Gouraud triangle and a flat one ----
    {
        Scene sc(16, 16);
        s = sc.base();
        sc.set(s);
        Vertex v[3];
        v[0].x = 0, v[0].y = 0, v[1].x = 16, v[1].y = 0, v[2].x = 0, v[2].y = 16;
        for (Vertex& q : v) q.r = 100, q.g = 50, q.b = 25, q.a = 0x80, q.w = 1;
        v[2].r = 200;
        sc.list.draw(Prim::Triangle, v, 3);
        s.gouraud = false; // flat: the last vertex's colour over the whole triangle
        sc.set(s);
        Vertex f3[3];
        f3[0].x = 8, f3[0].y = 0, f3[1].x = 16, f3[1].y = 0, f3[2].x = 16, f3[2].y = 8;
        for (u32 i = 0; i < 3; ++i) f3[i].r = float(10 + 10 * i), f3[i].g = 1, f3[i].b = 2, f3[i].a = 0x80;
        sc.list.draw(Prim::Triangle, f3, 3);
        std::vector<u32> f;
        run_scene(sc, f);
        const model::Rgba p = model::unpack(at(f, 16, 1, 12)), q = model::unpack(at(f, 16, 14, 3));
        expect(p.r > 150 && p.r < 200 && p.g == 50 && p.b == 25 && p.a == 0x80,
               "a triangle interpolates colour linearly across its face (screen space)",
               std::format("{} {} {}", p.r, p.g, p.b));
        expect(q.r == 30 && q.g == 1 && q.b == 2, "a flat-shaded triangle takes the colour of its last vertex",
               std::format("{} {} {}", q.r, q.g, q.b));
    }

    // ---- blending: ((A - B) * C >> 7) + D, hand-computed ----
    {
        Scene sc(8, 8);
        s = sc.base();
        sc.fill(1, word(100, 100, 100, 0x80));
        s.blend = true; // source alpha over: (Cs - Cd) * As >> 7 + Cd
        sc.set(s);
        sc.sprite(0, 0, 1, 1, 200, 100, 50, 0x40);
        sc.sprite(1, 0, 2, 1, 200, 100, 50, 0x80);
        sc.sprite(2, 0, 3, 1, 200, 100, 50, 0x00);
        s.blend_a = 0, s.blend_b = 2, s.blend_c = 0, s.blend_d = 1; // additive: Cs * As >> 7 + Cd
        sc.set(s);
        sc.sprite(0, 1, 1, 2, 200, 100, 50, 0x80); // 300 clamps to 255
        sc.sprite(1, 1, 2, 2, 20, 40, 60, 0x40);   // 100 + 10, 100 + 20, 100 + 30
        s.colour_clamp = false;                    // wrap
        sc.set(s);
        sc.sprite(2, 1, 3, 2, 200, 100, 50, 0x80); // 300 & 255 = 44
        s = sc.base();
        s.blend = true;
        s.blend_a = 1, s.blend_b = 0, s.blend_c = 2, s.blend_d = 2; // (Cd - Cs) * FIX >> 7 (D = 0)
        s.blend_fix = 0x40;
        sc.set(s);
        sc.sprite(0, 2, 1, 3, 40, 40, 40, 0x80);    // (100 - 40) * 64 >> 7 = 30
        sc.sprite(1, 2, 2, 3, 160, 160, 160, 0x80); // (100 - 160) * 64 >> 7 = -30, clamped to 0
        s = sc.base();
        s.blend = true;
        s.blend_a = 0, s.blend_b = 1, s.blend_c = 1, s.blend_d = 1; // (Cs - Cd) * Ad >> 7 + Cd, Ad of the buffer = 0x80
        sc.set(s);
        sc.sprite(0, 3, 1, 4, 200, 100, 50, 0x10); // Ad is 0x80: the result is Cs
        std::vector<u32> f;
        run_scene(sc, f);
        const auto px = [&](u32 x, u32 y) { return model::unpack(at(f, 8, x, y)); };
        expect(px(0, 0) == model::Rgba{150, 100, 75, 0x40}, "blend: source alpha 0x40 over 100 gives (150, 100, 75)",
               std::format("{} {} {}", px(0, 0).r, px(0, 0).g, px(0, 0).b));
        expect(px(1, 0) == model::Rgba{200, 100, 50, 0x80} && px(2, 0) == model::Rgba{100, 100, 100, 0},
               "blend: alpha 0x80 is the source, alpha 0 the destination (the written alpha is the source's)");
        expect(px(0, 1).r == 255 && px(0, 1).g == 200 && px(0, 1).b == 150 && px(1, 1).r == 110 && px(1, 1).g == 120 &&
                   px(1, 1).b == 130,
               "blend: additive by alpha clamps at 255 and adds a quarter of the colour at alpha 0x40");
        expect(px(2, 1).r == 44 && px(2, 1).g == 200 && px(2, 1).b == 150,
               "blend: with COLCLAMP off the result wraps (300 & 255 = 44)", std::format("{}", px(2, 1).r));
        expect(px(0, 2).r == 30 && px(1, 2).r == 0,
               "blend: (Cd - Cs) * FIX >> 7 with a negative result clamps to 0 and arithmetic-shifts as the GS does",
               std::format("{} {}", px(0, 2).r, px(1, 2).r));
        expect(px(0, 3).r == 200 && px(0, 3).g == 100 && px(0, 3).b == 50,
               "blend: the destination alpha factor reads 0x80 from the buffer");
    }

    // ---- alpha test and its fail modes ----
    {
        Scene sc(8, 8);
        s = sc.base();
        s.depth_test = true, s.depth_method = 1, s.depth_mask = false; // ZTST ALWAYS with depth writes
        sc.fill(1, word(1, 2, 3, 0x7F));
        std::vector<u32> z(64, 5);
        sc.upload(Kind::Target, 2, 0, 0, 8, 8, psm::Z32, z.data(), z.size() * 4);
        s.alpha_test = true, s.alpha_method = 5, s.alpha_ref = 0x40; // GEQUAL 0x40
        for (u32 mode = 0; mode < 4; ++mode) {
            s.alpha_fail = u8(mode);
            sc.set(s);
            sc.sprite(float(mode), 0, float(mode + 1), 1, 200, 100, 50, 0x30, 99); // fails the test
            sc.sprite(float(mode), 1, float(mode + 1), 2, 200, 100, 50, 0x50, 99); // passes
        }
        std::vector<u32> f, d;
        run_scene(sc, f, &d);
        const u32 old = word(1, 2, 3, 0x7F), written = word(200, 100, 50, 0x30);
        expect(at(f, 8, 0, 0) == old && at(d, 8, 0, 0) == 5,
               "AFAIL KEEP: a failed alpha test writes neither colour nor depth");
        expect(at(f, 8, 1, 0) == written && at(d, 8, 1, 0) == 5, "AFAIL FB_ONLY: colour and alpha written, depth kept",
               hex8(at(f, 8, 1, 0)));
        expect(at(f, 8, 2, 0) == old && at(d, 8, 2, 0) == 99, "AFAIL ZB_ONLY: depth written, colour kept");
        expect(at(f, 8, 3, 0) == word(200, 100, 50, 0x7F) && at(d, 8, 3, 0) == 5,
               "AFAIL RGB_ONLY: colour written, alpha and depth kept", hex8(at(f, 8, 3, 0)));
        expect(at(f, 8, 0, 1) == word(200, 100, 50, 0x50) && at(d, 8, 0, 1) == 99,
               "a passing alpha test writes colour and depth");
    }

    // ---- depth test, depth mask, frame mask ----
    {
        Scene sc(8, 8);
        s = sc.base();
        s.depth_test = true, s.depth_method = 3, s.depth_mask = false; // GREATER, depth writes on
        sc.set(s);
        sc.sprite(0, 0, 8, 1, 10, 10, 10, 0x80, 100); // against 0: passes, writes z = 100
        sc.sprite(0, 0, 4, 1, 20, 20, 20, 0x80, 50);  // 50 > 100 fails: the colour stays
        sc.sprite(4, 0, 8, 1, 30, 30, 30, 0x80, 200); // 200 > 100 passes
        s.depth_method = 2;                           // GEQUAL
        sc.set(s);
        sc.sprite(0, 1, 8, 2, 10, 10, 10, 0x80, 100);
        sc.sprite(0, 1, 2, 2, 40, 40, 40, 0x80, 100); // equal passes under GEQUAL
        s.depth_method = 0;                           // NEVER
        sc.set(s);
        sc.sprite(0, 2, 8, 3, 50, 50, 50, 0x80, 100);
        s.depth_method = 1, s.depth_mask = true; // ALWAYS, no writes
        sc.set(s);
        sc.sprite(0, 3, 8, 4, 60, 60, 60, 0x80, 7);
        s.frame_mask = 0x00FF00FF; // red and blue kept
        sc.set(s);
        sc.sprite(0, 4, 8, 5, 255, 255, 255, 0x80, 0);
        std::vector<u32> f, d;
        run_scene(sc, f, &d);
        expect(at(f, 8, 0, 0) == word(10, 10, 10, 0x80) && at(f, 8, 5, 0) == word(30, 30, 30, 0x80) &&
                   at(d, 8, 0, 0) == 100 && at(d, 8, 5, 0) == 200,
               "depth GREATER passes a nearer fragment, fails a farther one, and a pass writes the depth",
               std::format("{} {} {} {}", hex8(at(f, 8, 0, 0)), hex8(at(f, 8, 5, 0)), at(d, 8, 0, 0), at(d, 8, 5, 0)));
        expect(at(f, 8, 0, 1) == word(40, 40, 40, 0x80) && at(f, 8, 4, 1) == word(10, 10, 10, 0x80),
               "depth GEQUAL passes an equal depth");
        expect(at(f, 8, 3, 2) == 0 && at(d, 8, 3, 2) == 0, "depth NEVER writes nothing");
        expect(at(f, 8, 2, 3) == word(60, 60, 60, 0x80) && at(d, 8, 2, 3) == 0,
               "depth ALWAYS with the depth mask draws without touching the depth buffer");
        expect(at(f, 8, 2, 4) == word(0, 255, 0, 0x80),
               "the frame mask keeps the masked bits of the old colour (red and blue stay 0)", hex8(at(f, 8, 2, 4)));
    }

    // ---- scissor ----
    {
        Scene sc(16, 16);
        s = sc.base();
        s.scissor[0] = 4, s.scissor[1] = 9, s.scissor[2] = 2, s.scissor[3] = 6;
        sc.set(s);
        sc.sprite(0, 0, 16, 16, 90, 91, 92, 0x80);
        std::vector<u32> f;
        run_scene(sc, f);
        u32 inside = 0, wrong = 0;
        for (u32 y = 0; y < 16; ++y)
            for (u32 x = 0; x < 16; ++x) {
                const bool in = x >= 4 && x <= 9 && y >= 2 && y <= 6;
                const u32 v = at(f, 16, x, y);
                if (in && v == word(90, 91, 92, 0x80))
                    ++inside;
                else if (in || (!in && v != 0))
                    ++wrong;
            }
        expect(inside == 30 && wrong == 0, "the scissor rectangle (x 4..9, y 2..6, inclusive) limits the draw",
               std::format("{} inside, {} wrong", inside, wrong));
    }

    // ---- textures: texel centres, functions, TCC ----
    {
        Scene sc(16, 16);
        std::vector<u32> texels(16);
        for (u32 i = 0; i < 16; ++i) texels[i] = word(i * 16, 255 - i * 16, i, 0x80);
        sc.texture(1, 4, 4, psm::CT32, texels.data(), texels.size() * 4);
        s = sc.base();
        s.textured = true, s.texture = 1, s.function = 1; // DECAL, point sampling
        sc.set(s);
        sc.sprite(0, 0, 4, 4, 0x80, 0x80, 0x80, 0x80);  // 1:1: texel (i, j) lands on pixel (i, j)
        sc.sprite(4, 0, 12, 8, 0x80, 0x80, 0x80, 0x80); // 2x magnification: pixel p reads texel floor(p / 2)
        std::vector<u32> f;
        run_scene(sc, f);
        bool one = true, two = true;
        for (u32 y = 0; y < 4; ++y)
            for (u32 x = 0; x < 4; ++x) one &= at(f, 16, x, y) == texels[y * 4 + x];
        for (u32 y = 0; y < 8; ++y)
            for (u32 x = 0; x < 8; ++x) two &= at(f, 16, 4 + x, y) == texels[(y / 2) * 4 + (x / 2)];
        expect(one,
               "texel centres: a 4x4 texture on a 4x4 sprite at integer coordinates maps texel (i, j) to pixel (i, j)");
        expect(two, "texel centres: a 2x magnification samples texel floor(p / 2) with point filtering");
    }
    {
        Scene sc(8, 8);
        const u32 texel = word(200, 100, 50, 0x80);
        sc.texture(1, 1, 1, psm::CT32, &texel, 4);
        s = sc.base();
        s.textured = true, s.texture = 1;
        struct Case {
            u8 function;
            bool tcc;
            float r, g, b, a;
            model::Rgba expect;
        };
        const Case cases[] = {
            {0, true, 0x80, 0x40, 0xFF, 0x80, {200, 50, 99, 0x80}},   // MODULATE: Ct * Cf >> 7
            {0, true, 0xFF, 0xFF, 0xFF, 0x40, {255, 199, 99, 0x40}},  // 200 * 255 >> 7 = 398 clamps; alpha 0x80 * 0x40
                                                                      // >> 7
            {0, false, 0x80, 0x80, 0x80, 0x33, {200, 100, 50, 0x33}}, // TCC off: the vertex alpha
            {1, true, 0x10, 0x10, 0x10, 0x33, {200, 100, 50, 0x80}},  // DECAL
            {1, false, 0x10, 0x10, 0x10, 0x33, {200, 100, 50, 0x33}}, // DECAL without TCC
            {2, true, 0x80, 0x80, 0x80, 0x20, {232, 132, 82, 0xA0}},  // HIGHLIGHT: Ct * Cf >> 7 + Af, Av = At + Af
            {3, true, 0x80, 0x80, 0x80, 0x20, {232, 132, 82, 0x80}},  // HIGHLIGHT2: Av = At
        };
        for (u32 i = 0; i < std::size(cases); ++i) {
            s.function = cases[i].function, s.tcc = cases[i].tcc;
            sc.set(s);
            sc.sprite(float(i), 0, float(i + 1), 1, cases[i].r, cases[i].g, cases[i].b, cases[i].a);
        }
        std::vector<u32> f;
        run_scene(sc, f);
        const char* const names[] = {"MODULATE", "DECAL", "HIGHLIGHT", "HIGHLIGHT2"};
        for (u32 i = 0; i < std::size(cases); ++i) {
            const model::Rgba p = model::unpack(at(f, 8, i, 0));
            expect(p == cases[i].expect,
                   std::format("texture function {} with TCC {} gives ({}, {}, {}, {})", names[cases[i].function],
                               cases[i].tcc ? "on" : "off", cases[i].expect.r, cases[i].expect.g, cases[i].expect.b,
                               cases[i].expect.a),
                   std::format("got ({}, {}, {}, {})", p.r, p.g, p.b, p.a));
        }
    }

    // ---- CLUT textures: PSMT8 and PSMT4, palette entries, TEXA alpha rules ----
    {
        Scene sc(16, 4);
        const u8 indexes8[4] = {0, 1, 2, 255};
        sc.texture(1, 4, 1, psm::T8, indexes8, 4);
        std::vector<u32> palette(256);
        for (u32 i = 0; i < 256; ++i) palette[i] = word(i, 255 - i, i / 2, 0x80);
        palette[255] = word(7, 8, 9, 0x70);
        sc.palette(1, 256, psm::CT32, palette.data(), palette.size() * 4);
        const u8 nibbles[2] = {0x10, 0x32}; // indexes 0, 1, 2, 3
        sc.texture(2, 4, 1, psm::T4, nibbles, 2);
        std::vector<u32> palette16(16);
        for (u32 i = 0; i < 16; ++i) palette16[i] = word(i * 10, i * 5, i, 0x80);
        sc.palette(2, 16, psm::CT32, palette16.data(), palette16.size() * 4);
        const u16 colours16[2] = {u16(0x7C00 | 0x8000), u16(0x001F)}; // blue with the alpha bit, red without
        sc.palette(3, 2, psm::CT16, colours16, 4);
        const u8 index2[2] = {0, 1};
        sc.texture(3, 2, 1, psm::T8, index2, 2);
        s = sc.base();
        s.textured = true, s.function = 1, s.ta0 = 0x10, s.ta1 = 0x60;
        s.texture = 1, s.palette = 1;
        sc.set(s);
        sc.sprite(0, 0, 4, 1, 0x80, 0x80, 0x80, 0x80);
        s.texture = 2, s.palette = 2;
        sc.set(s);
        sc.sprite(0, 1, 4, 2, 0x80, 0x80, 0x80, 0x80);
        s.texture = 3, s.palette = 3;
        sc.set(s);
        sc.sprite(0, 2, 2, 3, 0x80, 0x80, 0x80, 0x80);
        const u16 upper[2] = {0x03e0, 0xffff};
        sc.upload(Kind::Palette, 3, 240, 0, 2, 1, psm::CT16, colours16, sizeof(colours16));
        sc.upload(Kind::Palette, 3, 496, 0, 2, 1, psm::CT16, upper, sizeof(upper));
        s.texture = 2, s.clut_offset = 31 * 16;
        sc.set(s);
        sc.sprite(0, 3, 4, 4, 128, 128, 128, 128);
        s.clut_offset = 15 * 16;
        sc.set(s);
        sc.sprite(4, 3, 8, 4, 128, 128, 128, 128);
        std::vector<u32> f;
        run_scene(sc, f);
        expect(at(f, 16, 0, 0) == palette[0] && at(f, 16, 1, 0) == palette[1] && at(f, 16, 2, 0) == palette[2] &&
                   at(f, 16, 3, 0) == palette[255],
               "a PSMT8 texture looks its indexes up in the 256-entry palette", hex8(at(f, 16, 3, 0)));
        expect(at(f, 16, 0, 1) == palette16[0] && at(f, 16, 1, 1) == palette16[1] && at(f, 16, 2, 1) == palette16[2] &&
                   at(f, 16, 3, 1) == palette16[3],
               "a PSMT4 texture unpacks its nibbles (low nibble first) and looks them up in a 16-entry palette");
        expect(at(f, 16, 0, 2) == word(0, 0, 248, 0x60) && at(f, 16, 1, 2) == word(248, 0, 0, 0x10),
               "a PSMCT16 palette entry's alpha bit chooses TEXA's TA1 or TA0 and the 5-bit colours expand by 3 bits",
               std::format("{} {}", hex8(at(f, 16, 0, 2)), hex8(at(f, 16, 1, 2))));
        expect(at(f, 16, 0, 3) == word(0, 248, 0, 0x10) && at(f, 16, 1, 3) == word(248, 248, 248, 0x60) &&
               at(f, 16, 4, 3) == at(f, 16, 0, 2) && at(f, 16, 5, 3) == at(f, 16, 1, 2),
               "CSA 31 and CSA 15 select independent banks of a CT16 palette");
    }

    // ---- a 256-entry palette in CSM1 order (entries 8..15 and 16..23 swapped in each group of 32) ----
    {
        Scene sc(8, 1);
        std::vector<u32> logical(256), stored(256);
        for (u32 i = 0; i < 256; ++i) logical[i] = word(i, 255 - i, (i * 3) & 255, 0x80);
        for (u32 k = 0; k < 256; ++k) stored[k] = logical[(k & 0xE7u) | ((k & 0x08u) << 1) | ((k & 0x10u) >> 1)];
        const u8 indexes[8] = {0, 7, 8, 15, 16, 23, 24, 255};
        sc.texture(1, 8, 1, psm::T8, indexes, 8);
        {
            Command c;
            c.op = Cmd::CreatePalette;
            c.handle = 1, c.a = 256, c.c = psm::CT32;
            sc.list.add(c);
        }
        sc.upload(Kind::Palette, 1, 0, 0, 256, 1, psm::CT32 | graphics::kCsm1, stored.data(), stored.size() * 4);
        s = sc.base();
        s.textured = true, s.function = 1, s.texture = 1, s.palette = 1;
        sc.set(s);
        sc.sprite(0, 0, 8, 1, 0x80, 0x80, 0x80, 0x80);
        std::vector<u32> f;
        run_scene(sc, f);
        bool ok = true;
        for (u32 x = 0; x < 8; ++x) ok &= at(f, 8, x, 0) == logical[indexes[x]];
        expect(
            ok,
            "a 256-entry palette uploaded in CSM1 order is un-swizzled: logical entries 8 and 16 are stored swapped");
    }

    // ---- texture addressing and the bilinear filter ----
    {
        Scene sc(16, 4);
        const u32 t[4] = {word(10, 0, 0, 0x80), word(20, 0, 0, 0x80), word(30, 0, 0, 0x80), word(40, 0, 0, 0x80)};
        sc.texture(1, 4, 1, psm::CT32, t, 16);
        s = sc.base();
        s.textured = true, s.texture = 1, s.function = 1;
        s.wrap_s = 0; // REPEAT
        sc.set(s);
        sc.sprite(0, 0, 8, 1, 0x80, 0x80, 0x80, 0x80, 0, 0, 0, 2, 1); // two repeats of the 4 texels over 8 pixels
        s.wrap_s = 1;                                                 // CLAMP
        sc.set(s);
        sc.sprite(0, 1, 8, 2, 0x80, 0x80, 0x80, 0x80, 0, -0.5f, 0, 1.5f,
                  1);                                   // from before the left edge to past the right
        s.wrap_s = 2, s.region[0] = 1, s.region[1] = 2; // REGION_CLAMP to texels 1..2
        sc.set(s);
        sc.sprite(0, 2, 4, 3, 0x80, 0x80, 0x80, 0x80);
        s.wrap_s = 0, s.bilinear = true; // REPEAT, bilinear
        sc.set(s);
        sc.sprite(0, 3, 8, 4, 0x80, 0x80, 0x80, 0x80);
        std::vector<u32> f;
        run_scene(sc, f);
        bool repeat = true;
        for (u32 x = 0; x < 8; ++x) repeat &= model::unpack(at(f, 16, x, 0)).r == int(10 * (1 + (x % 4)));
        expect(repeat, "REPEAT addressing wraps the texel coordinate");
        expect(model::unpack(at(f, 16, 0, 1)).r == 10 && model::unpack(at(f, 16, 1, 1)).r == 10 &&
                   model::unpack(at(f, 16, 7, 1)).r == 40,
               "CLAMP addressing holds the edge texel outside the texture");
        expect(model::unpack(at(f, 16, 0, 2)).r == 20 && model::unpack(at(f, 16, 3, 2)).r == 30,
               "REGION_CLAMP addressing clamps to MINU..MAXU",
               std::format("{} {}", model::unpack(at(f, 16, 0, 2)).r, model::unpack(at(f, 16, 3, 2)).r));
        expect(model::unpack(at(f, 16, 2, 3)).r > 10 && model::unpack(at(f, 16, 2, 3)).r < 40,
               "the bilinear filter blends neighbouring texels");
    }

    // ---- fog ----
    {
        Scene sc(8, 8);
        s = sc.base();
        s.fog = true, s.fog_colour[0] = 200, s.fog_colour[1] = 100, s.fog_colour[2] = 0;
        sc.set(s);
        Vertex v[2];
        v[0].x = 0, v[0].y = 0, v[1].x = 1, v[1].y = 1;
        for (Vertex& q : v) q.r = 100, q.g = 100, q.b = 100, q.a = 0x80, q.fog = 0x40;
        sc.list.draw(Prim::Sprite, v, 2);
        for (Vertex& q : v) q.x += 1, q.fog = 0;
        sc.list.draw(Prim::Sprite, v, 2);
        for (Vertex& q : v) q.x += 1, q.fog = 255;
        sc.list.draw(Prim::Sprite, v, 2);
        std::vector<u32> f;
        run_scene(sc, f);
        const model::Rgba a = model::unpack(at(f, 8, 0, 0)), b = model::unpack(at(f, 8, 1, 0)),
                          c = model::unpack(at(f, 8, 2, 0));
        expect(a.r == 175 && a.g == 100 && a.b == 25, "fog interpolates with weights 64 and 192",
               std::format("{} {} {}", a.r, a.g, a.b));
        expect(b.r == 200 && b.g == 100 && b.b == 0, "zero fog coefficient returns the distant colour",
               std::format("{} {} {}", b.r, b.g, b.b));
        expect(c.r == 100 && c.g == 100 && c.b == 99, "maximum fog coefficient leaves one part in 256 of the distant colour",
               std::format("{} {} {}", c.r, c.g, c.b));
    }

    // ---- 16-bit and 24-bit frame buffers, FBA, PABE ----
    {
        Scene sc(8, 8, psm::CT16);
        s = sc.base();
        sc.set(s);
        sc.sprite(0, 0, 1, 1, 255, 130, 7, 0xFF);
        std::vector<u32> f;
        run_scene(sc, f);
        expect(at(f, 8, 0, 0) == word(0xF8, 0x80, 0x00, 0x80),
               "a PSMCT16 frame buffer keeps the high 5 bits of each colour and one bit of alpha",
               hex8(at(f, 8, 0, 0)));
    }
    {
        Scene sc(8, 8);
        s = sc.base();
        sc.fill(1, word(10, 10, 10, 0x10));
        s.fba = true;
        sc.set(s);
        sc.sprite(0, 0, 1, 1, 50, 60, 70, 0x20);
        s.fba = false, s.blend = true, s.alpha_blend_per_pixel = true; // PABE: only fragments with alpha bit 7 blend
        sc.set(s);
        sc.sprite(1, 0, 2, 1, 200, 200, 200, 0x7F); // alpha below 0x80: replaces
        sc.sprite(2, 0, 3, 1, 200, 200, 200, 0x80); // blends: alpha 0x80 is the source
        std::vector<u32> f;
        run_scene(sc, f);
        expect(at(f, 8, 0, 0) == word(50, 60, 70, 0xA0), "FBA forces the alpha MSB of the written pixel",
               hex8(at(f, 8, 0, 0)));
        expect(at(f, 8, 1, 0) == word(200, 200, 200, 0x7F),
               "PABE: a fragment whose alpha MSB is clear is written unblended", hex8(at(f, 8, 1, 0)));
    }
    {
        Scene sc(8, 8);
        s = sc.base();
        sc.fill(1, word(0, 0, 0, 0x00));
        s.dest_alpha_test = true, s.dest_alpha_method = 1; // DATM: pass where the destination alpha MSB is 1
        sc.set(s);
        const u32 ones = word(0, 0, 0, 0x80);
        sc.upload(Kind::Target, 1, 4, 0, 1, 1, psm::CT32, &ones, 4);
        sc.sprite(3, 0, 5, 1, 9, 9, 9, 0x10);
        std::vector<u32> f;
        run_scene(sc, f);
        expect(at(f, 8, 3, 0) == 0 && at(f, 8, 4, 0) == word(9, 9, 9, 0x10),
               "the destination alpha test (DATM 1) draws only where the buffer's alpha MSB is set");
    }

    {
        Scene sc(4, 2, psm::CT24, psm::Z24);
        sc.fill(1, 0xa0000000);
        sc.fill(2, 0xee000001);
        s = sc.base();
        s.dest_alpha_test = true;
        s.depth_test = true, s.depth_method = 3, s.depth_mask = false;
        for (u32 x = 0; x < 2; ++x) {
            s.dest_alpha_method = u8(x);
            sc.set(s);
            sc.sprite(float(x), 0, float(x + 1), 1, 17, 34, 51, 255, 2);
        }
        const u8 rgb[] = {1, 2, 3};
        sc.upload(Kind::Target, 1, 2, 0, 1, 1, psm::CT24, rgb, sizeof(rgb));
        std::vector<u32> f, d;
        expect(run_scene(sc, f, &d) && f[0] == 0xa0332211 && f[1] == f[0] && f[2] == 0xa0030201 &&
               d[0] == 0xee000002 && d[1] == d[0], "24-bit colour and depth preserve the high byte, and both DATE modes pass");
    }
    {
        Scene sc(4, 2, psm::CT16);
        s = sc.base();
        s.alpha_test = true, s.alpha_method = 0, s.alpha_fail = 3;
        s.dither = true, s.dimx = 0x24; // offsets -4, +2
        sc.set(s);
        sc.sprite(0, 0, 2, 1, 7, 7, 7, 128);
        std::vector<u32> f;
        expect(run_scene(sc, f) && f[0] == 0x80000000u && f[1] == 0x80080808u,
               "16-bit RGB_ONLY writes the alpha bit and dithering precedes quantisation");
    }
    {
        Scene sc(8, 4);
        const u16 opaque_black = 0x8000;
        sc.texture(1, 1, 1, psm::CT16, &opaque_black, 2);
        const u32 white = ~0u;
        sc.texture(2, 1, 1, psm::CT32, &white, 4);
        s = sc.base();
        s.textured = true, s.texture = 1, s.function = 1, s.aem = true, s.ta1 = 67;
        sc.set(s);
        sc.sprite(0, 0, 1, 1, 255, 255, 255, 255);
        s.texture = 2, s.function = 0, s.colour_clamp = false;
        sc.set(s);
        sc.sprite(1, 0, 2, 1, 255, 255, 255, 255);
        s = sc.base();
        s.scissor[1] = s.scissor[3] = 0;
        sc.set(s);
        sc.sprite(0, 0, 7, 4, 1, 2, 3, 4);
        s = sc.base();
        s.textured = true, s.texture = 1, s.function = 1, s.aem = true, s.ta1 = 67;
        sc.set(s);
        sc.sprite(2, 0, 3, 1, 128, 128, 128, 128);
        s = sc.base();
        sc.set(s);
        sc.sprite(3.25f, 0.25f, 4.25f, 1.25f, 9, 8, 7, 6);
        Vertex point;
        point.x = 5.75f, point.y = 1.75f, point.r = 50;
        sc.list.draw(Prim::Point, &point, 1);
        std::vector<u32> f;
        const bool ok = run_scene(sc, f);
        expect(ok && f[0] == word(1,2,3,4) && f[1] == white && f[2] == word(0,0,0,67),
               "one-pixel scissor, texture saturation with COLCLAMP clear, and opaque black TEXA");
        expect(ok && at(f,8,4,1) == word(9,8,7,6) && at(f,8,3,0) == 0 && at(f,8,6,2) == 50,
               "fractional sprite edges and points use integer pixel centres");
    }
    {
        Scene sc(4, 1);
        sc.fill(1, 0x87654321);
        Command clear;
        clear.op = Cmd::Clear;
        clear.b = 2, clear.c = 0xfedcba98, clear.d = 2;
        sc.list.add(clear);
        std::vector<u32> f, d;
        expect(run_scene(sc, f, &d) && d[3] == clear.c && f[0] == 0x87654321,
               "a depth-only clear preserves all 32 depth bits without a colour target");
        expect(!g_renderer->read_target(1, UINT32_MAX, 0, 2, 1, f), "readback rejects an overflowing source rectangle");
    }

    {
        Scene sc(8, 2);
        const u32 texels[] = {0, 255, 31, 96};
        sc.texture(1, 2, 2, psm::CT32, texels, sizeof(texels));
        s = sc.base();
        s.textured = true, s.texture = 1, s.function = 1, s.bilinear = true;
        sc.set(s);
        sc.sprite(0, 0, 1, 1, 128,128,128,128, 0, 0.36f,0.43f,0.36f,0.43f);
        s.bilinear = false;
        sc.set(s);
        sc.sprite(1, 0, 2, 1, 128,128,128,128, 0, 0.4995f,0,0.4995f,0);
        std::vector<u32> f;
        // U = 11/16 and V = 13/16 before the half-texel offset. Horizontal results are 47 and 43.
        expect(run_scene(sc, f) && f[0] == 45 && f[1] == 0,
               "bilinear truncates each interpolation and point filtering respects a coordinate below the texel boundary");
    }
    {
        Scene sc(8, 1);
        sc.fill(1, 0xab000000);
        std::vector<u32> pal(256);
        for (u32 i = 0; i < pal.size(); ++i) pal[i] = i;
        sc.palette(1, 256, psm::CT32, pal.data(), pal.size() * 4);
        s = sc.base();
        s.textured = true, s.texture = 1, s.texture_is_target = true, s.palette = 1, s.function = 1;
        const u32 modes[] = {psm::T8H, psm::T4HL, psm::T4HH};
        for (u32 i = 0; i < 3; ++i) {
            s.target_texture_psm = modes[i];
            sc.set(s);
            sc.sprite(float(i), 0, float(i + 1), 1, 128,128,128,128, 0, 0.875f,0,0.875f,0);
        }
        std::vector<u32> f;
        expect(run_scene(sc, f) && f[0] == 0xab && f[1] == 0xb && f[2] == 0xa,
               "target feedback looks up high-byte and high-nibble indexes in the palette");
    }

    {
        Scene sc(64, 32);
        std::vector<u32> words(64 * 32), pal(256), f;
        for (u32 i = 0; i < pal.size(); ++i) pal[i] = i;
        sc.palette(1, 256, psm::CT32, pal.data(), pal.size() * 4);
        words[16 * 64 + 32] = 0x80402010;
        words[16 * 64 + 36] = 0xb0000000;
        words[16 * 64] = 0xfc000000;
        sc.upload(Kind::Target, 2, 0, 0, 64, 32, psm::CT32, words.data(), words.size() * 4);
        s = sc.base();
        s.depth = 0, s.textured = true, s.texture = 2, s.texture_is_target = true, s.function = 1;
        s.target_texture_psm = psm::CT32;
        sc.set(s);
        sc.sprite(0, 0, 1, 1, 128, 128, 128, 128);
        s.palette = 1, s.target_texture_psm = psm::T8;
        s.target_texture_size[0] = 128, s.target_texture_size[1] = 64;
        sc.set(s);
        sc.sprite(1, 0, 2, 1, 128, 128, 128, 128, 0, 8.0f / 128, 0);
        s.target_texture_psm = psm::T4, s.target_texture_size[1] = 128;
        sc.set(s);
        sc.sprite(2, 0, 3, 1, 128, 128, 128, 128, 0, 24.0f / 128, 2.0f / 128);
        // CT16S (40,0) is the upper half of the first word of block 16, Z32 (0,16).
        s.target_texture_psm = psm::CT16S, s.ta1 = 0x80;
        s.target_texture_size[0] = s.target_texture_size[1] = 64;
        sc.set(s);
        sc.sprite(3, 0, 4, 1, 128, 128, 128, 128, 0, 40.0f / 64, 0);
        expect(run_scene(sc, f) && f[0] == 0x80402010 && f[1] == 0x40 && f[2] == 11 && f[3] == word(0, 0, 248, 0x80),
               "CT32, T8, T4 and CT16S views find the right words of a live Z32 page");
    }

    {
        Scene sc(8, 8);
        s = sc.base();
        s.gouraud = false;
        sc.set(s);
        graphics::MeshTransform t;
        t.projection = 2, t.raster_w = t.raster_h = 8, t.near_plane = 1, t.far_plane = 10;
        t.lit = 1, t.ambient[3] = 1, t.light_direction[0][2] = 1, t.light_colour[0][0] = 1;
        Vertex tri[3];
        tri[1].x = 1, tri[2].y = 1;
        for (auto& v : tri) v.z = 2;
        const float normals[] = {0,0,1, 0,0,1, 0,0,-1};
        sc.list.draw_mesh(tri, 3, t, normals);
        std::vector<u32> f;
        expect(run_scene(sc, f) && f[0] == 128 && at(f,8,2,2) == 128,
               "flat mesh shading takes the last vertex colour after directional lighting");
    }

    {
        Scene sc(2, 1, psm::CT32, psm::Z16);
        sc.fill(2, 0x801f);
        s = sc.base();
        s.depth = 0, s.textured = true, s.texture = 2, s.texture_is_target = true, s.function = 1;
        s.ta1 = 90;
        sc.set(s);
        sc.sprite(0, 0, 2, 1, 128,128,128,128);
        std::vector<u32> f;
        expect(run_scene(sc, f) && f[0] == word(248,0,0,90), "16-bit depth sampled as colour expands the packed word");
        Scene clamp(2, 1, psm::CT32, psm::Z16);
        s = clamp.base();
        s.depth_test = true, s.depth_method = 3, s.depth_mask = false;
        clamp.set(s);
        clamp.sprite(0,0,2,1, 1,0,0,0, 65536);
        clamp.sprite(0,0,2,1, 2,0,0,0, 65537);
        std::vector<u32> d;
        expect(run_scene(clamp, f, &d) && f[0] == 1 && d[0] == 65535,
               "incoming depth saturates to the target precision before a strict greater-than test");
    }

    // ---- a sweep of random states against the exact model (the GPU against src/render/gs.h) ----
    for (const u32 format : {psm::CT32, psm::CT24, psm::CT16}) {
        Scene sc(64, 64, format, format == psm::CT16 ? psm::Z16 : format == psm::CT24 ? psm::Z24 : psm::Z32);
        sc.list.pool.reserve(64 * 64 * 8);
        u64 rng = 0x9E3779B97F4A7C15ull ^ format;
        const auto next = [&] {
            rng = rng * 6364136223846793005ull + 1442695040888963407ull;
            return u32(rng >> 33);
        };
        const u32 cases = 64 * 64;
        std::vector<u32> old_fb(cases), old_z(cases);
        const u32 zpsm = format == psm::CT16 ? psm::Z16 : format == psm::CT24 ? psm::Z24 : psm::Z32;
        const u32 zmask = format == psm::CT16 ? 0xFFFF : 0xFFFFFF; // the vertex depth is a float: 24 bits are exact
        for (u32 i = 0; i < cases; ++i) {
            old_fb[i] = next() ^ (next() << 16);
            if (format == psm::CT16) old_fb[i] = (old_fb[i] & 0xF8F8F8F8u) & ~0x7F000000u;
            old_z[i] = (next() ^ (next() << 16)) & zmask;
        }
        sc.upload(Kind::Target, 1, 0, 0, 64, 64, psm::CT32, old_fb.data(), old_fb.size() * 4);
        sc.upload(Kind::Target, 2, 0, 0, 64, 64, psm::CT32, old_z.data(), old_z.size() * 4);
        std::vector<model::Result> expected(cases);
        for (u32 i = 0; i < cases; ++i) {
            GsState st = sc.base();
            st.blend = next() & 1;
            st.blend_a = u8(next() % 3), st.blend_b = u8(next() % 3), st.blend_c = u8(next() % 3),
            st.blend_d = u8(next() % 3);
            st.blend_fix = u8(next());
            st.alpha_test = next() % 3 == 0;
            st.alpha_method = u8(next() % 8), st.alpha_ref = u8(next()), st.alpha_fail = u8(next() % 4);
            st.dest_alpha_test = next() % 4 == 0;
            st.dest_alpha_method = u8(next() & 1);
            st.depth_test = next() % 4 != 0;
            st.depth_method = u8(next() % 4);
            st.depth_mask = next() % 4 == 0;
            st.colour_clamp = next() % 5 != 0;
            st.alpha_blend_per_pixel = next() % 4 == 0;
            st.fba = next() % 4 == 0;
            st.fog = next() % 4 == 0;
            for (u8& c : st.fog_colour) c = u8(next());
            const u32 masks[] = {0, 0, 0, 0xFF000000u, 0x00FFFFFFu, 0x00FF00FFu, 0xF0F0F0F0u};
            st.frame_mask = masks[next() % 7];
            Vertex v[2];
            const u32 x = i % 64, y = i / 64;
            v[0].x = float(x), v[0].y = float(y), v[1].x = float(x + 1), v[1].y = float(y + 1);
            const u32 cr = next() & 255, cg = next() & 255, cb = next() & 255, ca = next() & 255, cz = next() & zmask,
                      fg = next() & 255;
            for (Vertex& q : v)
                q.r = float(cr), q.g = float(cg), q.b = float(cb), q.a = float(ca), q.z = float(cz), q.fog = float(fg);
            sc.set(st);
            sc.list.draw(Prim::Sprite, v, 2);
            // The model's side.
            const render::DrawConstants k = render::make_constants(st, nullptr, 0, 64, 64, format, zpsm, true);
            model::Rgba c{int(cr), int(cg), int(cb), int(ca)};
            if (st.fog) c = model::fog(c, int(fg), k.fogcol);
            expected[i] = model::pixel(k, c, cz, old_fb[i], old_z[i]);
        }
        std::vector<u32> f, d;
        const bool ok = run_scene(sc, f, &d);
        u32 bad = 0, first_bad = ~0u;
        for (u32 i = 0; ok && i < cases; ++i)
            if (f[i] != expected[i].fb || d[i] != expected[i].z) {
                if (first_bad == ~0u) first_bad = i;
                ++bad;
            }
        expect(ok && bad == 0,
               std::format("the GPU matches the exact model on {} random states and fragments ({} frame buffer)", cases,
                           format == psm::CT32   ? "PSMCT32"
                           : format == psm::CT24 ? "PSMCT24"
                                                 : "PSMCT16"),
               ok ? std::format("{} differ; first: case {} got fb {} z {} want fb {} z {}", bad, first_bad,
                                first_bad == ~0u ? "" : hex8(f[first_bad]), first_bad == ~0u ? 0 : d[first_bad],
                                first_bad == ~0u ? "" : hex8(expected[first_bad].fb),
                                first_bad == ~0u ? 0 : expected[first_bad].z)
                  : "the scene did not read back");
    }

    // ---- reinterpretation: a render target sampled as a texture ----
    {
        Scene sc(8, 8);
        s = sc.base();
        sc.fill(1, word(0, 0, 0, 0x80));
        sc.set(s);
        sc.sprite(0, 0, 4, 4, 11, 22, 33, 0x80);
        Command c;
        c.op = Cmd::CreateTarget;
        c.handle = 3, c.a = 8, c.b = 8, c.c = psm::CT32;
        sc.list.add(c);
        s.frame = 3, s.depth = 0, s.textured = true, s.texture = 1, s.texture_is_target = true, s.function = 1;
        sc.set(s);
        sc.sprite(0, 0, 8, 8, 0x80, 0x80, 0x80,
                  0x80); // copies target 1 into target 3 (a frame buffer read as a texture)
        std::vector<u32> f, g;
        const bool ok = run_scene(sc, f) && g_renderer->read_target(3, 0, 0, 8, 8, g);
        expect(ok && at(g, 8, 1, 1) == word(11, 22, 33, 0x80) && at(g, 8, 6, 6) == word(0, 0, 0, 0x80),
               "a render target can be sampled as a texture by a draw into another target");
        // A camera texture raster smaller than its target (G-RW-CAMTEX): the texture is the raster's size at the target's
        // top left corner, so coordinates 0 to 1 span the 4 x 4 block, not the whole 8 x 8 target.
        Scene sk(8, 8);
        s = sk.base();
        sk.fill(1, word(0, 0, 0, 0x80));
        sk.set(s);
        sk.sprite(0, 0, 4, 4, 11, 22, 33, 0x80);
        Command ck;
        ck.op = Cmd::CreateTarget;
        ck.handle = 3, ck.a = 8, ck.b = 8, ck.c = psm::CT32;
        sk.list.add(ck);
        s.frame = 3, s.depth = 0, s.textured = true, s.texture = 1, s.texture_is_target = true, s.function = 1;
        s.target_texture_size[0] = s.target_texture_size[1] = 4;
        sk.set(s);
        sk.sprite(0, 0, 8, 8, 0x80, 0x80, 0x80, 0x80);
        std::vector<u32> fk, gk;
        const bool okk = run_scene(sk, fk) && g_renderer->read_target(3, 0, 0, 8, 8, gk);
        expect(okk && at(gk, 8, 1, 1) == word(11, 22, 33, 0x80) && at(gk, 8, 6, 6) == word(11, 22, 33, 0x80),
               "a render target read as a smaller texture maps coordinates 0 to 1 onto that size at its top left corner");
        // The same target as the draw's own destination goes through a copy.
        Scene sd(8, 8);
        s = sd.base();
        sd.fill(1, word(5, 6, 7, 0x80));
        s.textured = true, s.texture = 1, s.texture_is_target = true, s.function = 1;
        sd.set(s);
        sd.sprite(0, 0, 8, 8, 0x80, 0x80, 0x80, 0x80);
        std::vector<u32> h;
        run_scene(sd, h);
        expect(at(h, 8, 3, 3) == word(5, 6, 7, 0x80), "a draw that samples its own destination reads a copy of it");
    }

    // ---- the presentation pass and the PNG writer ----
    {
        Scene sc(8, 8);
        s = sc.base();
        sc.fill(1, word(0, 0, 0, 0x80));
        sc.set(s);
        sc.sprite(0, 0, 4, 8, 255, 128, 64, 0x80);
        std::vector<u32> f;
        run_scene(sc, f);
        std::vector<u8> rgba;
        const bool ok = g_renderer->present_image(1, 0, 0, 8, 8, 8, 8, rgba);
        expect(ok && rgba.size() == 8 * 8 * 4 && rgba[0] == 255 && rgba[1] == 128 && rgba[2] == 64 && rgba[3] == 255 &&
                   rgba[7 * 4] == 0 && rgba[7 * 4 + 3] == 255,
               "the presentation pass at 1:1 gives the buffer's colours with the alpha dropped");
        std::vector<u8> tall;
        const bool stretched = g_renderer->present_image(1, 0, 0, 8, 8, 8, 6, tall); // 4:3 of the width
        expect(stretched && tall.size() == 8 * 6 * 4 && tall[0] == 255 && tall[7 * 4] == 0,
               "the presentation pass stretches the display area to the output size (bilinear, 4:3)");
        const fs::path png = paths.local / "scratch_render_selftest.png";
        std::string why;
        const bool wrote = ok && render::write_png(png, 8, 8, rgba.data(), why);
        bool png_ok = false;
        if (wrote) {
            const auto bytes = read_file(png);
            png_ok = bytes.size() > 40 && bytes[0] == 0x89 && bytes[1] == 'P' && bytes[2] == 'N' && bytes[3] == 'G';
            std::error_code ec;
            fs::remove(png, ec);
        }
        expect(png_ok, "write_png writes a PNG file (stb_image_write)", why);
    }

    // ---- the GS's memory layouts: the 4-bit and 8-bit rasters (R-REINTERPRET-T4, R-REINTERPRET-T8) ----
    {
        // The game's own font code (0x003b3f90) writes a 32 x 32 glyph through the table at 0x006a28f0: the nibble of
        // texel (x, y) is T[y >> 2 & 1][y & 3][x & 15] + (x >> 4) * 32 + (y >> 2) * 128. It is the PSMT4 layout seen
        // through a 16 x 16 PSMCT16 upload, so unswizzling a buffer written that way must give the glyph back.
        static const u32 kTable[64] = {0x00040000, 0x000c0008, 0x00140010, 0x001c0018, 0x00060002, 0x000e000a, 0x00160012, 0x001e001a, 0x00440040, 0x004c0048, 0x00540050, 0x005c0058, 0x00460042, 0x004e004a, 0x00560052, 0x005e005a, 0x00150011, 0x001d0019, 0x00050001, 0x000d0009, 0x00170013, 0x001f001b, 0x00070003, 0x000f000b, 0x00550051, 0x005d0059, 0x00450041, 0x004d0049, 0x00570053, 0x005f005b, 0x00470043, 0x004f004b, 0x00140010, 0x001c0018, 0x00040000, 0x000c0008, 0x00160012, 0x001e001a, 0x00060002, 0x000e000a, 0x00540050, 0x005c0058, 0x00440040, 0x004c0048, 0x00560052, 0x005e005a, 0x00460042, 0x004e004a, 0x00050001, 0x000d0009, 0x00150011, 0x001d0019, 0x00070003, 0x000f000b, 0x00170013, 0x001f001b, 0x00450041, 0x004d0049, 0x00550051, 0x005d0059, 0x00470043, 0x004f004b, 0x00570053, 0x005f005b};
        std::vector<u8> glyph(32 * 32), swizzled(512, 0);
        for (u32 y = 0; y < 32; ++y)
            for (u32 x = 0; x < 32; ++x) {
                const u8 v = static_cast<u8>((x * 7 + y * 3 + (x >> 3) * 5 + (y >> 2)) & 15);
                glyph[y * 32 + x] = v;
                const u32 half = ((y >> 2) & 1) * 64 + (y & 3) * 16 + (x & 15);
                const u32 nibble = (kTable[half / 2] >> (half & 1) * 16 & 0xFFFF) + (x >> 4) * 32 + (y >> 2) * 128;
                swizzled[nibble / 2] = static_cast<u8>(swizzled[nibble / 2] | v << (nibble & 1) * 4);
            }
        std::vector<u8> linear;
        render::gs_layout::unswizzle(psm::T4, 32, 32, swizzled.data(), swizzled.size(), linear);
        bool same = linear.size() == 512;
        for (u32 i = 0; same && i < 1024; ++i) same = ((linear[i / 2] >> (i & 1) * 4) & 15) == glyph[i];
        expect(same, "a 32 x 32 PSMT4 raster written through the game's font table is unswizzled to the glyph (1,024 texels)");

        // Every texel of an image has its own byte of the upload, across pages: a bijection for both formats.
        const auto bijection = [](bool t4, u32 w, u32 h) {
            namespace gl = render::gs_layout;
            std::vector<u8> seen(size_t{w} * h, 0);
            for (u32 y = 0; y < h; ++y)
                for (u32 x = 0; x < w; ++x) {
                    const u32 nibble = t4 ? gl::t4_nibble(x, y, (w + 127) / 128) : 0;
                    const size_t key = t4 ? gl::ct16_offset(nibble >> 1, w / 2) * 2 + (nibble & 1)
                                          : gl::ct32_offset(gl::t8_byte(x, y, (w + 127) / 128), w / 2);
                    if (key >= seen.size() || seen[key]) return false;
                    seen[key] = 1;
                }
            return true;
        };
        expect(bijection(true, 256, 128) && bijection(true, 64, 64) && bijection(true, 512, 256),
               "PSMT4 texels map one to one onto the nibbles of the half-size PSMCT16 upload (64 x 64, 256 x 128, 512 x 256)");
        expect(bijection(false, 256, 128) && bijection(false, 64, 64) && bijection(false, 512, 512),
               "PSMT8 texels map one to one onto the bytes of the half-size PSMCT32 upload (64 x 64, 256 x 128, 512 x 512)");
        // ps2tek's PSMT8 block, rows 0 to 2 of the first column (recalled; UNVERIFIED beyond the layout being a
        // bijection of the upload).
        static const u8 kRows[3][16] = {{0, 4, 16, 20, 32, 36, 48, 52, 2, 6, 18, 22, 34, 38, 50, 54},
                                        {8, 12, 24, 28, 40, 44, 56, 60, 10, 14, 26, 30, 42, 46, 58, 62},
                                        {33, 37, 49, 53, 1, 5, 17, 21, 35, 39, 51, 55, 3, 7, 19, 23}};
        bool rows = true;
        for (u32 y = 0; y < 3; ++y)
            for (u32 x = 0; x < 16; ++x) rows &= render::gs_layout::t8_byte(x, y, 1) == kRows[y][x];
        expect(rows, "the PSMT8 column layout matches ps2tek's first three rows (recalled)");
    }

    // ---- a test card, written as a screenshot for the eye (data/local/screenshots/render_testcard.png) ----
    {
        Scene sc(640, 448);
        s = sc.base();
        sc.set(s);
        Vertex bg[4];
        const float tops[3] = {20, 20, 60}, bottoms[3] = {90, 60, 140};
        for (u32 i = 0; i < 4; ++i) {
            bg[i].x = (i & 1) ? 640.0f : 0.0f, bg[i].y = (i & 2) ? 448.0f : 0.0f;
            bg[i].r = (i & 2) ? bottoms[0] : tops[0], bg[i].g = (i & 2) ? bottoms[1] : tops[1],
            bg[i].b = (i & 2) ? bottoms[2] : tops[2];
            bg[i].a = 0x80;
        }
        sc.list.draw(Prim::TriangleStrip, bg, 4);
        std::vector<u32> checker(64);
        for (u32 i = 0; i < 64; ++i)
            checker[i] = ((i % 8 + i / 8) & 1) ? word(230, 230, 230, 0x80) : word(60, 60, 60, 0x80);
        sc.texture(1, 8, 8, psm::CT32, checker.data(), checker.size() * 4);
        std::vector<u8> indexes(256);
        std::vector<u32> rainbow(256);
        for (u32 i = 0; i < 256; ++i) {
            indexes[i] = u8(i);
            const float h = float(i) / 256.0f * 6.0f;
            const int k = int(h);
            const int up = int((h - float(k)) * 255.0f), down = 255 - up;
            const int rgb[6][3] = {{255, up, 0},   {down, 255, 0}, {0, 255, up},
                                   {0, down, 255}, {up, 0, 255},   {255, 0, down}};
            rainbow[i] = word(rgb[k % 6][0], rgb[k % 6][1], rgb[k % 6][2], 0x80);
        }
        sc.texture(2, 16, 16, psm::T8, indexes.data(), indexes.size());
        sc.palette(1, 256, psm::CT32, rainbow.data(), rainbow.size() * 4);
        s.textured = true, s.function = 1, s.texture = 1;
        sc.set(s);
        sc.sprite(32, 32, 160, 160, 0x80, 0x80, 0x80, 0x80);
        s.bilinear = true;
        sc.set(s);
        sc.sprite(192, 32, 320, 160, 0x80, 0x80, 0x80, 0x80);
        s.bilinear = false, s.texture = 2, s.palette = 1;
        sc.set(s);
        sc.sprite(352, 32, 480, 160, 0x80, 0x80, 0x80, 0x80);
        s.texture = 1, s.palette = 0, s.function = 0, s.wrap_s = s.wrap_t = 0; // MODULATE with a tint, repeated twice
        sc.set(s);
        sc.sprite(512, 32, 608, 160, 0xFF, 0x80, 0x40, 0x80, 0, 0, 0, 2, 2);
        // Alpha blending over the checkerboard: three overlapping discs.
        s = sc.base();
        s.textured = true, s.function = 1, s.texture = 1;
        sc.set(s);
        sc.sprite(32, 200, 288, 328, 0x80, 0x80, 0x80, 0x80, 0, 0, 0, 4, 2);
        s = sc.base();
        s.blend = true;
        sc.set(s);
        const float centres[3][2] = {{110, 250}, {170, 250}, {140, 290}};
        const float colours[3][3] = {{255, 40, 40}, {40, 255, 40}, {60, 60, 255}};
        for (u32 d = 0; d < 3; ++d) {
            Vertex fan[26];
            fan[0].x = centres[d][0], fan[0].y = centres[d][1];
            for (u32 i = 0; i <= 24; ++i) {
                const float a = float(i) * 6.2831853f / 24.0f;
                fan[i + 1].x = centres[d][0] + 54 * std::cos(a), fan[i + 1].y = centres[d][1] + 54 * std::sin(a);
            }
            for (Vertex& q : fan) q.r = colours[d][0], q.g = colours[d][1], q.b = colours[d][2], q.a = 0x50;
            sc.list.draw(Prim::TriangleFan, fan, 26);
        }
        // Additive glow and a Gouraud triangle.
        s = sc.base();
        s.blend = true, s.blend_a = 0, s.blend_b = 2, s.blend_c = 0, s.blend_d = 1;
        sc.set(s);
        for (u32 d = 0; d < 3; ++d) {
            Vertex tri[3];
            tri[0].x = 360.0f + 30 * d, tri[0].y = 210, tri[1].x = 440.0f + 30 * d, tri[1].y = 210,
            tri[2].x = 400.0f + 30 * d, tri[2].y = 320;
            for (u32 i = 0; i < 3; ++i)
                tri[i].a = 0x80, tri[i].r = tri[i].g = tri[i].b = 0, tri[i].r = (i == d % 3 ? 200.0f : 0.0f),
                tri[i].g = (i == (d + 1) % 3 ? 200.0f : 0.0f), tri[i].b = (i == (d + 2) % 3 ? 200.0f : 0.0f);
            sc.list.draw(Prim::Triangle, tri, 3);
        }
        // Fog: eight strips from no fog to full fog colour.
        s = sc.base();
        s.fog = true, s.fog_colour[0] = 255, s.fog_colour[1] = 230, s.fog_colour[2] = 120;
        sc.set(s);
        for (u32 i = 0; i < 8; ++i) {
            Vertex v[2];
            v[0].x = 32.0f + 72 * i, v[0].y = 360, v[1].x = 32.0f + 72 * i + 70, v[1].y = 410;
            for (Vertex& q : v) q.r = 40, q.g = 90, q.b = 200, q.a = 0x80, q.fog = float(255 - i * 36);
            sc.list.draw(Prim::Sprite, v, 2);
        }
        // Depth: two triangles that cross, the nearer one wins by the depth test.
        s = sc.base();
        s.depth_test = true, s.depth_method = 3, s.depth_mask = false;
        sc.set(s);
        Vertex t1[3], t2[3];
        for (Vertex& q : t1) q.r = 255, q.g = 200, q.b = 0, q.a = 0x80;
        for (Vertex& q : t2) q.r = 0, q.g = 220, q.b = 255, q.a = 0x80;
        t1[0].x = 500, t1[0].y = 210, t1[1].x = 620, t1[1].y = 230, t1[2].x = 520, t1[2].y = 330;
        t1[0].z = 1000, t1[1].z = 1000, t1[2].z = 9000;
        t2[0].x = 600, t2[0].y = 205, t2[1].x = 510, t2[1].y = 250, t2[2].x = 625, t2[2].y = 335;
        t2[0].z = 9000, t2[1].z = 9000, t2[2].z = 1000;
        sc.list.draw(Prim::Triangle, t1, 3);
        sc.list.draw(Prim::Triangle, t2, 3);
        std::vector<u32> f;
        const bool ok = run_scene(sc, f);
        // The tint spans 16 texels in 96 by 128 pixels. The truncated 1/6
        // step stays just below each X boundary. The 1/8 Y step is exact.
        u32 errors = 0;
        if (ok) for (u32 y = 0; y < 128; ++y)
            for (u32 x = 0; x < 96; ++x) {
                const u32 column = x ? (x - 1) / 6 : 0;
                const int expected = ((column + y / 8) & 1) ? 115 : 30;
                errors += model::unpack(at(f, 640, 512 + x, 32 + y)).b != expected;
            }
        expect(ok && !errors && at(f, 640, 5, 5) != at(f, 640, 5, 440) && model::unpack(at(f, 640, 36, 36)).r == 60,
               "the test card draws a gradient and samples the repeated sprite consistently across both triangles",
               std::format("{} wrong sprite pixels", errors));
        std::vector<u8> rgba;
        if (ok && g_renderer->present_image(1, 0, 0, 640, 448, 640, 480, rgba)) {
            std::error_code ec;
            fs::create_directories(paths.local / "screenshots", ec);
            std::string why;
            const bool wrote =
                render::write_png(paths.local / "screenshots" / "render_testcard.png", 640, 480, rgba.data(), why);
            expect(wrote, "the test card is written as data/local/screenshots/render_testcard.png", why);
        }
    }

    // ---- step 5: the VU1 equivalent of the PS2All transform (vu1_ps2all.hlsl) against its C++ model (vu1_model.h) ----
    {
        Scene sc(16, 16);
        GsState st = sc.base();
        st.depth_mask = false, st.depth_test = true, st.depth_method = 1; // depth writes on
        sc.set(st);
        graphics::MeshTransform t;
        t.raster_w = 16, t.raster_h = 16;
        t.z_scale = 1000, t.z_shift = -50, t.near_plane = 1, t.far_plane = 100;
        // A view matrix in RenderWare's form: the view window (here x / z and y / z from -1 to 1) mapped to 0 to 1, so
        // x' = 0.5 x + 0.5 z, y' = 0.5 y + 0.5 z, z' = z.
        t.model_view[0] = 0.5f, t.model_view[8] = 0.5f, t.model_view[5] = 0.5f, t.model_view[9] = 0.5f;
        t.colour_scale[0] = 0.5f, t.colour_scale[1] = 1.0f, t.colour_scale[2] = 0.25f;
        Vertex v[3];
        v[0].x = -5, v[0].y = -5, v[0].z = 10;
        v[1].x = 5, v[1].y = -5, v[1].z = 10;
        v[2].x = 0, v[2].y = 5, v[2].z = 10;
        for (Vertex& q : v) q.r = q.g = q.b = q.a = 128;
        sc.list.draw_mesh(v, 3, t);
        // A second mesh with a translation and a different z (camera space z 20): the model's depth and position.
        graphics::MeshTransform t2 = t;
        t2.model_view[12] = 4.0f, t2.model_view[13] = 0.0f, t2.model_view[14] = 10.0f; // translate by (4, 0, 10)
        sc.list.draw_mesh(v, 3, t2);
        std::vector<u32> f, d;
        const bool ok = run_scene(sc, f, &d);
        expect(ok, "a DrawMesh renders through the VU1 equivalent vertex shader");
        if (ok) {
            const auto a = render::vu1::ps2all_transform(t, v[0].x, v[0].y, v[0].z);
            const auto b = render::vu1::ps2all_transform(t, v[1].x, v[1].y, v[1].z);
            const auto c2 = render::vu1::ps2all_transform(t, v[2].x, v[2].y, v[2].z);
            const bool model_ok = std::abs(a.x - 4) < 1e-4f && std::abs(a.y - 4) < 1e-4f && std::abs(b.x - 12) < 1e-4f &&
                                  std::abs(c2.x - 8) < 1e-4f && std::abs(c2.y - 12) < 1e-4f && std::abs(a.z - 50) < 1e-3f;
            expect(model_ok, "the model puts (-5,-5,10), (5,-5,10) and (0,5,10) at window (4,4), (12,4) and (8,12), depth 50",
                   std::format("({}, {}) ({}, {}) ({}, {}) z {}", a.x, a.y, b.x, b.y, c2.x, c2.y, a.z));
            u32 covered = 0;
            for (u32 y = 0; y < 16; ++y)
                for (u32 x = 0; x < 16; ++x) covered += at(f, 16, x, y) != 0;
            // The first mesh covers (4,4)-(12,4)-(8,12): 32 pixels; the second, moved by (4, 0, 10) in camera space, is smaller
            // and higher (rows 2 to 6). The first mesh's centre pixel is its colour (the second misses it).
            expect(at(f, 16, 8, 10) == word(64, 128, 32, 128) && at(f, 16, 1, 1) == 0 && covered > 28,
                   "the vertex shader's triangle covers its pixels with the vertex colour times the material colour",
                   std::format("centre {}, corner {}, {} pixels", hex8(at(f, 16, 8, 10)), hex8(at(f, 16, 1, 1)), covered));
            expect(at(d, 16, 8, 10) == 50,
                   "the GS depth is z_scale / z + z_shift of the camera-space z (1000 / 10 - 50 = 50)",
                   std::format("{}", at(d, 16, 8, 10)));
            const auto n = render::vu1::ps2all_transform(t2, 0, 0, 0);
            expect(std::abs(n.camera_z - 10) < 1e-4f && n.x == 102.0f / 16.0f,
                   "the model_view translation precedes projection and FTOI4 truncates 6.4 to 102 sixteenths",
                   std::format("z {} x {}", n.camera_z, n.x));
        }
    }
    {
        Scene sc(16, 16);
        std::array<u32, 256> pixels{};
        pixels[159] = 0xff101010, pixels[160] = 0xff202020;
        sc.texture(1, 256, 1, psm::CT32, pixels.data(), sizeof(pixels));
        s = sc.base();
        s.textured = true, s.texture = 1, s.function = 1, s.depth_test = true, s.depth_mask = false;
        sc.set(s);
        graphics::MeshTransform t;
        t.raster_w = t.raster_h = 16, t.near_plane = 1, t.far_plane = 500, t.z_scale = 40300;
        Vertex tri[3]{};
        for (Vertex& v : tri) v.z = 400, v.u = 0.625f;
        tri[0].x = tri[2].x = 250.78125f; // 10.03125 projects to 10 after FTOI4
        tri[1].x = tri[2].y = 400;
        sc.list.draw_mesh(tri, 3, t);
        std::vector<u32> f, d;
        expect(run_scene(sc, f, &d) && at(f, 16, 10, 1) == pixels[159] && at(d, 16, 10, 1) == 100,
               "mesh sampling uses masked STQ and integer vertex depth at a sixteenth-grid edge");
    }
    // Screen-facing tanks expand the centre before the perspective divide.
    // A quarter turn exchanges the long and short axes of the rectangle.
    for (u32 header : {0x5ca720u, 0x77cee0u, 0x77b260u}) {
        Scene sc(16, 16);
        sc.set(sc.base());
        graphics::MeshTransform t;
        t.program = header;
        t.raster_w = t.raster_h = 16;
        t.near_plane = 1, t.far_plane = 100, t.z_scale = 1000;
        const bool rotated = render::vu1::program(header).path == render::vu1::Path::RotatedSprite;
        const float angle = rotated ? 1.57079633f : 0;
        const float corners[] = {-4,-2,angle, 4,-2,angle, -4,2,angle, -4,2,angle, 4,-2,angle, 4,2,angle};
        Vertex vertices[6];
        for (auto& v : vertices) v.x = v.y = 2, v.z = 4, v.r = v.a = 128;
        sc.list.draw_mesh(vertices, 6, t, corners);
        const auto corner = render::vu1::ps2all_transform(t, 2, 2, 4, corners);
        std::vector<u32> frame;
        // The polynomial gives about 1.0000036 at pi/2. FTOI4 puts the top just below 4.
        expect(corner.x == (rotated ? 10 : 4) && corner.y == (rotated ? 63.0f / 16 : 6) &&
               run_scene(sc, frame) && at(frame, 16, rotated ? 8 : 11, rotated ? 11 : 8) == word(128,0,0,128) &&
               at(frame, 16, rotated ? 11 : 8, rotated ? 8 : 11) == 0,
               std::format("particle {} projects its signed corner sizes", hex8(header)));
    }
    // Compare each brush shader to the same triangles evaluated by the C++ model.
    for (u32 header : {0x741470u, 0x7437c0u, 0x738d20u, 0x73ae90u, 0x73cf60u, 0x73f230u}) {
        const auto program = render::vu1::program(header);
        Scene fill(16, 16), reference(16, 16);
        const u32 texels[] = {word(255, 128, 128, 128), word(128, 255, 128, 128),
                              word(128, 128, 255, 128), word(192, 192, 192, 128)};
        for (Scene* sc : {&fill, &reference}) {
            sc->texture(1, 2, 2, psm::CT32, texels, sizeof(texels));
            GsState st = sc->base();
            st.textured = true, st.texture = 1, st.gouraud = true;
            sc->set(st);
        }
        const graphics::FillBrush brush{{2, 4, 0.5f, 0.25f},
            {{80, 64, 112, 110}, {32, -16, -24, 16}, {40, 100, 32, 80}, {16, 8, 48, -32}},
            {{0, 0}, {1, 0}, {0, 1}, {1, 0}}};
        graphics::MeshTransform t;
        t.program = header;
        t.projection = program.parallel ? 2 : 1;
        t.near_plane = 0, t.far_plane = 2, t.raster_w = t.raster_h = 16;
        t.model_view[0] = 0.5f, t.model_view[5] = 0.25f, t.model_view[12] = t.model_view[13] = -1;
        Vertex vertices[6];
        const float xy[6][2] = {{2, 4}, {4, 4}, {2, 8}, {2, 8}, {4, 4}, {4, 8}};
        using render::vu1::Path;
        if (program.path == Path::Font) {
            t.model_view[0] = 0.5f, t.model_view[5] = 1;
            t.model_view[12] = t.model_view[13] = 0;
        }
        for (u32 i = 0; i < 6; ++i) {
            Vertex& v = vertices[i];
            v.x = xy[i][0], v.y = xy[i][1], v.z = 1;
            if (program.path == Path::Stroke) {
                v.u = v.x - 2, v.v = v.y == 4 ? 1 : 0;
                v.y = 10, v.g = 1;
            } else if (program.path == Path::Font) {
                v.x -= 2, v.y = (v.y - 4) * 0.25f;
                v.u = 1 - v.x * 0.5f, v.v = 1 - v.y;
            }
        }
        fill.list.draw_fill(vertices, 6, t, brush);
        for (Vertex& v : vertices) v = render::vu1::ps2fill_vertex(brush, v, program.path);
        reference.list.draw_mesh(vertices, 6, t);
        std::vector<u32> actual, expected;
        expect(run_scene(fill, actual) && run_scene(reference, expected) && actual == expected &&
               at(actual, 16, 3, 3) != at(actual, 16, 11, 11),
               std::format("brush {} matches the model across both axes", hex8(header)));
    }
    // ---- step 5: RenderWare's lighting in the same shader (V-PS2ALL-LIGHTING) against the model ----
    {
        Scene sc(16, 16);
        GsState st = sc.base();
        sc.set(st);
        graphics::MeshTransform t;
        t.raster_w = 16, t.raster_h = 16;
        t.z_scale = 1000, t.z_shift = -50, t.near_plane = 1, t.far_plane = 100;
        t.model_view[0] = 0.5f, t.model_view[8] = 0.5f, t.model_view[5] = 0.5f, t.model_view[9] = 0.5f;
        t.lit = 1.0f;
        t.ambient[0] = t.ambient[1] = t.ambient[2] = 0.25f, t.ambient[3] = 1.0f; // one directional light
        t.light_direction[0][2] = 1.0f;                                           // travelling along +z, away from the camera
        t.light_colour[0][0] = 0.5f, t.light_colour[0][1] = 0.75f, t.light_colour[0][2] = 1.0f;
        t.colour_scale[0] = 1.0f, t.colour_scale[1] = t.colour_scale[2] = 0.5f;
        t.colour_unit[0] = 255.0f; // untextured: 1.0 is the GS's 255
        Vertex v[3];
        v[0].x = -5, v[0].y = -5, v[0].z = 10;
        v[1].x = 5, v[1].y = -5, v[1].z = 10;
        v[2].x = 0, v[2].y = 5, v[2].z = 10;
        for (Vertex& q : v) q.r = q.g = q.b = 0, q.a = 128; // a lit mesh without prelit colours
        const float normals[9] = {0, 0, -1, 0, 0, -1, 0, 0, -1}; // facing the camera, so facing the light's source
        sc.list.draw_mesh(v, 3, t, normals);
        std::vector<u32> f;
        const bool ok = run_scene(sc, f, nullptr);
        expect(ok, "a lit DrawMesh renders");
        if (ok) {
            const float in[4] = {0, 0, 0, 128};
            float out[4];
            render::vu1::ps2all_colour(t, 0, 0, -1, in, out);
            // Green reaches 1.0 and blue reaches 1.25. Both cap at 1.0 before the half-strength material is applied, and the
            // result is truncated as the programs' FTOI0 does (191.25 and 127.5 become 191 and 127).
            const bool model_ok = out[0] == 191.0f && out[1] == 127.0f && out[2] == 127.0f;
            expect(model_ok, "the model caps lighting before material modulation",
                   std::format("{} {} {}", out[0], out[1], out[2]));
            const u32 px = at(f, 16, 8, 10);
            const auto near = [](u32 a, float b) { return std::abs(float(a) - b) <= 1.0f; };
            expect(near(px & 255, out[0]) && near((px >> 8) & 255, out[1]) && near((px >> 16) & 255, out[2]),
                   "the shader's lit colour is the model's (within one step of the conversion)",
                   std::format("pixel {}, model {} {} {}", hex8(px), out[0], out[1], out[2]));
        }
    }
    // One tile per PS2All upload. Each vertex ends up 13 units from all four lights.
    // RGB separates point, hard spot and soft spot. The fourth cone must contribute nothing.
    {
        Scene sc(128, 128);
        sc.set(sc.base());
        graphics::MeshTransform t;
        t.raster_w = t.raster_h = 16;
        t.near_plane = 1, t.far_plane = 100, t.z_scale = 1000;
        t.lit = 1, t.local_count = 4;
        auto& lights = sc.list.local_lights.emplace_back();
        lights[0] = {{0,0,-2,1.0f/26}, {}, {1,0,0,0}};
        lights[1] = {{0,0,-2,1.0f/26}, {0,0,1,-0.75f}, {0,1,0,-1}};
        lights[2] = {{0,0,-2,1.0f/26}, {0,0,1,-0.75f}, {0,0,1,4}};
        lights[3] = {{0,0,-2,1.0f/26}, {0,0,1,-0.95f}, {1,1,1,-1}};
        Vertex v[3];
        v[0].x = -3, v[0].y = -4, v[1].x = 3, v[1].y = -4, v[2].x = 0, v[2].y = 5;
        for (auto& q : v) q.z = 10, q.r = q.g = q.b = 0, q.a = 128;
        const float normals[] = {0,0,-1, 0,0,-1, 0,0,-1};
        const float bone[12] = {1,0,0, 0,1,0, 0,0,1, 0,0,3};
        const u32 first = sc.list.add_bones(bone, 1);
        graphics::SkinVertex skin[3];
        for (auto& vertex : skin) vertex.weights[0] = 1;
        std::vector<u32> headers;
        for (const auto& group : render::vu1::groups) {
            for (u32 header : group.header) {
                const auto program = render::vu1::program(header);
                if (!program.ps2all()) continue;
                const u32 tile = static_cast<u32>(headers.size());
                headers.push_back(header);
                auto draw = t;
                draw.program = header;
                const float w = program.parallel ? 1.0f : 10.0f;
                draw.model_view[0] = draw.model_view[5] = w * 0.05f;
                draw.model_view[12] = (tile % 8 + 0.5f) * w;
                draw.model_view[13] = (tile / 8 + 0.5f) * w;
                if (program.path == render::vu1::Path::Environment) {
                    draw.pass = graphics::MeshPass::Environment;
                    draw.env[13] = 0.5f;
                } else if (program.path == render::vu1::Path::Bump || program.path == render::vu1::Path::BumpEnvironment) {
                    draw.pass = graphics::MeshPass::Bump;
                }
                for (auto& q : v) q.z = program.skin ? 7.0f : 10.0f;
                sc.list.draw_mesh(v, 3, draw, normals, program.skin ? skin : nullptr, first, program.skin ? 1 : 0);
            }
        }
        std::vector<u32> f;
        bool ok = run_scene(sc, f, nullptr) && headers.size() == 62;
        std::string detail;
        for (u32 i = 0; ok && i < headers.size(); ++i) {
            const u32 px = at(f, 128, 16*(i%8)+8, 16*(i/8)+8);
            const bool env = render::vu1::program(headers[i]).path == render::vu1::Path::Environment;
            ok = px == (env ? word(29,29,20,128) : word(59,59,40,128));
            if (!ok) detail = std::format("upload {} pixel {}", hex8(headers[i]), hex8(px));
        }
        expect(ok, "point, hard spot and soft spot light falloff across all 62 PS2All uploads", detail);
    }
    // ---- step 5: RenderWare's linear fog in the same shader (V-PS2ALL-FOG) against the model and the GS's fog ----
    {
        Scene sc(16, 16);
        GsState st = sc.base();
        st.fog = true, st.fog_colour[0] = 200, st.fog_colour[1] = 100, st.fog_colour[2] = 0;
        sc.set(st);
        graphics::MeshTransform t;
        t.raster_w = 16, t.raster_h = 16;
        t.z_scale = 1000, t.z_shift = -50, t.near_plane = 1, t.far_plane = 100;
        t.model_view[0] = 0.5f, t.model_view[8] = 0.5f, t.model_view[5] = 0.5f, t.model_view[9] = 0.5f;
        // Fog from the plane at 5 to the end at 20: scale -255 / 15 = -17, so F = (10 - 20) * -17 = 170 at camera z 10.
        t.colour_unit[1] = 1.0f, t.colour_unit[2] = 20.0f, t.colour_unit[3] = -255.0f / 15.0f;
        Vertex v[3];
        v[0].x = -5, v[0].y = -5, v[0].z = 10;
        v[1].x = 5, v[1].y = -5, v[1].z = 10;
        v[2].x = 0, v[2].y = 5, v[2].z = 10;
        for (Vertex& q : v) q.r = q.g = q.b = q.a = 128, q.fog = 255;
        sc.list.draw_mesh(v, 3, t);
        // A second mesh past the end of the fog (camera z 30): F is 0, the fog colour.
        graphics::MeshTransform t2 = t;
        t2.model_view[14] = 20.0f;
        for (Vertex& q : v) q.x -= 8, q.y -= 8;
        sc.list.draw_mesh(v, 3, t2);
        std::vector<u32> f;
        const bool ok = run_scene(sc, f, nullptr);
        expect(ok, "a fogged DrawMesh renders");
        if (ok) {
            const auto fog_at = [&](float z) { return render::vu1::ps2all_transform(t, 0, 0, z).fog; };
            const float fog_model = fog_at(10.0f);
            expect(fog_model == 170.0f && fog_at(30.0f) == 0.0f && fog_at(2.0f) == 255.0f &&
                       render::vu1::ps2all_transform(graphics::MeshTransform{}, 0, 0, 50, nullptr, 7).fog == 7.0f,
                   "the model's fog: 170 at z 10, 0 past the end, 255 before the plane, the vertex's F when not fogged",
                   std::format("{}", fog_model));
            model::Rgba c{128, 128, 128, 128};
            const model::Rgba e = model::fog(c, int(fog_model), 200u | 100u << 8);
            const u32 px = at(f, 16, 8, 10);
            const auto near = [](u32 a, int b) { return std::abs(int(a) - b) <= 1; };
            expect(near(px & 255, e.r) && near((px >> 8) & 255, e.g) && near((px >> 16) & 255, e.b),
                   "the shader's fogged colour is the GS's fog of the model's F (within one step)",
                   std::format("pixel {}, expected {} {} {}", hex8(px), e.r, e.g, e.b));
            const u32 far_px = at(f, 16, 0, 0); // inside (-0.8, -0.8), (1.87, -0.8), (0.53, 1.87), the second mesh's corners
            expect(near(far_px & 255, 200) && near((far_px >> 8) & 255, 100) && (far_px >> 16 & 255) <= 1,
                   "past the fog's end a mesh is the fog colour", std::format("pixel {}", hex8(far_px)));
        }
    }
    // The two fog loops reach opposite sides of integer thresholds on the
    // very same point. This checks the actual pixel and depth, independently
    // of the shader model. White over black yields F - 1 for nonzero F.
    struct Boundary { u32 program, clip, z, fog; };
    for (const auto test : {Boundary{0x006b8d40, 0, 87, 170}, Boundary{0x006b8d40, 1, 86, 169},
                            Boundary{0x006f5980, 0, 122, 42}}) {
        Scene sc(16, 16);
        GsState st = sc.base();
        st.fog = true, st.depth_test = true, st.depth_mask = false;
        sc.set(st);
        graphics::MeshTransform t;
        t.program = test.program, t.clip = test.clip;
        t.raster_w = t.raster_h = 16;
        t.z_scale = 261, t.near_plane = 1, t.far_plane = 9;
        t.model_view[8] = t.model_view[9] = 0.5f;
        t.colour_unit[0] = 255; // untextured white
        t.colour_unit[1] = 1, t.colour_unit[2] = 9, t.colour_unit[3] = -28.333332f; // EE -255 / 9
        Vertex v[3]{};
        v[0].x = -1, v[1].x = 1;
        v[0].y = v[1].y = -1, v[2].y = 1;
        for (auto& p : v) p.z = 3, p.r = p.g = p.b = 255, p.a = 128;
        float p[3] = {0, 0, 3};
        if (render::vu1::program(test.program).skin) {
            // The two translations cancel before the position is transformed.
            // Blending positions or adding the parallel depth shift last gives
            // Z 123 instead of 122.999992 truncated to 122.
            const float bones[24] = {1,0,0, 0,1,0, 0,0,1, 0,0,0.1f, 1,0,0, 0,1,0, 0,0,1, 0,0,-0.1f};
            graphics::SkinVertex sk[3]{};
            for (auto& b : sk) b.bones = 1u << 8, b.weights[0] = b.weights[1] = 0.5f;
            t.projection = 2, t.z_scale = -17.6f, t.z_shift = 255;
            t.model_view[0] = t.model_view[5] = 0.25f;
            t.model_view[8] = t.model_view[9] = 0;
            t.model_view[12] = t.model_view[13] = 0.5f, t.model_view[14] = 6.5f;
            for (auto& corner : v) corner.z = 1;
            const float bind[3] = {0, 0, 1};
            render::vu1::ps2all_skin(bones, 2, sk[0].bones, sk[0].weights, bind, nullptr, p, nullptr);
            const u32 first = sc.list.add_bones(bones, 2);
            sc.list.draw_mesh(v, 3, t, nullptr, sk, first, 2);
        } else {
            sc.list.draw_mesh(v, 3, t);
        }
        std::vector<u32> f, d;
        const bool ok = run_scene(sc, f, &d);
        const auto expected = render::vu1::ps2all_transform(t, p[0], p[1], p[2]);
        const u32 z = ok ? at(d, 16, 8, 8) : 0, red = ok ? at(f, 16, 8, 8) & 255 : 0;
        expect(ok && z == test.z && red + 1 == test.fog && expected.z == z && expected.fog == red + 1,
               "the perspective and parallel loops preserve the VU's distinct depth and fog steps",
               std::format("program {:x}, clip {}, depth {}, red {}, model Z {} F {}", test.program, test.clip, z, red, expected.z, expected.fog));
    }
    // ---- step 5: RenderWare's skin (V-PS2ALL-SKIN), the CPU function the bridge recording uses ----
    {
        // Bone 0 moves by (10, 0, 0); bone 1 turns 90 degrees about z (x to y). Rows: right, up, at, pos.
        const float bones[24] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 10, 0, 0, 0, 1, 0, -1, 0, 0, 0, 0, 1, 0, 0, 0};
        const float p[3] = {1, 0, 0}, n[3] = {1, 0, 0};
        float op[3], on[3];
        const float half[4] = {0.5f, 0.5f, 0, 0};
        render::vu1::ps2all_skin(bones, 2, 0u | 1u << 8, half, p, n, op, on);
        const bool blend_ok = std::abs(op[0] - 5.5f) < 1e-6f && std::abs(op[1] - 0.5f) < 1e-6f && op[2] == 0 &&
                              std::abs(on[0] - 0.5f) < 1e-6f && std::abs(on[1] - 0.5f) < 1e-6f && on[2] == 0;
        expect(blend_ok, "skin: half of a moved bone and half of a turned bone take (1,0,0) to (5.5,0.5,0), its normal to (0.5,0.5,0)",
               std::format("({} {} {}) n ({} {} {})", op[0], op[1], op[2], on[0], on[1], on[2]));
        const float one[4] = {1, 0, 0, 0};
        render::vu1::ps2all_skin(bones, 2, 1u, one, p, n, op, on);
        expect(std::abs(op[1] - 1.0f) < 1e-6f && std::abs(op[0]) < 1e-6f && std::abs(on[1] - 1.0f) < 1e-6f,
               "skin: one weight on the turned bone turns the vertex and its normal", std::format("({} {} {})", op[0], op[1], op[2]));
        const float none[4] = {0, 0, 0, 0};
        render::vu1::ps2all_skin(bones, 2, 0u, none, p, n, op, on);
        const float past[4] = {1, 0, 0, 0};
        float pp[3];
        render::vu1::ps2all_skin(bones, 2, 5u, past, p, nullptr, pp, nullptr);
        expect(op[0] == 1 && op[1] == 0 && pp[0] == 1 && pp[1] == 0,
               "skin: a vertex with no weight, or only a bone past the count, keeps its bind pose",
               std::format("({} {}) ({} {})", op[0], op[1], pp[0], pp[1]));
    }
    // ---- step 5: MatFX's environment map pass (V-PS2ALL-ENVMAP) against the model ----
    {
        Scene sc(16, 16);
        const u32 texels[4] = {word(200, 100, 50, 0x80), word(10, 20, 30, 0x80), word(40, 50, 60, 0x80), word(120, 240, 80, 0x80)};
        sc.texture(1, 2, 2, psm::CT32, texels, sizeof texels);
        const u32 mip = word(40, 80, 160, 0x80);
        sc.upload(Kind::Texture, 1, 0, 0, 1, 1, psm::CT32, &mip, sizeof mip, 1);
        GsState st = sc.base();
        st.textured = true, st.texture = 1, st.function = 0, st.tcc = true, st.bilinear = false;
        sc.set(st);
        graphics::MeshTransform t;
        t.raster_w = 16, t.raster_h = 16;
        t.z_scale = 1000, t.z_shift = -50, t.near_plane = 1, t.far_plane = 100;
        t.model_view[0] = 0.5f, t.model_view[8] = 0.5f, t.model_view[5] = 0.5f, t.model_view[9] = 0.5f;
        t.env[0] = t.env[5] = t.env[10] = 1.0f; // the identity: n' = n
        t.program = 0x6d6c00;
        t.pass = graphics::MeshPass::Environment, t.env[13] = 0.5f;     // the environment pass, coefficient 0.5
        Vertex v[3];
        v[0].x = -5, v[0].y = -5, v[0].z = 10;
        v[1].x = 5, v[1].y = -5, v[1].z = 10;
        v[2].x = 0, v[2].y = 5, v[2].z = 10;
        for (Vertex& q : v) q.r = q.g = q.b = q.a = 128, q.u = q.v = 0.9f; // the vertex's own coordinates are not used
        // Normals (0.5, 0.5, -0.7071): s = t = 0.25, texel (0, 0); a second mesh with (-0.5, -0.5, -0.7071): texel (1, 1).
        const float n1[9] = {0.5f, 0.5f, -0.7071f, 0.5f, 0.5f, -0.7071f, 0.5f, 0.5f, -0.7071f};
        const float n2[9] = {-0.5f, -0.5f, -0.7071f, -0.5f, -0.5f, -0.7071f, -0.5f, -0.5f, -0.7071f};
        sc.list.draw_mesh(v, 3, t, n1);
        graphics::MeshTransform t2 = t;
        t2.model_view[14] = 10.0f; // further away: smaller and up to the left
        sc.list.draw_mesh(v, 3, t2, n2);
        graphics::MeshTransform uv = t2;
        uv.program = 0x756e80;
        uv.model_view[13] = 10;
        uv.pass = graphics::MeshPass::TransformUV;
        uv.uv[0] = -1, uv.uv[4] = 1.15f, uv.uv[5] = -0.15f;
        sc.list.draw_mesh(v, 3, uv);
        graphics::MeshTransform bump = t2;
        bump.program = 0x6caa60;
        bump.pass = graphics::MeshPass::Bump;
        bump.model_view[12] = bump.model_view[13] = 10;
        bump.env[13] = 2, bump.env[14] = 1.0f/32, bump.env[15] = 40;
        sc.list.draw_mesh(v, 3, bump, n1);
        // At camera depth 20, log2(20) - 3.8125 selects a half blend after quantization to four fractional bits.
        st.mip_levels = 2, st.mip_filter = 2, st.lod_bias = -3.8125f;
        sc.set(st);
        t2.model_view[12] += 10;
        sc.list.draw_mesh(v, 3, t2, n2);
        std::vector<u32> f;
        const bool ok = run_scene(sc, f, nullptr);
        expect(ok, "an environment map pass renders");
        if (ok) {
            float s0, t0, s1, t1;
            render::vu1::ps2all_env_st(t, n1[0], n1[1], n1[2], s0, t0);
            render::vu1::ps2all_env_st(t, n2[0], n2[1], n2[2], s1, t1);
            const float in[4] = {128, 128, 128, 128};
            float col[4];
            render::vu1::ps2all_colour(t, 0, 0, -1, in, col);
            expect(std::abs(s0 - 0.25f) < 1e-6f && std::abs(t0 - 0.25f) < 1e-6f && std::abs(s1 - 0.75f) < 1e-6f &&
                       std::abs(t1 - 0.75f) < 1e-6f && col[0] == 64.0f && col[3] == 128.0f,
                   "the model: s = (1 - n'.x) / 2 and t = (1 - n'.y) / 2, the colour times the coefficient (128 to 64)",
                   std::format("({} {}) ({} {}) colour {} {}", s0, t0, s1, t1, col[0], col[3]));
            // MODULATE with colour 64: (texel * 64) >> 7.
            const auto mod = [](u32 texel, u32 shift) { return ((texel >> shift) & 255) * 64 >> 7; };
            const u32 a = at(f, 16, 8, 10), b = at(f, 16, 4, 3); // the second mesh is (2,2)-(6,2)-(4,6)
            expect((a & 255) == mod(texels[0], 0) && ((a >> 8) & 255) == mod(texels[0], 8) && ((a >> 16) & 255) == mod(texels[0], 16),
                   "the GPU's environment pass samples texel (0, 0) for the first normal at half colour", hex8(a));
            expect((b & 255) == mod(texels[3], 0) && ((b >> 8) & 255) == mod(texels[3], 8) && ((b >> 16) & 255) == mod(texels[3], 16),
                   "and texel (1, 1) for the opposite normal", hex8(b));
            expect(at(f, 16, 12, 3) == word(40, 80, 60, 128),
                   "the reflection blends the two authored mip levels at the mesh's camera depth", hex8(at(f, 16, 12, 3)));
            expect(at(f, 16, 4, 11) == texels[2], "the dual UV shader transforms (0.9, 0.9) to (0.25, 0.75)",
                   hex8(at(f, 16, 4, 11)));
            expect(at(f, 16, 12, 11) == texels[0], "the bump pass offsets UV by the transformed normal and depth",
                   hex8(at(f, 16, 12, 11)));
        }
    }
    // ---- a mesh drawn by reference (Cmd::DrawCached, one immutable GPU buffer per mesh) against the same mesh copied ----
    {
        // Two lit, textured triangles with a second coordinate set and two bones, drawn four ways: as they are, skinned,
        // with the second coordinate set, and skinned with it; each scene twice, so the second list uses the buffers the
        // first made. The renderer is the same for both, so the frames must be identical.
        auto mesh = std::make_shared<graphics::CachedMesh>();
        const float xy[6][2] = {{-6, -6}, {2, -6}, {-2, 2}, {-1, -1}, {7, -1}, {3, 7}};
        for (u32 i = 0; i < 6; ++i) {
            Vertex v;
            v.x = xy[i][0], v.y = xy[i][1], v.z = 10.0f + float(i % 3);
            v.u = float(i % 2), v.v = float(i % 3) * 0.5f;
            v.r = 40.0f + 15.0f * float(i), v.g = 128.0f, v.b = 220.0f - 20.0f * float(i), v.a = 128.0f;
            v.fog = 255.0f;
            mesh->vertices.push_back(v);
            mesh->uv2.push_back(float((i + 1) % 2)), mesh->uv2.push_back(float((i + 2) % 3) * 0.5f);
            mesh->normals.insert(mesh->normals.end(), {0.0f, 0.6f * float(i % 2), -1.0f});
            graphics::SkinVertex sk;
            sk.bones = 0u | 1u << 8, sk.weights[0] = 0.25f * float(i % 4 + 1), sk.weights[1] = 1.0f - sk.weights[0];
            mesh->skin.push_back(sk);
        }
        const u32 texels[4] = {word(200, 100, 50, 0x80), word(10, 220, 30, 0x80), word(40, 50, 160, 0x80), word(220, 240, 80, 0x80)};
        const float bones[24] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 3, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, -2, 1, 0};
        graphics::MeshTransform t;
        t.raster_w = 16, t.raster_h = 16;
        t.z_scale = 1000, t.z_shift = -50, t.near_plane = 1, t.far_plane = 100;
        t.model_view[0] = 0.5f, t.model_view[8] = 0.5f, t.model_view[5] = 0.5f, t.model_view[9] = 0.5f;
        t.lit = 1.0f;
        t.ambient[0] = t.ambient[1] = t.ambient[2] = 0.3f, t.ambient[3] = 1.0f;
        t.light_direction[0][2] = 1.0f;
        t.light_colour[0][0] = 0.6f, t.light_colour[0][1] = 0.7f, t.light_colour[0][2] = 0.8f;
        const auto build = [&](Scene& sc, bool by_reference) {
            sc.texture(1, 2, 2, psm::CT32, texels, sizeof texels);
            GsState st = sc.base();
            st.textured = true, st.texture = 1, st.function = 0, st.tcc = true, st.bilinear = false;
            st.blend = true, st.blend_a = 0, st.blend_b = 1, st.blend_c = 0, st.blend_d = 1;
            sc.set(st);
            const u32 first = sc.list.add_bones(bones, 2);
            std::vector<Vertex> second = mesh->vertices;
            for (u32 i = 0; i < 6; ++i) second[i].u = mesh->uv2[2 * i], second[i].v = mesh->uv2[2 * i + 1];
            for (u32 k = 0; k < 4; ++k) {
                graphics::MeshTransform tk = t;
                tk.model_view[12] = float(k) * 0.5f, tk.model_view[13] = float(k % 2) * 0.25f;
                const bool skinned = (k & 1) != 0, uv2 = (k & 2) != 0;
                if (by_reference)
                    sc.list.draw_cached(mesh, tk, uv2, skinned ? first : 0, skinned ? 2 : 0);
                else
                    sc.list.draw_mesh((uv2 ? second : mesh->vertices).data(), 6, tk, mesh->normals.data(),
                                      skinned ? mesh->skin.data() : nullptr, first, skinned ? 2 : 0);
            }
        };
        bool same = true;
        u32 covered = 0;
        std::string detail;
        for (u32 repeat = 0; repeat < 2; ++repeat) {
            Scene referenced(16, 16), copied(16, 16);
            build(referenced, true), build(copied, false);
            std::vector<u32> a, b;
            const bool ok = run_scene(referenced, a) && run_scene(copied, b);
            same &= ok && a == b;
            if (!ok) detail = "a scene failed";
            if (ok && repeat == 0)
                for (const u32 px : a) covered += px != 0;
        }
        expect(same && covered > 20, "a mesh drawn by reference (plain, skinned, second coordinates, both) renders as the copied mesh",
               detail + std::format(" {} pixels covered", covered));
        // The same list made self-contained draws the same again.
        {
            Scene referenced(16, 16), resolved(16, 16);
            build(referenced, true), build(resolved, true);
            resolved.list.resolve_cached();
            std::vector<u32> a, b;
            const bool ok = run_scene(referenced, a) && run_scene(resolved, b);
            expect(ok && a == b && resolved.list.cached.empty() && resolved.list.vertices.size() == 24,
                   "a list's cached meshes resolved into vertices (a frame capture) draw as before",
                   std::format("{} vertices", resolved.list.vertices.size()));
        }
    }
    // ---- step 5: the skinned vertex shader (VSMeshSkin) against the skin model and the transform model ----
    {
        Scene sc(16, 16);
        GsState st = sc.base();
        sc.set(st);
        graphics::MeshTransform t;
        t.raster_w = 16, t.raster_h = 16;
        t.z_scale = 1000, t.z_shift = -50, t.near_plane = 1, t.far_plane = 100;
        t.model_view[0] = 0.5f, t.model_view[8] = 0.5f, t.model_view[5] = 0.5f, t.model_view[9] = 0.5f;
        Vertex v[3];
        v[0].x = -5, v[0].y = -5, v[0].z = 10;
        v[1].x = 5, v[1].y = -5, v[1].z = 10;
        v[2].x = 0, v[2].y = 5, v[2].z = 10;
        for (Vertex& q : v) q.r = q.g = q.b = q.a = 128;
        // Bone 0 moves by (4, 0, 0); bone 1 by (-4, 0, 0). The first two vertices follow bone 0, the third is half and half
        // (it stays), so the triangle's base moves right by 4 and its apex does not.
        const float bones[24] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 4, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, -4, 0, 0};
        graphics::SkinVertex sk[3];
        sk[0].bones = 0, sk[0].weights[0] = 1;
        sk[1].bones = 0, sk[1].weights[0] = 1;
        sk[2].bones = 0u | 1u << 8, sk[2].weights[0] = 0.5f, sk[2].weights[1] = 0.5f;
        const u32 first = sc.list.add_bones(bones, 2);
        sc.list.draw_mesh(v, 3, t, nullptr, sk, first, 2);
        std::vector<u32> f;
        const bool ok = run_scene(sc, f, nullptr);
        expect(ok, "a skinned DrawMesh renders through VSMeshSkin");
        if (ok) {
            // The model: each vertex skinned, then transformed.
            float win[3][2];
            for (u32 k = 0; k < 3; ++k) {
                const float p[3] = {v[k].x, v[k].y, v[k].z};
                float q[3];
                render::vu1::ps2all_skin(bones, 2, sk[k].bones, sk[k].weights, p, nullptr, q, nullptr);
                const auto s2 = render::vu1::ps2all_transform(t, q[0], q[1], q[2]);
                win[k][0] = s2.x, win[k][1] = s2.y;
            }
            // The projected base (7.2, 4) to (15.2, 4) truncates to the sixteenth grid.
            const bool model_ok = win[0][0] == 115.0f / 16 && win[1][0] == 243.0f / 16 &&
                                  std::abs(win[2][0] - 8.0f) < 1e-3f && std::abs(win[2][1] - 12.0f) < 1e-3f;
            expect(model_ok, "the model skins the base right by 4 and leaves the half-and-half apex where it was",
                   std::format("({} {}) ({} {}) ({} {})", win[0][0], win[0][1], win[1][0], win[1][1], win[2][0], win[2][1]));
            // Pixel centres inside the model's triangle are covered, those outside are not (the unskinned triangle covers
            // (5, 6), the skinned one does not; (13, 5) only the skinned one covers).
            const auto inside = [&](float px, float py) {
                const auto edge = [](const float* a, const float* b, float x, float y) {
                    return (b[0] - a[0]) * (y - a[1]) - (b[1] - a[1]) * (x - a[0]);
                };
                const float e0 = edge(win[0], win[1], px, py), e1 = edge(win[1], win[2], px, py), e2 = edge(win[2], win[0], px, py);
                return (e0 >= 0 && e1 >= 0 && e2 >= 0) || (e0 <= 0 && e1 <= 0 && e2 <= 0);
            };
            u32 agree = 0, total = 0;
            for (u32 y = 0; y < 16; ++y)
                for (u32 x = 0; x < 16; ++x) {
                    const float cx = float(x), cy = float(y);
                    // Pixels on an edge (within half a pixel) are left out: the rasteriser's tie rule decides them.
                    bool near_edge = false;
                    for (float dx : {-0.5f, 0.5f})
                        for (float dy : {-0.5f, 0.5f}) near_edge |= inside(cx + dx, cy + dy) != inside(cx, cy);
                    if (near_edge) continue;
                    ++total;
                    agree += (at(f, 16, x, y) != 0) == inside(cx, cy);
                }
            expect(agree == total && total > 100 && at(f, 16, 13, 5) != 0 && at(f, 16, 5, 6) == 0,
                   "the GPU's skinned triangle covers exactly the model's pixels",
                   std::format("{} of {} agree; (13,5) {} (5,6) {}", agree, total, hex8(at(f, 16, 13, 5)), hex8(at(f, 16, 5, 6))));
        }
    }
    // ---- the internal resolution scale (an enhancement, R-SCALE): every target holds s x s pixels for each of the GS's;
    // the top left one of each block is the GS's own sample ----
    for (const u32 sv : {2u, 3u, 4u}) {
        const std::string at_s = std::format(" (scale {})", sv);
        const u32 n = 8 * sv;
        // A flat sprite and a scissored one: exact blocks.
        const auto coverage_scene = [&] {
            Scene sc(8, 8);
            GsState st = sc.base();
            sc.fill(1, word(0, 0, 0, 0x80));
            sc.set(st);
            sc.sprite(1, 1, 3, 4, 10, 20, 30, 0x80);
            st.scissor[0] = 5, st.scissor[1] = 6, st.scissor[2] = 0, st.scissor[3] = 7;
            sc.set(st);
            sc.sprite(0, 6, 8, 8, 40, 50, 60, 0x80); // only x 5 and 6 of rows 6 and 7
            return sc;
        };
        Scene native = coverage_scene();
        std::vector<u32> f1;
        g_renderer->set_scale(1);
        run_scene(native, f1);
        g_renderer->set_scale(sv);
        Scene scaled = coverage_scene();
        std::vector<u32> fs_logical, fs_physical;
        const bool ok = run_scene(scaled, fs_logical) && g_renderer->read_target_scaled(1, 0, 0, n, n, fs_physical);
        bool blocks = ok && fs_physical.size() == size_t(n) * n;
        for (u32 y = 0; blocks && y < n; ++y)
            for (u32 x = 0; x < n; ++x) blocks &= at(fs_physical, n, x, y) == at(f1, 8, x / sv, y / sv);
        expect(ok && g_renderer->scale() == sv && fs_logical == f1 && blocks,
               "a scaled sprite and scissor cover whole blocks of the GS's pixels and read back as at 1x" + at_s);
        // Upload into a scaled target: each word over its block; a partial-word (T8H) upload keeps each pixel's colour.
        {
            Scene su(8, 8);
            GsState st = su.base();
            su.fill(1, word(1, 2, 3, 0x80));
            su.set(st);
            su.sprite(0, 0, 1.5f, 8, 9, 9, 9, 0x80); // x < 1.5: the left part of column 1's block only
            const u8 alpha[2] = {0x11, 0x22};
            su.upload(Kind::Target, 1, 0, 0, 2, 1, psm::T8H, alpha, sizeof(alpha));
            std::vector<u32> f, p;
            const bool uok = run_scene(su, f) && g_renderer->read_target_scaled(1, 0, 0, n, n, p);
            const u32 mid = (3 * sv + 1) / 2; // the first of column 1's pixels at or right of x = 1.5
            expect(uok && at(f, 8, 0, 0) == word(9, 9, 9, 0x11) && at(f, 8, 1, 0) == word(9, 9, 9, 0x22) &&
                       at(p, n, sv * 2 - 1, sv - 1) == word(1, 2, 3, 0x22) && at(p, n, mid, 0) == word(1, 2, 3, 0x22) &&
                       at(p, n, mid - 1, 0) == word(9, 9, 9, 0x22) && at(p, n, 0, sv) == word(9, 9, 9, 0x80),
                   "an upload into a scaled target fills each block, and a T8H upload keeps every pixel's colour" + at_s,
                   uok ? std::format("{} {} {} {}", hex8(at(f, 8, 1, 0)), hex8(at(p, n, sv * 2 - 1, sv - 1)),
                                     hex8(at(p, n, mid, 0)), hex8(at(p, n, mid - 1, 0)))
                       : std::string());
        }
        // A scaled render target sampled as a texture: a 1:1 copy is exact at the scaled resolution, nearest (u at the
        // pixel) and bilinear (u half a GS texel in, the GS's own half-texel offset).
        for (const bool bilinear : {false, true}) {
            Scene sc(8, 8);
            GsState st = sc.base();
            sc.fill(1, word(0, 0, 0, 0x80));
            sc.set(st);
            sc.sprite(0, 0, 8, 8, 0, 0, 0, 0x80);
            // Sub-block detail: a sprite ending at x = 2.5 and a triangle edge.
            sc.sprite(1, 1, 2.5f, 7, 200, 10, 10, 0x80);
            Vertex tri[3];
            tri[0].x = 4, tri[0].y = 1, tri[1].x = 7.5f, tri[1].y = 1, tri[2].x = 4, tri[2].y = 6.25f;
            for (Vertex& q : tri) q.r = 10, q.g = 220, q.b = 30, q.a = 0x80;
            sc.list.draw(Prim::Triangle, tri, 3);
            Command c;
            c.op = Cmd::CreateTarget;
            c.handle = 3, c.a = 8, c.b = 8, c.c = psm::CT32;
            sc.list.add(c);
            st.frame = 3, st.depth = 0, st.textured = true, st.texture = 1, st.texture_is_target = true, st.function = 1;
            st.bilinear = bilinear;
            sc.set(st);
            const float o = bilinear ? 0.5f / 8 : 0.0f;
            sc.sprite(0, 0, 8, 8, 0x80, 0x80, 0x80, 0x80, 0, o, o, 1 + o, 1 + o);
            std::vector<u32> f, a, b;
            const bool cok = run_scene(sc, f) && g_renderer->read_target_scaled(1, 0, 0, n, n, a) &&
                             g_renderer->read_target_scaled(3, 0, 0, n, n, b);
            size_t differ = 0;
            for (size_t i = 0; cok && i < a.size(); ++i) differ += a[i] != b[i];
            expect(cok && differ == 0 && a != std::vector<u32>(a.size(), a[0]),
                   std::format("a 1:1 {} copy of a scaled target is exact at the scaled resolution{}",
                               bilinear ? "bilinear" : "nearest", at_s),
                   std::format("{} of {} pixels differ", differ, a.size()));
        }
        // A line is one GS pixel thick across its minor axis.
        {
            Scene sl(8, 8);
            GsState st = sl.base();
            sl.fill(1, word(0, 0, 0, 0x80));
            sl.set(st);
            Vertex line[2];
            line[0].x = 1, line[0].y = 2, line[1].x = 6, line[1].y = 2;
            for (Vertex& q : line) q.r = 77, q.g = 77, q.b = 77, q.a = 0x80;
            sl.list.draw(Prim::Line, line, 2);
            std::vector<u32> f, p;
            const bool lok = run_scene(sl, f) && g_renderer->read_target_scaled(1, 0, 0, n, n, p);
            u32 lit = 0;
            for (u32 v : p) lit += v != word(0, 0, 0, 0x80);
            expect(lok && at(f, 8, 1, 2) == word(77, 77, 77, 0x80) && at(f, 8, 5, 2) == word(77, 77, 77, 0x80) &&
                       at(f, 8, 3, 3) == word(0, 0, 0, 0x80) && at(p, n, sv * 3, sv * 3 - 1) == word(77, 77, 77, 0x80) &&
                       lit == 5 * sv * sv,
                   "a line drawn at a scale is a GS pixel thick and as long as at 1x" + at_s, std::format("{} pixels lit", lit));
        }
        // A mesh: the top left pixel of each block is where the GS samples, so the picture read back is the 1x one.
        {
            const auto mesh_scene = [] {
                Scene sc(16, 16);
                GsState st = sc.base();
                st.depth_mask = false, st.depth_test = true, st.depth_method = 1;
                sc.set(st);
                graphics::MeshTransform t;
                t.raster_w = 16, t.raster_h = 16;
                t.z_scale = 1000, t.z_shift = -50, t.near_plane = 1, t.far_plane = 100;
                t.model_view[0] = 0.5f, t.model_view[8] = 0.5f, t.model_view[5] = 0.5f, t.model_view[9] = 0.5f;
                Vertex v[3];
                v[0].x = -5, v[0].y = -5, v[0].z = 10;
                v[1].x = 5, v[1].y = -5, v[1].z = 10;
                v[2].x = 0, v[2].y = 5, v[2].z = 10;
                for (Vertex& q : v) q.r = q.g = q.b = q.a = 128;
                sc.list.draw_mesh(v, 3, t);
                return sc;
            };
            g_renderer->set_scale(1);
            Scene m1 = mesh_scene();
            std::vector<u32> f1m, d1m;
            run_scene(m1, f1m, &d1m);
            g_renderer->set_scale(sv);
            Scene ms = mesh_scene();
            std::vector<u32> fsm, dsm;
            const bool mok = run_scene(ms, fsm, &dsm);
            expect(mok && fsm == f1m && dsm == d1m && std::ranges::count(f1m, 0u) < 256,
                   "a scaled mesh's top left pixel of each block is its 1x pixel (coverage, colour and depth)" + at_s);
        }
        // Changing the scale resamples the targets that exist: 1 to s repeats each pixel, s to 1 keeps the top left.
        {
            g_renderer->set_scale(1);
            Scene sr(8, 8);
            GsState st = sr.base();
            sr.fill(1, word(0, 0, 0, 0x80));
            sr.set(st);
            sr.sprite(2, 3, 5, 6, 90, 80, 70, 0x80);
            std::vector<u32> before, after, back, p;
            run_scene(sr, before);
            g_renderer->set_scale(sv);
            g_renderer->submit(DrawList{}); // the scale is taken at the start of a list
            const bool rok = g_renderer->read_target(1, 0, 0, 8, 8, after) && g_renderer->read_target_scaled(1, 0, 0, n, n, p);
            g_renderer->set_scale(1);
            g_renderer->submit(DrawList{});
            g_renderer->read_target(1, 0, 0, 8, 8, back);
            expect(rok && after == before && back == before && at(p, n, sv * 5 - 1, sv * 6 - 1) == word(90, 80, 70, 0x80) &&
                       at(p, n, sv * 5, sv * 3) == word(0, 0, 0, 0x80),
                   "a change of scale keeps what the targets hold" + at_s);
        }
        // The presentation pass of a scaled target: the 4:3 size is the scaled width; at 1x size the blocks average.
        {
            g_renderer->set_scale(sv);
            Scene sp(8, 8);
            GsState st = sp.base();
            sp.fill(1, word(0, 0, 0, 0x80));
            sp.set(st);
            sp.sprite(0, 0, 4, 8, 255, 128, 64, 0x80);
            sp.sprite(4, 0, 4.5f, 8, 200, 200, 200, 0x80); // half of column 4's block
            std::vector<u32> f;
            run_scene(sp, f);
            std::vector<u8> full, native;
            const bool pok = g_renderer->present_image(1, 0, 0, 8, 8, n, n, full) &&
                             g_renderer->present_image(1, 0, 0, 8, 8, 8, 8, native);
            const auto px = [](const std::vector<u8>& img, u32 w, u32 x, u32 y) {
                const size_t i = (size_t(y) * w + x) * 4;
                return std::array<int, 3>{img[i], img[i + 1], img[i + 2]};
            };
            const auto c4 = px(native, 8, 4, 3);
            // Column 4 of the 1x image is the mean of its block: the part right of x = 4.5 is black.
            const double share = double((sv + 1) / 2) / sv; // the pixels of the block left of x = 4.5
            const bool mean_ok = std::abs(c4[0] - 200.0 * share) <= 2.0 && std::abs(c4[1] - 200.0 * share) <= 2.0;
            expect(pok && px(full, n, 0, 0) == std::array<int, 3>{255, 128, 64} &&
                       px(native, 8, 1, 1) == std::array<int, 3>{255, 128, 64} && mean_ok,
                   "the presentation pass shows a scaled target at its size and averages it down to a smaller one" + at_s,
                   std::format("column 4 at 1x: {} {} {}", c4[0], c4[1], c4[2]));
        }
    }
    g_renderer->set_scale(1);

    // ---- widescreen (an enhancement, R-WIDE): targets 4 / 3 as wide again (anamorphic), 2D in a display buffer kept in the
    // 4:3 area, untextured 2D on the display's edges taken to the picture's, a target's screen pass across all of it ----
    {
        // An 8 x 8 target is ceil(8 * 4 / 3) = 11 columns; its 4:3 area starts at column (11 - 8) / 2 = 1.
        const auto wide_scene = [](bool present) {
            Scene sc(8, 8);
            sc.list.widescreen = true;
            if (present) {
                Command p;
                p.op = Cmd::Present;
                p.handle = 1, p.a = 1, p.b = 8, p.c = 8;
                sc.list.add(p);
            }
            sc.fill(1, word(0, 0, 0, 0x80));
            return sc;
        };
        const u32 white[4] = {word(200, 200, 200, 0x80), word(200, 200, 200, 0x80), word(200, 200, 200, 0x80),
                              word(200, 200, 200, 0x80)};
        const auto row = [](const std::vector<u32>& p, u32 y) {
            std::string s;
            for (u32 x = 0; x < 11; ++x) s += at(p, 11, x, y) == word(0, 0, 0, 0x80) ? '.' : at(p, 11, x, y) == word(200, 200, 200, 0x80) ? 'T' : 'U';
            return s;
        };
        // Into a target nothing presented: anamorphic, the sprite across the whole width.
        Scene a = wide_scene(false);
        GsState st = a.base();
        a.set(st);
        a.sprite(0, 0, 8, 2, 10, 20, 30, 0x80);
        std::vector<u32> fa, pa;
        const bool aok = run_scene(a, fa) && g_renderer->widescreen() && g_renderer->read_target_scaled(1, 0, 0, 11, 8, pa);
        expect(aok && row(pa, 0) == "UUUUUUUUUUU" && row(pa, 2) == "..........." && at(fa, 8, 7, 1) == word(10, 20, 30, 0x80),
               "widescreen makes a target 4 / 3 as wide and draws across it", aok ? row(pa, 0) : std::string());
        // Into a display buffer: full-width art (a textured sprite across the display) makes the run one composition in the
        // middle of the 4:3 area, even the untextured element at its right edge, whose vertex on the display's edge still
        // reaches the picture's; an untextured one across the display reaches both edges.
        Scene b = wide_scene(true);
        b.texture(1, 2, 2, psm::CT32, white, sizeof(white));
        st = b.base();
        st.textured = true, st.texture = 1, st.function = 1;
        b.set(st);
        b.sprite(0, 0, 8, 2, 0x80, 0x80, 0x80, 0x80);
        st = b.base();
        b.set(st);
        b.sprite(4, 3, 8, 4, 10, 20, 30, 0x80);
        b.sprite(0, 5, 8, 6, 10, 20, 30, 0x80);
        std::vector<u32> fb, pb;
        const bool bok = run_scene(b, fb) && g_renderer->read_target_scaled(1, 0, 0, 11, 8, pb);
        expect(bok && row(pb, 0) == ".TTTTTTTT.." && row(pb, 3) == ".....UUUUUU" && row(pb, 5) == "UUUUUUUUUUU",
               "widescreen keeps a composition over full-width art in the middle of the 4:3 area and takes untextured 2D on the edges to the picture's",
               bok ? row(pb, 0) + " " + row(pb, 3) + " " + row(pb, 5) : std::string());
        // A screen pass: a copy of the display buffer across the whole width reads and covers the whole picture.
        Scene c = wide_scene(true);
        st = c.base();
        c.set(st);
        c.sprite(0, 0, 8, 8, 10, 20, 30, 0x80); // every column, edges included
        Command t3;
        t3.op = Cmd::CreateTarget;
        t3.handle = 3, t3.a = 8, t3.b = 8, t3.c = psm::CT32;
        c.list.add(t3);
        st.frame = 3, st.depth = 0, st.textured = true, st.texture = 1, st.texture_is_target = true, st.function = 1;
        c.set(st);
        c.sprite(0, 0, 8, 8, 0x80, 0x80, 0x80, 0x80);
        st = c.base();
        st.textured = true, st.texture = 3, st.texture_is_target = true, st.function = 1;
        c.set(st);
        c.sprite(0, 0, 8, 8, 0x80, 0x80, 0x80, 0x80); // back into the display buffer: the whole picture
        std::vector<u32> fc, pc;
        const bool cok = run_scene(c, fc) && g_renderer->read_target_scaled(1, 0, 0, 11, 8, pc);
        expect(cok && row(pc, 4) == "UUUUUUUUUUU", "widescreen draws a full-width pass that reads a render target across the picture",
               cok ? row(pc, 4) : std::string());
        // The presentation is 16:9: 11 x 6 here (ceil(11 * 9 / 16)).
        std::vector<u8> rgba;
        u32 w = 0, h = 0;
        const bool pok = g_renderer->capture_presented(rgba, w, h);
        expect(pok && w == 11 && h == 6, "a widescreen picture is presented at 16:9", std::format("{} x {}", w, h));
        // HUD elements on a 128 x 16 display (171 columns, 43 beyond the 4:3 area): one in the right third reaching the
        // right edge goes flush with the picture's right edge, one at the left with its left edge, one between in the
        // middle (each more than 16 pixels from the others); a small draw that reads the display buffer is a screen effect,
        // anamorphic.
        {
            Scene e(128, 16);
            e.list.widescreen = true;
            Command p;
            p.op = Cmd::Present;
            p.handle = 1, p.a = 1, p.b = 128, p.c = 16;
            e.list.add(p);
            e.fill(1, word(0, 0, 0, 0x80));
            e.texture(1, 2, 2, psm::CT32, white, sizeof(white));
            GsState es = e.base();
            es.textured = true, es.texture = 1, es.function = 1;
            e.set(es);
            e.sprite(104, 0, 128, 4, 0x80, 0x80, 0x80, 0x80); // right
            e.sprite(0, 0, 20, 4, 0x80, 0x80, 0x80, 0x80);    // left
            e.sprite(56, 0, 72, 4, 0x80, 0x80, 0x80, 0x80);   // middle
            Command clear; // a clear (of nothing) ends an element, as the game's do between its HUD elements
            clear.op = Cmd::Clear;
            clear.handle = 1;
            e.list.add(clear);
            es = e.base();
            es.textured = true, es.texture = 1, es.texture_is_target = true, es.function = 1;
            e.set(es);
            // Reads the display buffer itself (the lit left element's texels): a screen effect.
            e.sprite(40, 8, 60, 12, 0x80, 0x80, 0x80, 0x80, 0, 0, 0, 10.0f / 128, 2.0f / 16);
            std::vector<u32> fe, pe;
            const bool eok = run_scene(e, fe) && g_renderer->read_target_scaled(1, 0, 0, 171, 16, pe);
            const auto lit = [&](u32 x, u32 y) { return at(pe, 171, x, y) != word(0, 0, 0, 0x80); };
            const bool right = lit(147, 1) && lit(170, 1) && !lit(146, 1);
            const bool left = lit(0, 1) && lit(19, 1) && !lit(20, 1);
            const bool middle = lit(77, 1) && lit(92, 1) && !lit(76, 1) && !lit(93, 1);
            const bool effect = lit(54, 9) && lit(79, 9) && !lit(53, 9) && !lit(80, 9);
            expect(eok && right && left && middle && effect,
                   "widescreen anchors HUD elements to the picture's edges and keeps a screen effect anamorphic",
                   std::format("right {} left {} middle {} effect {}", right, left, middle, effect));
        }
        // The placement of whole runs of the game's 2D (render/wide_layout.h), on boxes taken from its own frames.
        {
            using render::wide::Draw;
            const auto tex = [](float x0, float y0, float x1, float y1) { return Draw{x0, x1, y0, y1, 1}; };
            const auto flat = [](float x0, float y0, float x1, float y1) { return Draw{x0, x1, y0, y1}; };
            const auto place = [](std::vector<Draw> run) {
                render::wide::place_run(run, 640.0f, 448.0f);
                return run;
            };
            const auto all = [](const std::vector<Draw>& a, size_t from, size_t to, u8 want) {
                for (size_t i = from; i < to; ++i)
                    if (a[i].anchor != want) return false;
                return true;
            };
            // A battle (the command phase, one run: the screen's dim in 8 x 7 untextured tiles, the help bar's untextured
            // band, its text, the command wheel, the party panel, the wheel's button icon).
            std::vector<Draw> battle;
            for (int y = 0; y < 448; y += 64)
                for (int x = 0; x < 640; x += 80) battle.push_back(flat(float(x), float(y), float(x + 80), float(y + 64)));
            for (const auto& b : {flat(233, 379, 485, 448), flat(98, 379, 233, 448), flat(485, 379, 620, 448)}) battle.push_back(b);
            const size_t text = battle.size();
            for (float x = 251; x <= 478; x += 10) battle.push_back(tex(x, 381, x + 26, 407));
            const size_t wheel = battle.size();
            for (const auto& b : {tex(41, 299, 167, 425), tex(12, 271, 169, 387), tex(24, 276, 141, 344), tex(49, 325, 157, 418),
                                  tex(14, 346, 85, 368), tex(126, 352, 198, 370), tex(100, 382, 149, 431), tex(79, 337, 128, 386),
                                  tex(100, 292, 149, 341), tex(149, 281, 198, 330), tex(187, 312, 236, 361), tex(187, 362, 236, 411),
                                  tex(149, 393, 198, 442)})
                battle.push_back(b);
            const size_t party = battle.size();
            for (const auto& b : {tex(476, 19, 567, 113), tex(506, 83, 603, 119), tex(582, 76, 600, 93), tex(566, 76, 584, 93),
                                  tex(511, 87, 548, 109), tex(506, 119, 597, 213), tex(536, 183, 633, 219), tex(612, 176, 630, 193),
                                  tex(541, 187, 578, 209), tex(506, 219, 597, 313), tex(536, 283, 633, 319), tex(612, 276, 630, 293),
                                  tex(541, 287, 578, 315)})
                battle.push_back(b);
            const size_t icon = battle.size();
            battle.push_back(tex(45, 383, 67, 404));
            battle.push_back(tex(41, 379, 121, 407));
            const auto a = place(battle);
            using namespace render::wide;
            expect(all(a, 0, text, kMiddle) && all(a, text, wheel, kMiddle) && all(a, wheel, party, kLeft) &&
                       all(a, party, icon, kRight) && all(a, icon, battle.size(), kLeft),
                   "widescreen: a battle's command wheel goes to the left edge and its party panel to the right, over the "
                   "screen's tiled dim and the help bar");
            // The dormitory's dialogue (a box in 12 pieces, its name's glyphs) and the date panel, one run.
            std::vector<Draw> dorm{tex(20, 320, 273, 342), tex(273, 320, 367, 342), tex(20, 418, 273, 440), tex(273, 418, 367, 440),
                                   tex(367, 320, 620, 342), tex(367, 418, 620, 440), tex(20, 342, 31, 380), tex(31, 342, 610, 380),
                                   tex(20, 380, 31, 418), tex(31, 380, 610, 418), tex(610, 342, 620, 380), tex(610, 380, 620, 418)};
            for (float x = 33; x <= 125; x += 15) dorm.push_back(tex(x, 329, x + 32, 361));
            const size_t date = dorm.size();
            for (const auto& b : {tex(514, 23, 640, 147), tex(390, -8, 646, 73), tex(584, 57, 636, 105), tex(595, 67, 625, 95),
                                  tex(532, 15, 549, 28), tex(491, 29, 622, 56), tex(514, 66, 562, 80), tex(571, 67, 588, 80)})
                dorm.push_back(b);
            const auto d = place(dorm);
            expect(all(d, 0, date, kMiddle) && all(d, date, dorm.size(), kRight),
                   "widescreen: a dialogue box stays whole in the middle and the date panel goes to the right edge");
            // Tartarus: the location label, the party panel and the date panel, one run.
            std::vector<Draw> tartarus{tex(194, 399, 321, 434), tex(-206, 399, 194, 434), tex(14, 415, 23, 423)};
            for (float x = 24; x <= 153; x += 12) tartarus.push_back(tex(x, 403, x + 28, 431));
            const size_t panel = tartarus.size();
            for (const auto& b : {tex(554, 252, 608, 308), tex(578, 273, 629, 312), tex(554, 312, 608, 368), tex(578, 333, 629, 372),
                                  tex(554, 372, 608, 428), tex(578, 393, 629, 432)})
                tartarus.push_back(b);
            const size_t tdate = tartarus.size();
            for (size_t k = date; k < dorm.size(); ++k) tartarus.push_back(dorm[k]);
            const auto t = place(tartarus);
            expect(all(t, 0, panel, kLeft) && all(t, panel, tartarus.size(), kRight) && tdate > panel,
                   "widescreen: Tartarus's location label goes to the left edge, its party and date panels to the right");
            // Full-width art without separate background layers stays one composition in the middle.
            const auto title = place({tex(0, 0, 640, 448), tex(0, 100, 250, 448), tex(60, 330, 200, 420), tex(500, 20, 630, 120)});
            Draw shadow = tex(438, 339, 648, 549);
            Draw pass = shadow;
            shadow.alpha_only = true;
            pass.reads_screen = true;
            const auto effect = place({shadow, pass});
            expect(all(title, 0, 4, kMiddle) && all(effect, 0, 2, kWide),
                   "widescreen: full-width art stays one composition and a screen effect covers the picture");
        }
        // Back to 4:3: the next list without widescreen makes the targets the GS's size again, keeping what they hold.
        Scene d(8, 8);
        d.fill(1, word(1, 2, 3, 0x80));
        std::vector<u32> fd, pd;
        g_renderer->submit(std::move(d.list));
        const bool dok = g_renderer->read_target(1, 0, 0, 8, 8, fd) && !g_renderer->widescreen() &&
                         g_renderer->read_target_scaled(1, 0, 0, 8, 8, pd) && fd == pd &&
                         fd == std::vector<u32>(64, word(1, 2, 3, 0x80));
        expect(dok, "a list without widescreen goes back to 4:3");
    }

    // R-FILTERS: a mesh with a horizontal edge 1/8 pixel below the centre and a sloping edge.
    {
        graphics::MeshTransform t;
        t.raster_w = t.raster_h = 1, t.projection = 2, t.far_plane = 2, t.z_shift = 16;
        t.colour_unit[0] = 240;
        Vertex tri[3] = {{2, 2.125f, 1}, {14, 2.125f, 1}, {2, 14, 1}};
        // Sample inside the first texel's central 1/16 bin so interpolation cannot round across its edge.
        for (auto& v : tri) v.r = v.a = 128, v.u = v.x + (0.5f + 1.0f / 32) / 4;
        std::vector<u32> pixels;
        for (u8 samples : {4, 8}) {
            g_renderer->set_filters({.msaa = samples});
            Scene sc(16, 16);
            auto st = sc.base();
            st.depth_mask = false, st.depth_test = true;
            sc.set(st);
            sc.list.draw_mesh(tri, 3, t);
            sc.sprite(0, 0, 16, 16, 0, 0, 240, 128, 8); // behind: only uncovered samples pass
            const bool ok = run_scene(sc, pixels);
            const u32 edge = ok ? at(pixels, 16, 4, 2) : 0;
            const int red = samples == 4 ? 120 : 90; // 2 of 4 or 3 of 8 samples
            expect(ok && edge == word(red, 0, 240 - red, 128) && at(pixels, 16, 4, 4) == word(240, 0, 0, 128),
                   std::format("{}x MSAA tests depth per sample and resolves mesh edges", samples), hex8(edge));
        }
        g_renderer->set_filters({.fxaa = true});
        Scene sc(16, 16);
        sc.set(sc.base());
        sc.list.draw_mesh(tri, 3, t);
        std::vector<u8> image;
        std::vector<u32> after;
        expect(run_scene(sc, pixels) && g_renderer->present_image(1, 0, 0, 16, 16, 16, 16, image) &&
                   image[4 * (4 * 16 + 4)] == 240 && std::ranges::any_of(image, [](u8 c) { return c > 0 && c < 240; }) &&
                   g_renderer->read_target(1, 0, 0, 16, 16, after) && pixels == after,
               "FXAA smooths a diagonal only in the displayed image");
        // Four texels per pixel along U, constant V. A single tap hits only the first stripe.
        const u32 stripes[] = {240, 0, 240, 0};
        for (u16 taps : {1, 4}) {
            g_renderer->set_filters({.anisotropy = taps});
            Scene stripe(16, 16);
            stripe.texture(3, 4, 1, psm::CT32, stripes, sizeof stripes);
            auto st = stripe.base();
            st.textured = st.bilinear = true, st.texture = 3, st.function = 1;
            stripe.set(st);
            stripe.list.draw_mesh(tri, 3, t);
            const u32 colour = run_scene(stripe, pixels) ? at(pixels, 16, 4, 4) : ~0u;
            expect(colour == (taps == 1 ? 240u : 120u),
                   std::format("{}x anisotropy samples a narrow texture footprint", taps), hex8(colour));
        }
        g_renderer->set_filters({});
    }

    // ---- the threaded renderer gives the same pixels and the statistics count what was drawn ----
    {
        render::RendererOptions threaded_options;
        threaded_options.threaded = true;
        threaded_options.force_warp = options.force_warp;
        std::string why;
        auto threaded = Renderer::create(threaded_options, why);
        bool same = false;
        if (threaded) {
            const auto build = [] {
                Scene sc(16, 16);
                GsState st = sc.base();
                st.blend = true;
                sc.fill(1, word(30, 60, 90, 0x80));
                sc.set(st);
                sc.sprite(2, 2, 14, 14, 200, 100, 50, 0x60);
                return sc;
            };
            Scene a = build(), b = build();
            g_renderer->submit(std::move(a.list));
            threaded->submit(std::move(b.list));
            std::vector<u32> fa, fb;
            threaded->wait_idle();
            same =
                g_renderer->read_target(1, 0, 0, 16, 16, fa) && threaded->read_target(1, 0, 0, 16, 16, fb) && fa == fb;
            const render::FrameStats t = threaded->totals();
            expect(t.draws >= 1 && t.uploads >= 1 && t.targets_made >= 1 && t.vertices == 6,
                   "the renderer's statistics count the draws, uploads, targets and expanded vertices",
                   std::format("{} draws, {} uploads, {} targets, {} vertices", t.draws, t.uploads, t.targets_made,
                               t.vertices));
        }
        expect(same, "a render thread draws the same pixels as the caller's thread");
    }
    check_interpolation(expect);
    check_depth_without_test(expect);
    check_failed_list(expect, options.force_warp);
    check_busy_sink(expect, options.force_warp);
    check_lost_device(expect);
    expect(g_unread_scenes == 0 && g_renderer->first_error().empty(), "every scene was drawn and read back",
           std::format("{} unread {}", g_unread_scenes, g_renderer->first_error()));

    flush();
    g_renderer.reset();
    out.end_array().field("ok", all).end_object();
    return all ? 0 : 1;
}

} // namespace p3fes
