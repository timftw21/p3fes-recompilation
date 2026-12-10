#pragma once
// The window's side of the renderer (DESIGN.txt sections 4 and 10): the render thread's frame sink. Each present of
// the game draws the display buffer at 4:3 (16:9 in widescreen) into a texture of its own, then letterboxes it (in any window
// size) into the swap chain's back buffer, draws the overlay and presents. While the game is paused (the overlay is
// open) or has stopped, the same composition repeats from the last image. After the renderer has gone (the game
// stopped and its services were torn down) the SDL thread composes from the presenter's own image.
// One lock (App::mutex) covers the swap chain, the overlay and the settings.

#include <atomic>
#include <string>
#include <vector>

#include "render/renderer.h"
#include "ui/swapchain.h"

struct SDL_Window;

namespace p3fes::ui {

class App;

class Presenter final : public render::FrameSink {
public:
    explicit Presenter(App& app) : app_(app) {}
    ~Presenter() override;

    // ---- render thread (FrameSink) ----
    void before_list(render::Renderer& renderer, const graphics::DrawList& list) override;
    void after_list(render::Renderer& renderer, const graphics::DrawList& list, bool presented) override;
    void idle(render::Renderer& renderer) override;
    void renderer_closed() override;

    // ---- SDL thread ----
    void request_redraw() { dirty_.store(true); }
    // Composes from the last image once the renderer is gone (a no-op while it lives). False when there is no device.
    bool compose_standalone();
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
    // Compositions skipped because the display had not yet taken the previous frame.
    u64 frames_skipped() const { return skipped_.load(); }
    double last_render_ms() const { return last_render_ms_.load(); }
    std::string error() const;

private:
    void compose(render::Renderer* renderer, bool new_frame);
    bool ensure_device(render::Renderer& renderer);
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
    std::atomic<bool> alive_{false}, dirty_{true}, capture_wanted_{false}, capture_ready_{false};
    std::atomic<u64> composed_{0}, skipped_{0};
    std::atomic<double> last_render_ms_{0};
    std::vector<u8> capture_rgba_;
    u32 capture_w_ = 0, capture_h_ = 0;
    mutable std::string error_;
    double list_start_ms_ = 0;
};

} // namespace p3fes::ui
