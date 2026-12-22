#include "ui/presenter.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>
#include <format>

#include <SDL3/SDL.h>

#include "system/draw_list.h"
#include "system/pacer.h"
#include "ui/app.h"
#include "ui/capture.h"
#include "ui/overlay.h"

#include "ui_present_ps.h"
#include "ui_present_vs.h"

namespace p3fes::ui {

namespace {

double now_ms() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

Presenter::~Presenter() = default;

std::string Presenter::error() const { return error_; }

bool Presenter::ensure_device(render::Renderer& renderer) {
    if (device_) return true;
    auto* dev = static_cast<ID3D11Device*>(renderer.d3d_device());
    auto* ctx = static_cast<ID3D11DeviceContext*>(renderer.d3d_context());
    if (!dev || !ctx) return false;
    device_ = dev;
    context_ = ctx;
    return make_resources();
}

bool Presenter::make_resources() {
    if (FAILED(device_->CreateVertexShader(g_ui_vs, sizeof(g_ui_vs), nullptr, &vs_)) ||
        FAILED(device_->CreatePixelShader(g_ui_ps, sizeof(g_ui_ps), nullptr, &ps_))) {
        error_ = "the window's shaders could not be created";
        return false;
    }
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device_->CreateSamplerState(&sd, &sampler_))) {
        error_ = "the window's sampler could not be created";
        return false;
    }
    return true;
}

// A lost device stays lost: DXGI refuses each present from then on, and the renderer cannot draw or make anything.
bool Presenter::device_works() {
    if (lost_.load()) return false;
    const HRESULT reason = device_->GetDeviceRemovedReason();
    if (reason == S_OK) return true;
    switch (reason) {
    case DXGI_ERROR_DEVICE_HUNG:
    case DXGI_ERROR_DEVICE_RESET: error_ = "the graphics device stopped responding and was reset"; break;
    case DXGI_ERROR_DEVICE_REMOVED: error_ = "the graphics device was removed or its driver was updated"; break;
    default:
        error_ = std::format("the graphics driver failed (HRESULT 0x{:08x})", static_cast<u32>(reason));
        break;
    }
    lost_.store(true);
    return false;
}

// Lets go of the lost device and all that was made on it, under App's lock, once no renderer draws on it. The window can
// only take a new swap chain when the old one is destroyed, which the context puts off until it is flushed.
void Presenter::drop_device() {
    app_.overlay().shutdown();
    context_->ClearState();
    chain_.reset();
    vs_.Reset(), ps_.Reset(), sampler_.Reset();
    game_.Reset(), game_rtv_.Reset(), game_srv_.Reset();
    context_->Flush();
    context_.Reset();
    device_.Reset();
    lost_.store(false);
}

bool Presenter::ensure_game_texture(u32 w, u32 h) {
    if (game_ && game_w_ == w && game_h_ == h) return true;
    game_.Reset();
    game_rtv_.Reset();
    game_srv_.Reset();
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w, td.Height = h;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &game_)) ||
        FAILED(device_->CreateRenderTargetView(game_.Get(), nullptr, &game_rtv_)) ||
        FAILED(device_->CreateShaderResourceView(game_.Get(), nullptr, &game_srv_))) {
        game_.Reset();
        return false;
    }
    game_w_ = w, game_h_ = h;
    return true;
}

// The game's image (4:3, or 16:9 in widescreen: its texture's shape) in the largest centred rectangle of the back buffer
// that holds it.
void Presenter::letterbox(u32 target_w, u32 target_h) {
    u32 vw = target_w, vh = target_h;
    const u64 iw = std::max<u32>(game_w_, 1), ih = std::max<u32>(game_h_, 1);
    if (static_cast<u64>(target_w) * ih > static_cast<u64>(target_h) * iw)
        vw = static_cast<u32>(target_h * iw / ih);
    else
        vh = static_cast<u32>(target_w * ih / iw);
    const D3D11_VIEWPORT vp{static_cast<float>((target_w - vw) / 2),
                            static_cast<float>((target_h - vh) / 2),
                            static_cast<float>(vw),
                            static_cast<float>(vh),
                            0,
                            1};
    context_->RSSetViewports(1, &vp);
    const D3D11_RECT rect{0, 0, static_cast<LONG>(target_w), static_cast<LONG>(target_h)};
    context_->RSSetScissorRects(1, &rect);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(vs_.Get(), nullptr, 0);
    context_->PSSetShader(ps_.Get(), nullptr, 0);
    ID3D11SamplerState* sampler = sampler_.Get();
    context_->PSSetSamplers(15, 1, &sampler);
    ID3D11ShaderResourceView* srv = game_srv_.Get();
    context_->PSSetShaderResources(0, 1, &srv);
    context_->Draw(3, 0);
    ID3D11ShaderResourceView* none = nullptr;
    context_->PSSetShaderResources(0, 1, &none);
}

void Presenter::compose(render::Renderer* renderer, bool new_frame, bool wait_for_display) {
    bool vsync = true;
    HRESULT hr = S_OK;
    {
        std::unique_lock lock(app_.ui_mutex());
        if (!device_ || !device_works()) return;
        u32 pw = 0, ph = 0;
        app_.window_pixel_size(pw, ph);
        if (pw == 0 || ph == 0) return; // minimised
        if (!chain_.valid()) {
            void* hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(app_.window()),
                                                SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
            std::string why;
            if (!hwnd || !chain_.create(device_.Get(), hwnd, pw, ph, why, true)) {
                error_ = why.empty() ? "the window has no handle" : why;
                return;
            }
        } else if (chain_.width() != pw || chain_.height() != ph) {
            if (!chain_.resize(pw, ph)) {
                error_ = "the swap chain could not be resized";
                return;
            }
        }
        vsync = app_.vsync();
        // A zero-time poll just before refresh would drop this whole frame. In enhanced VSync play, and while the
        // overlay composes at the display's rate, let DXGI signal the slot, bounded to one refresh in case the display
        // stalls. This thread owns the swap chain. Keep the window responsive during the wait.
        const u32 monitor = app_.monitor_millihz();
        const bool wait = vsync && (wait_for_display || (new_frame && paced_millihz_ && monitor));
        const u32 wait_ms = wait ? (monitor ? (999'999 + monitor) / monitor : 17) : 0;
        if (wait_ms) lock.unlock();
        const bool ready = chain_.ready(wait_ms);
        if (wait_ms) lock.lock();
        if (!ready) {
            dirty_.store(true);
            ++skipped_;
            if (new_frame) game_pending_.store(true); // shown, and counted, by the next composition
            return;
        }

        // The game's image: the present pass of the renderer into a 4:3 texture of its own, at the image's size, or at
        // the window's when a scaled image is larger (the present pass then averages it down: R-SCALE).
        u32 gw = 0, gh = 0;
        bool have_size = renderer && renderer->presented_size(gw, gh);
        if (have_size) {
            const u32 fit_w = std::min(pw, static_cast<u32>(static_cast<u64>(ph) * gw / std::max<u32>(gh, 1)));
            if (fit_w >= 1 && gw > fit_w) gh = std::max<u32>(1, static_cast<u32>(static_cast<u64>(gh) * fit_w / gw)), gw = fit_w;
        }
        if (have_size && ensure_game_texture(gw, gh)) {
            if (renderer->draw_presented(game_rtv_.Get(), gw, gh)) {
                have_game_ = true;
                // Only the new run can be in Starting. A late frame from the
                // old renderer or a skipped composition must not end the screen.
                if (app_.overlay().restart_stage() == Overlay::RestartStage::Starting)
                    app_.overlay().set_restart(Overlay::RestartStage::None);
            }
        }
        ID3D11RenderTargetView* rtv = chain_.rtv();
        context_->OMSetRenderTargets(1, &rtv, nullptr);
        const float black[4] = {0, 0, 0, 1};
        context_->ClearRenderTargetView(rtv, black);
        if (have_game_) letterbox(chain_.width(), chain_.height());
        app_.overlay().render(device_.Get(), context_.Get(), rtv, chain_.width(), chain_.height());

        if (capture_wanted_.exchange(false)) {
            D3D11_TEXTURE2D_DESC td{};
            chain_.back_buffer()->GetDesc(&td);
            td.Usage = D3D11_USAGE_STAGING;
            td.BindFlags = 0;
            td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            td.MiscFlags = 0;
            Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
            if (SUCCEEDED(device_->CreateTexture2D(&td, nullptr, &staging))) {
                context_->CopyResource(staging.Get(), chain_.back_buffer());
                D3D11_MAPPED_SUBRESOURCE m{};
                if (SUCCEEDED(context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) {
                    capture_rgba_.resize(static_cast<size_t>(td.Width) * td.Height * 4);
                    for (u32 y = 0; y < td.Height; ++y)
                        std::memcpy(capture_rgba_.data() + static_cast<size_t>(y) * td.Width * 4,
                                    static_cast<const u8*>(m.pData) + static_cast<size_t>(y) * m.RowPitch,
                                    static_cast<size_t>(td.Width) * 4);
                    context_->Unmap(staging.Get(), 0);
                    capture_w_ = td.Width, capture_h_ = td.Height;
                    capture_ready_.store(true);
                }
            }
        }
    }
    hr = chain_.present(vsync);
    // A game frame whose own composition was skipped is first shown by this one (the presentation pass draws the newest
    // image).
    if (hr == S_OK && renderer && (game_pending_.exchange(false) || new_frame)) {
        if (first_frame_ms_ < 0 && have_game_) {
            // Include process startup, SDL and device creation. FILETIME counts 100 ns intervals.
            FILETIME now, created, exited, kernel, user;
            GetSystemTimePreciseAsFileTime(&now);
            if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
                first_frame_ms_ = static_cast<double>(std::bit_cast<s64>(now) - std::bit_cast<s64>(created)) / 10'000;
        }
        game_presents_.fetch_add(1, std::memory_order_relaxed);
        std::lock_guard lock(app_.ui_mutex());
        record_stats(*renderer, last_render_ms_.load(std::memory_order_relaxed));
    }
    composed_.fetch_add(1);
    if (FAILED(hr)) {
        std::lock_guard lock(app_.ui_mutex());
        device_works();
    }
}

bool Presenter::take_capture(std::vector<u8>& rgba, u32& width, u32& height) {
    std::lock_guard lock(app_.ui_mutex());
    if (!capture_ready_.load()) return false;
    rgba = capture_rgba_;
    width = capture_w_, height = capture_h_;
    return true;
}

// The renderer could not draw a list as asked: the overlay says why. For a lost device it can say nothing any more, and
// the SDL thread takes over (App::run_game_loop).
void Presenter::failed(render::Renderer&, const std::string& message) {
    std::lock_guard lock(app_.ui_mutex());
    if (!device_ || device_works()) app_.toast(message);
}

void Presenter::before_list(render::Renderer& renderer, const graphics::DrawList& list) {
    list_start_ms_ = now_ms();
    renderer.set_scale(app_.render_scale()); // taken by this list when the player changed it
    renderer.set_filters(app_.render_filters());
    if (!list.offscreen_tick) app_.captures().before_list(list);
}

void Presenter::after_list(render::Renderer& renderer, const graphics::DrawList& list, bool presented) {
    if (list.offscreen_tick) return;
    const double render_ms = now_ms() - list_start_ms_;
    // The EE clock keeps pacing NTSC blanks. Space the extra frames on the display thread,
    // outside the UI lock, so drawing several in a tick does not present them in a burst.
    const bool sync_to_display = app_.vsync() && list.fps_millihz == app_.monitor_millihz();
    if (presented && list.fps_millihz && !sync_to_display) {
        auto& clock = system::host_pacer_clock();
        const u64 now = clock.now_ns();
        const u64 period = 1'000'000'000'000ull / list.fps_millihz;
        // The first sample is one period into the tick. Allow that lead time so the next batch
        // from the simulation is ready before its first frame is due.
        if (paced_millihz_ != list.fps_millihz || now > next_frame_ns_ + period) next_frame_ns_ = now + period;
        if (now < next_frame_ns_) clock.sleep_until_ns(next_frame_ns_);
        next_frame_ns_ += period;
    } else if (presented) next_frame_ns_ = 0;
    paced_millihz_ = list.fps_millihz;
    last_render_ms_.store(render_ms, std::memory_order_relaxed);
    {
        std::lock_guard lock(app_.ui_mutex());
        alive_.store(true);
        lent_.store(false);
        if (!ensure_device(renderer)) return;
    }
    app_.captures().after_list(renderer, presented, render_ms);
    if (presented) {
        dirty_.store(false); // set again when the composition is skipped
        last_present_ms_ = now_ms();
        // While the overlay composes at the display's rate its last frame holds the slot: the game's waits for the
        // next refresh rather than being skipped.
        compose(&renderer, true, app_.overlay().wants_event());
    }
}

// The technical overlay's numbers at one of the game's presents (under App's lock). The adapter's memory is asked for once
// a second.
void Presenter::record_stats(render::Renderer& renderer, double render_ms) {
    LiveStats& s = stats_;
    const double now = now_ms();
    if (s.last_present_ms > 0) {
        if (s.count == LiveStats::kHistory)
            std::rotate(s.interval_ms.begin(), s.interval_ms.begin() + 1, s.interval_ms.end());
        else
            ++s.count;
        s.interval_ms[s.count - 1] = static_cast<float>(now - s.last_present_ms);
    }
    s.last_present_ms = now;
    const render::FrameStats f = renderer.recent_stats(0);
    s.render_ms = render_ms;
    s.gpu_ms = renderer.recent_stats(3).gpu_ms; // a list's GPU time is known a few lists later
    s.draws = f.draws, s.mesh_draws = f.mesh_draws, s.vertices = f.vertices, s.state_changes = f.state_changes;
    s.texture_uploads = f.texture_uploads, s.target_switches = f.target_switches;
    s.scale = renderer.scale(), s.widescreen = renderer.widescreen();
    if (!renderer.presented_size(s.image_w, s.image_h)) s.image_w = s.image_h = 0;
    if (s.adapter.empty()) s.adapter = renderer.device().adapter, s.warp = renderer.device().warp;
    if (now - s.video_memory_at_ms > 1000.0) s.video_memory = renderer.video_memory_in_use(), s.video_memory_at_ms = now;
}

// While the settings or the stop window take input, idle() composes once a refresh, so they answer at the display's
// rate; the render thread then calls it without waiting between lists.
u32 Presenter::idle_interval_ms() const { return app_.overlay().wants_event() ? 0 : 8; }

// Between lists: any redraw the window asked for, and the overlay. While the settings or the stop window are open they
// are composed at the display's rate, each composition with the game's newest image (a game frame waits at most one
// refresh: after_list). Otherwise the overlay (the technical overlay, a message) is drawn with the game's own presents,
// and composed by itself only when the game has shown nothing for a while, so it never takes a refresh from the game.
void Presenter::idle(render::Renderer& renderer) {
    constexpr double kGameQuietMs = 100; // six blanks: a game slowed to one frame in three or four still carries it
    {
        std::lock_guard lock(app_.ui_mutex());
        alive_.store(true);
        lent_.store(false);
        if (!ensure_device(renderer)) return;
    }
    if (app_.overlay().wants_event()) {
        // The swap chain's waitable object aligns each composition to a refresh. The floor (half a refresh with VSync, a
        // whole one without) keeps a window the display does not wait for (VSync off, hidden, minimised) from composing
        // faster than the display.
        auto& clock = system::host_pacer_clock();
        const u32 monitor = app_.monitor_millihz();
        const u64 period = 1'000'000'000'000ull / (monitor ? monitor : 60'000);
        if (clock.now_ns() < next_overlay_ns_) clock.sleep_until_ns(next_overlay_ns_);
        next_overlay_ns_ = clock.now_ns() + (app_.vsync() ? period / 2 : period);
        dirty_.store(false);
        compose(&renderer, false, true);
        return;
    }
    const bool overlay = app_.overlay().wants_frames() && now_ms() - last_present_ms_ > kGameQuietMs;
    if (dirty_.exchange(false) || overlay) compose(&renderer, false);
}

void Presenter::renderer_closed() {
    std::lock_guard lock(app_.ui_mutex());
    alive_.store(false);
    dirty_.store(true);
}

void* Presenter::lend_device() {
    std::lock_guard lock(app_.ui_mutex());
    // A queued frame and timing history belong to the previous run.
    have_game_ = false;
    game_pending_.store(false);
    last_present_ms_ = 0;
    next_frame_ns_ = next_overlay_ns_ = 0;
    paced_millihz_ = 0;
    stats_ = {};
    if (device_ && !device_works()) drop_device();
    if (!device_) return nullptr;
    lent_.store(true);
    return device_.Get();
}

bool Presenter::compose_standalone() {
    if (alive_.load()) return true;
    if (!device_) return false;
    if (lent_.load()) return true; // the next run's renderer has the context
    // The SDL thread's loop comes back every few milliseconds; with the settings or the stop window open it waits for
    // the display, so they are composed once a refresh here too.
    if (dirty_.exchange(false) || app_.overlay().wants_frames())
        compose(nullptr, false, app_.overlay().wants_event() || app_.overlay().restarting());
    return true;
}

} // namespace p3fes::ui
