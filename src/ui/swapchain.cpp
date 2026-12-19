#include "ui/swapchain.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <format>

namespace p3fes::ui {

namespace {
constexpr DXGI_FORMAT kFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr UINT kBuffers = 3;
} // namespace

UINT SwapChain::flags() const {
    return (tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0) |
           (non_blocking_ ? DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT : 0);
}

bool SwapChain::create(ID3D11Device* device, void* hwnd, u32 width, u32 height, std::string& error, bool non_blocking) {
    reset();
    device_ = device;
    non_blocking_ = non_blocking;
    interval_ = 1;
    if (const char* v = std::getenv("P3FES_SYNC_INTERVAL")) interval_ = std::clamp<UINT>(std::atoi(v), 1, 4);
    ComPtr<IDXGIDevice1> dxgi_device;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi_device))) || FAILED(dxgi_device->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) {
        error = "the Direct3D device has no DXGI factory";
        return false;
    }
    ComPtr<IDXGIFactory5> factory5;
    if (SUCCEEDED(factory.As(&factory5))) {
        BOOL allowed = FALSE;
        if (SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allowed, sizeof(allowed))))
            tearing_ = allowed != FALSE;
    }
    DXGI_SWAP_CHAIN_DESC1 d{};
    d.Width = std::max<u32>(width, 1), d.Height = std::max<u32>(height, 1);
    d.Format = kFormat;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = kBuffers;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    d.Flags = flags();
    const HRESULT hr = factory->CreateSwapChainForHwnd(device, static_cast<HWND>(hwnd), &d, nullptr, nullptr, &chain_);
    if (FAILED(hr)) {
        error = std::format("the swap chain could not be created (HRESULT 0x{:08x})", static_cast<u32>(hr));
        return false;
    }
    factory->MakeWindowAssociation(static_cast<HWND>(hwnd), DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    if (non_blocking_) {
        // One frame queued at most; the semaphore counts the frames the display has taken.
        ComPtr<IDXGISwapChain2> chain2;
        if (FAILED(chain_.As(&chain2)) || FAILED(chain2->SetMaximumFrameLatency(1)) ||
            !(latency_ = chain2->GetFrameLatencyWaitableObject())) {
            error = "the swap chain has no frame latency waitable object";
            reset();
            return false;
        }
    } else {
        dxgi_device->SetMaximumFrameLatency(1);
    }
    width_ = d.Width, height_ = d.Height;
    if (!make_view()) {
        error = "the swap chain's back buffer could not be used";
        return false;
    }
    return true;
}

bool SwapChain::make_view() {
    rtv_.Reset();
    back_.Reset();
    if (FAILED(chain_->GetBuffer(0, IID_PPV_ARGS(&back_)))) return false;
    return SUCCEEDED(device_->CreateRenderTargetView(back_.Get(), nullptr, &rtv_));
}

bool SwapChain::resize(u32 width, u32 height) {
    if (!chain_) return false;
    width = std::max<u32>(width, 1), height = std::max<u32>(height, 1);
    if (width == width_ && height == height_) return true;
    ComPtr<ID3D11DeviceContext> ctx;
    device_->GetImmediateContext(&ctx);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    rtv_.Reset();
    back_.Reset();
    ctx->Flush();
    if (FAILED(chain_->ResizeBuffers(kBuffers, width, height, kFormat, flags()))) return false;
    width_ = width, height_ = height;
    return make_view();
}

bool SwapChain::ready(u32 timeout_ms) {
    if (!chain_ || !latency_) return chain_ != nullptr;
    if (timeout_ms == 0) return WaitForSingleObjectEx(latency_, 0, FALSE) == WAIT_OBJECT_0;
    // A wait's own time-out follows the system timer (15.6 ms a tick unless something raised its resolution), so a wait of
    // one refresh can end before the refresh it waits for. A high-resolution timer of the waiting thread bounds it instead.
    struct Timer {
        HANDLE handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        ~Timer() {
            if (handle) CloseHandle(handle);
        }
    };
    thread_local Timer timer;
    LARGE_INTEGER due{};
    due.QuadPart = -static_cast<LONGLONG>(timeout_ms) * 10'000; // relative, in 100 ns units
    if (!timer.handle || !SetWaitableTimer(timer.handle, &due, 0, nullptr, nullptr, FALSE))
        return WaitForSingleObjectEx(latency_, timeout_ms, FALSE) == WAIT_OBJECT_0;
    const HANDLE handles[2] = {latency_, timer.handle}; // both signalled: the first, the slot
    return WaitForMultipleObjectsEx(2, handles, FALSE, INFINITE, FALSE) == WAIT_OBJECT_0;
}

HRESULT SwapChain::present(bool vsync) {
    if (!chain_) return E_FAIL;
    return chain_->Present(vsync ? interval_ : 0, (!vsync && tearing_) ? DXGI_PRESENT_ALLOW_TEARING : 0);
}

bool SwapChain::read_back(std::vector<u8>& rgba, u32& width, u32& height) {
    if (!back_) return false;
    D3D11_TEXTURE2D_DESC td{};
    back_->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    ComPtr<ID3D11DeviceContext> ctx;
    device_->GetImmediateContext(&ctx);
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &staging))) return false;
    ctx->CopyResource(staging.Get(), back_.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    width = td.Width, height = td.Height;
    rgba.resize(static_cast<size_t>(width) * height * 4);
    for (u32 y = 0; y < height; ++y)
        std::memcpy(rgba.data() + static_cast<size_t>(y) * width * 4,
                    static_cast<const u8*>(m.pData) + static_cast<size_t>(y) * m.RowPitch,
                    static_cast<size_t>(width) * 4);
    ctx->Unmap(staging.Get(), 0);
    return true;
}

void SwapChain::reset() {
    if (latency_) CloseHandle(latency_);
    latency_ = nullptr;
    rtv_.Reset();
    back_.Reset();
    chain_.Reset();
    device_.Reset();
    width_ = height_ = 0;
}

} // namespace p3fes::ui
