#pragma once
// Dear ImGui with its SDL3 and Direct3D 11 backends (DESIGN.txt section 11), shared by the overlay and the installer.
// One context. The caller serialises everything (the overlay's lock): process_event on the SDL thread, begin_frame
// and render on whichever thread owns the immediate context.

#include <d3d11.h>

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

private:
    bool ready_ = false;
    ID3D11DeviceContext* context_ = nullptr;
    float scale_ = 0, base_scale_ = 1.35f;
};

// The headings' font (Segoe UI Semibold), or null when the machine has none (headings then use the main font).
ImFont* heading_font();

} // namespace p3fes::ui
