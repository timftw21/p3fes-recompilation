#pragma once
// Dear ImGui with its SDL3 and Direct3D 11 backends (DESIGN.txt section 11), shared by the overlay and the installer.
// One context. The caller serialises everything (the overlay's lock): process_event on the SDL thread, begin_frame
// and render on whichever thread owns the immediate context.

#include <d3d11.h>
#include <wrl/client.h>

#include "common/bytes.h"

union SDL_Event;
struct SDL_Window;
struct ImFont;

namespace p3fes::ui {

class ImGuiHost {
public:
    ~ImGuiHost() { shutdown(); }
    bool init(SDL_Window* window, ID3D11Device* device, ID3D11DeviceContext* context);
    void shutdown();
    bool ready() const { return ready_; }
    void process_event(const SDL_Event& event);
    void begin_frame();
    // Draws the frame's widgets into the render target view.
    void render(ID3D11RenderTargetView* target);
    // The ImGui context's scale on the window's display (1 at 96 dpi); the window's own content scale.
    void set_scale(float scale);
    // What set_scale is multiplied by for the font in use (more for ImGui's small default font).
    float base_scale() const { return base_scale_; }
    // The project icon (ui/app_icon.h) as a texture of `pixels` x `pixels`, made again when the size changes (the
    // display's scale did): drawn at that size it maps texel to pixel. Null when there is none.
    ID3D11ShaderResourceView* icon(u32 pixels);
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> texture(u32 width, u32 height, std::span<const u8> rgba);

private:
    bool ready_ = false;
    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> icon_;
    u32 icon_pixels_ = 0;
    float scale_ = 0, base_scale_ = 1.35f;
};

// The headings' font (Segoe UI Semibold), or null when the machine has none (headings then use the main font).
ImFont* heading_font();

} // namespace p3fes::ui
