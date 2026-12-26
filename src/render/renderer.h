#pragma once
// The Direct3D 11 renderer (DESIGN.txt section 4): it consumes the native draw lists the bound graphics calls record
// (src/system/draw_list.h) on a render thread with the immediate context. Render targets, textures and palettes are
// D3D11 resources made from the calls that make them: no GS local memory exists. The GS's pixel pipeline (texture
// function, fog, alpha test and its fail modes, destination alpha test, depth test, blend, clamp, masks) is one pixel
// shader on rasterizer-ordered views (src/render/shaders/gs.hlsl); knowledge/render_rules.md records every rule and
// what is UNVERIFIED. Headless runs render offscreen on the GPU (WARP when there is none).

#include <memory>
#include <string>
#include <vector>

#include "common/file.h"
#include "render/filters.h"
#include "system/draw_list.h"

namespace p3fes::mods { struct Textures; }

namespace p3fes::render {

class Renderer;

// What a window needs of the render thread (src/ui/presenter.cpp). Drawing and idle callbacks run on the render thread. The
// immediate context is the sink's to use inside it; none may block for long. The renderer has no window of its own.
class FrameSink {
public:
    virtual ~FrameSink() = default;
    virtual void before_list(Renderer&, const graphics::DrawList&) {}
    // After a list was drawn; `presented` when it ended in a present (the game showing a new display buffer).
    virtual void after_list(Renderer&, const graphics::DrawList&, bool presented) { (void)presented; }
    // Every few milliseconds while no list is waiting: the overlay and the window's own redraws.
    virtual void idle(Renderer&) {}
    // How long the thread waits for a list before it calls idle() again; 0 calls it at once (idle() then paces itself).
    virtual u32 idle_interval_ms() const { return 8; }
    // A list could not be drawn as asked: last_error(), when it is new. For the player to read; must not block.
    virtual void failed(Renderer&, const std::string& message) { (void)message; }
    // The renderer is gone (its thread has ended): the device stays alive in the sink's own references.
    virtual void renderer_closed() {}
};

struct RendererOptions {
    FrameSink* sink = nullptr;          // play: the window; null for headless runs
    // Play, after a restart: the ID3D11Device of the run before, which the window kept (its swap chain and overlay are
    // made on it). The renderer draws on it, from a cleared state, instead of making a device of its own.
    void* device = nullptr;
    bool force_warp = false;            // use WARP even when there is a GPU
    bool debug_layer = false;           // the D3D11 debug layer (run --d3d-debug)
    bool threaded = true;               // a render thread; false: draw lists run on the caller's thread at submit
    fs::path screenshot_dir;            // where screenshots go (empty: none can be taken)
    std::vector<u64> screenshot_frames; // the presents to write a PNG of
    u64 screenshot_every = 0;           // and every Nth present, 0: none
    std::vector<u64> hash_frames;       // the presents whose displayed image is hashed (the benchmark's fingerprint)
    // The internal resolution scale (an enhancement, knowledge/render_rules.md R-SCALE): every render target holds
    // scale x scale pixels for each of the GS's. 1 is the reference; at most 8.
    u32 scale = 1;
    Filters filters;
    std::shared_ptr<const mods::Textures> replacements;
};

struct DeviceInfo {
    std::string adapter;
    bool warp = false;
    bool rov = false; // rasterizer-ordered views are supported
    u32 feature_level = 0;
    u64 video_memory = 0;
};

// What the renderer did for one list (one frame): the statistics next to the step 3 summary (DESIGN.txt section 7).
struct FrameStats {
    u64 frame = 0;
    u64 commands = 0, draws = 0, vertices = 0, state_changes = 0, texture_uploads = 0, texture_cache_hits = 0,
        palette_uploads = 0, target_switches = 0, clears = 0, uploads = 0, readbacks = 0, targets_made = 0,
        skipped_draws = 0, mesh_draws = 0, skinned_draws = 0, bone_uploads = 0;
    double gpu_ms = -1; // -1: not measured
    double cpu_ms = -1; // the render thread's time to record and submit the list (-1: not measured)
    bool present = false;
    bool operator==(const FrameStats&) const = default;
};

struct ScreenshotRecord {
    u64 frame = 0;
    fs::path path;
    u32 width = 0, height = 0;
    bool ok = false;
    std::string error;
};

class Renderer {
public:
    // Creates the device, shaders and fixed pipeline states. Draw-list resources are allocated on use.
    // Tries WARP when hardware lacks rasterizer-ordered views. Returns null with an error if initialization fails.
    static std::unique_ptr<Renderer> create(const RendererOptions& options, std::string& error);
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    const DeviceInfo& device() const;

    // The internal resolution scale (R-SCALE), 1 to 8: taken at the start of the next list, which resamples the render
    // targets that exist. Any thread. scale() is the one the last list was drawn at (lowered when a target would pass
    // D3D11's 16,384-pixel limit).
    void set_scale(u32 scale);
    u32 scale() const;
    // Like scale, taken at the start of the next list. The getter reports the last list's settings.
    void set_filters(Filters filters);
    Filters filters() const;
    // Whether the last list was drawn in widescreen (R-WIDE): each list says so itself (graphics::DrawList::widescreen).
    bool widescreen() const;

    // Draws the list (and takes the screenshots it asks for). With a render thread this returns when the list is
    // queued.
    void submit(graphics::DrawList&& list);
    // Submit a list ending in Readback and return its unscaled pixels before the guest resumes.
    bool submit_readback(graphics::DrawList&& list, std::vector<u32>& pixels);
    // After submit(std::move(list)): replaces `list` (moved from, with no capacity) by a list already drawn, cleared, whose
    // vectors keep their capacity, so the next frame is recorded without growing every vector again. False when there is no
    // such list (the caller clears its own).
    bool recycle(graphics::DrawList& list);
    // Waits until every submitted list has been drawn. Inside a frame sink, reads see the current point in
    // the command stream and never wait for the callback itself or a later list.
    void wait_idle();

    // The words of a rectangle of a render target as the GS keeps them (R in the low byte, A in the high byte for a
    // frame buffer; the Z the GS keeps for a depth buffer). Waits for the drawing first. False for an unknown handle.
    // At a scale above 1 each word is the top left pixel of the GS pixel's block (its sample point is the GS's).
    bool read_target(graphics::Handle target, u32 x, u32 y, u32 w, u32 h, std::vector<u32>& words);
    // The same rectangle in the target's own pixels (scale x scale for each of the GS's).
    bool read_target_scaled(graphics::Handle target, u32 x, u32 y, u32 w, u32 h, std::vector<u32>& words);
    // The display buffer as an RGBA8 image of out_w x out_h (the presentation pass: bilinear stretch of the display
    // area (x, y, w, h, in the GS's pixels) of the target; averaged when it is larger). Waits for the drawing first.
    bool present_image(graphics::Handle target, u32 x, u32 y, u32 w, u32 h, u32 out_w, u32 out_h,
                       std::vector<u8>& rgba);
    // Writes the last presented display buffer to a PNG (4:3 at the buffer's width times the scale). Waits for the drawing
    // first.
    bool screenshot_last(const fs::path& path, std::string& error);
    bool has_presented() const;

    // ---- for a FrameSink, on the render thread only ----
    void* d3d_device() const;  // ID3D11Device*
    void* d3d_context() const; // ID3D11DeviceContext*, the immediate context
    // The scaled presentation size, 4:3 in the original mode or 16:9 in widescreen.
    bool presented_size(u32& width, u32& height) const;
    // Draws the last presented display area, stretched to width x height, into an ID3D11RenderTargetView (the
    // presentation pass). False when nothing was presented.
    bool draw_presented(void* render_target_view, u32 width, u32 height);
    // The same image as RGBA8 (a screenshot), without waiting for the drawing.
    bool capture_presented(std::vector<u8>& rgba, u32& width, u32& height);
    // The statistics of the list `lag` lists back (0 the latest); the GPU time of a list is known a few lists later.
    FrameStats recent_stats(size_t lag) const;

    // Every list's, in order, after wait_idle(). With a sink (play) only the last 64: a session has no end.
    std::vector<FrameStats> frame_stats() const;
    std::vector<ScreenshotRecord> screenshots() const;
    // SHA-256 (as hex) of the displayed image (RGBA8, 4:3 at the buffer's width) at each present RendererOptions::
    // hash_frames named, in present order. After wait_idle().
    std::vector<std::pair<u64, std::string>> image_hashes() const;
    // The render thread's native handle (null without a thread), for the sampling profiler.
    void* thread_handle() const;
    // The process's use of the adapter's local video memory in bytes (0 when the adapter cannot say).
    u64 video_memory_in_use() const;
    // What went wrong with the last list (empty after a good one), and the first thing that went wrong in the run, which
    // stays: a headless run that has one did not draw what it was asked to.
    std::string last_error() const;
    std::string first_error() const;
    // The device is gone (a driver update, a reset). Nothing is drawn any more, and a new renderer needs a new device. Any
    // thread.
    bool device_lost() const;
    // Totals over every frame so far.
    FrameStats totals() const;

private:
    Renderer();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// stb_image_write's PNG encoder behind one function (src/render/png.cpp).
bool write_png(const fs::path& path, u32 width, u32 height, const u8* rgba, std::string& error);

} // namespace p3fes::render
