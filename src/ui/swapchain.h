#pragma once
// A DXGI flip-model swap chain on a window's HWND (DESIGN.txt sections 4 and 10), shared by the game's presenter
// and the installer. The device is the caller's (the renderer's, or the installer's own).

#include <string>
#include <vector>

#include <d3d11.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include "common/bytes.h"

namespace p3fes::ui {

using Microsoft::WRL::ComPtr;

class SwapChain {
public:
    // Creates the swap chain for `hwnd` at a size in pixels. False with a message when it cannot.
    bool create(ID3D11Device* device, void* hwnd, u32 width, u32 height, std::string& error);
    // Resizes the buffers (the render target view is made again). False on failure.
    bool resize(u32 width, u32 height);
    // Presents the back buffer: with `vsync` after the next refresh, else at once (tearing where the system allows).
    // Returns the HRESULT.
    HRESULT present(bool vsync);
    void reset();
    // The back buffer as RGBA8 (a screenshot of what was just drawn, before the present). False on failure.
    bool read_back(std::vector<u8>& rgba, u32& width, u32& height);

    ID3D11RenderTargetView* rtv() const { return rtv_.Get(); }
    ID3D11Texture2D* back_buffer() const { return back_.Get(); }
    u32 width() const { return width_; }
    u32 height() const { return height_; }
    bool valid() const { return chain_ != nullptr; }
    bool tearing() const { return tearing_; }

private:
    bool make_view();
    ComPtr<IDXGISwapChain1> chain_;
    ComPtr<ID3D11Texture2D> back_;
    ComPtr<ID3D11RenderTargetView> rtv_;
    ComPtr<ID3D11Device> device_;
    u32 width_ = 0, height_ = 0;
    bool tearing_ = false;
};

} // namespace p3fes::ui
