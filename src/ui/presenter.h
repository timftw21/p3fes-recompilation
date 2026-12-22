#pragma once
// The window's side of the renderer (DESIGN.txt sections 4 and 10): the render thread's frame sink. Each present of
// the game draws the display buffer at 4:3 (16:9 in widescreen) into a texture of its own, then letterboxes it (in any window
// size) into the swap chain's back buffer, draws the overlay and presents. While the settings or the stop window are
// open the idle ticks compose once a refresh, each with the game's newest image (the game runs on under them: K-PAUSE).
// Otherwise the overlay rides on the game's compositions and adds none while the game presents; when the game has shown
// nothing for a while (the boot, a load) the idle ticks compose it over the last image. After the renderer has gone (the
// game stopped and its services were torn down) the SDL thread composes from the presenter's own image.
// One lock (App::mutex) covers the swap chain, the overlay and the settings.

#include <array>
#include <atomic>
#include <string>
#include <vector>

#include "render/renderer.h"
#include "ui/swapchain.h"

struct SDL_Window;

namespace p3fes::ui {

class App;

// What the technical overlay (F3) shows of the renderer: kept by the render thread at each of the game's presents and
// read by the overlay, both under App's lock.
struct LiveStats {
    static constexpr size_t kHistory = 120;
    std::array<float, kHistory> interval_ms{}; // host time between the game's presents, oldest first
    size_t count = 0;                          // intervals recorded so far (at most kHistory)
    double last_present_ms = 0;
    double render_ms = 0, gpu_ms = -1; // the render thread's time for the last list; the GPU's, a few lists back
    u64 draws = 0, mesh_draws = 0, vertices = 0, state_changes = 0, texture_uploads = 0, target_switches = 0;
    u32 scale = 1, image_w = 0, image_h = 0;
    bool widescreen = false, warp = false;
    std::string adapter;
    u64 video_memory = 0;
    double video_memory_at_ms = 0;
};

class Presenter final : public render::FrameSink {
public:
    explicit Presenter(App& app) : app_(app) {}
    ~Presenter() override;

    // ---- render thread (FrameSink) ----
    void before_list(render::Renderer& renderer, const graphics::DrawList& list) override;
    void after_list(render::Renderer& renderer, const graphics::DrawList& list, bool presented) override;
    void idle(render::Renderer& renderer) override;
    u32 idle_interval_ms() const override;
    void failed(render::Renderer& renderer, const std::string& message) override;
    void renderer_closed() override;

    // ---- SDL thread ----
    void request_redraw() { dirty_.store(true); }
    // Composes from the last image once the renderer is gone (a no-op while it lives). False when there is no device.
    bool compose_standalone();
    // A restart: the device the next run's renderer is to draw on (RendererOptions::device; null before the first run),
    // after the last renderer has closed. The SDL thread leaves the device's context to that renderer from here on, so
    // nothing is composed until it draws. Null after a loss too, with everything made on the lost device let go: that
    // renderer then makes a device of its own.
    void* lend_device();
    // The graphics device is gone for good (its driver was updated or reset): error() says why, and nothing is composed
    // until a run with a new device.
    bool device_lost() const { return lost_.load(); }
    // The run's EE thread has ended (joined), whether or not its renderer ever started: the SDL thread composes again.
    void run_ended() { lent_.store(false); }
    bool renderer_alive() const { return alive_.load(); }
    bool has_device() const { return device_ != nullptr; }
    // The next composed frame's back buffer, as RGBA8 (the smoke test's screenshot). Set before the window shows the
    // frame; take_capture() returns true once it has been taken.
    void request_capture() {
        capture_ready_.store(false);
        capture_wanted_.store(true);
        dirty_.store(true);
    }
    bool take_capture(std::vector<u8>& rgba, u32& width, u32& height);
    u64 frames_composed() const { return composed_.load(); }
    // The game's presents composed so far (frames_composed also counts the overlay's own).
    u64 game_presents() const { return game_presents_.load(); }
    // Process creation to the first game picture, read after the render thread has stopped.
    double first_frame_ms() const { return first_frame_ms_; }
    // Compositions skipped because the display had not yet taken the previous frame.
    u64 frames_skipped() const { return skipped_.load(); }
    double last_render_ms() const { return last_render_ms_.load(); }
    // Under App's lock.
    const LiveStats& live_stats() const { return stats_; }
    std::string error() const;

private:
    // `wait_for_display`: with VSync, wait up to one refresh for the display to take the last frame instead of skipping.
    void compose(render::Renderer* renderer, bool new_frame, bool wait_for_display = false);
    bool ensure_device(render::Renderer& renderer);
    bool device_works();
    void drop_device();
    bool make_resources();
    bool ensure_game_texture(u32 w, u32 h);
    void letterbox(u32 target_w, u32 target_h);

    App& app_;
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    SwapChain chain_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> game_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> game_rtv_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> game_srv_;
    u32 game_w_ = 0, game_h_ = 0;
    bool have_game_ = false;
    std::atomic<bool> alive_{false}, dirty_{true}, capture_wanted_{false}, capture_ready_{false}, lent_{false};
    std::atomic<bool> lost_{false};
    std::atomic<bool> game_pending_{false}; // a game frame's composition was skipped; the next one shows it
    std::atomic<u64> composed_{0}, skipped_{0}, game_presents_{0};
    double first_frame_ms_ = -1;
    double last_present_ms_ = 0; // render thread: when the game's last present was composed
    std::atomic<double> last_render_ms_{0};
    std::vector<u8> capture_rgba_;
    u32 capture_w_ = 0, capture_h_ = 0;
    mutable std::string error_;
    double list_start_ms_ = 0;
    u64 next_frame_ns_ = 0;
    u64 next_overlay_ns_ = 0; // render thread: the earliest the overlay's next composition of its own may start
    u32 paced_millihz_ = 0;
    LiveStats stats_;
    void record_stats(render::Renderer& renderer, double render_ms);
};

} // namespace p3fes::ui
