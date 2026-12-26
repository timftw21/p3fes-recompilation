#include "ui/capture.h"

#include <algorithm>
#include <chrono>

#include "common/json.h"
#include "system/console_clock.h"
#include "ui/settings.h"

namespace p3fes::ui {

namespace {

u64 now_ns() {
    return static_cast<u64>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

const char* command_name(graphics::Cmd op) {
    using graphics::Cmd;
    switch (op) {
    case Cmd::CreateTarget: return "create_target";
    case Cmd::CreateTexture: return "create_texture";
    case Cmd::CreatePalette: return "create_palette";
    case Cmd::Destroy: return "destroy";
    case Cmd::Upload: return "upload";
    case Cmd::Readback: return "readback";
    case Cmd::Clear: return "clear";
    case Cmd::SetState: return "set_state";
    case Cmd::Draw: return "draw";
    case Cmd::Program: return "program";
    case Cmd::Wait: return "wait";
    case Cmd::Present: return "present";
    case Cmd::Opaque: return "opaque";
    case Cmd::DrawMesh: return "draw_mesh";
    case Cmd::DrawFill: return "draw_fill";
    case Cmd::DrawCached: return "draw_cached";
    }
    return "?";
}

const char* prim_name(u8 prim) {
    static constexpr const char* names[] = {"point",          "line",         "line_strip", "triangle",
                                            "triangle_strip", "triangle_fan", "sprite"};
    return prim < 7 ? names[prim] : "?";
}

void write_state(JsonWriter& j, const graphics::GsState& s) {
    j.begin_object();
    j.field("frame", s.frame)
        .field("depth", s.depth)
        .field("frame_mask", s.frame_mask)
        .field("depth_mask", s.depth_mask);
    j.field("blend", s.blend)
        .field("blend_abcd", std::format("{} {} {} {}", s.blend_a, s.blend_b, s.blend_c, s.blend_d));
    j.field("blend_fix", s.blend_fix).field("alpha_test", s.alpha_test).field("alpha_method", s.alpha_method);
    j.field("alpha_ref", s.alpha_ref).field("alpha_fail", s.alpha_fail).field("dest_alpha_test", s.dest_alpha_test);
    j.field("dest_alpha_method", s.dest_alpha_method)
        .field("depth_test", s.depth_test)
        .field("depth_method", s.depth_method);
    j.field("fog", s.fog)
        .field("texture", s.texture)
        .field("palette", s.palette)
        .field("texture_is_target", s.texture_is_target);
    if (s.texture_is_target)
        j.field("target_texture_psm", s.target_texture_psm.value_or(UINT32_MAX)).field("target_texture_pitch", s.target_texture_pitch);
    j.field("textured", s.textured).field("function", s.function).field("tcc", s.tcc).field("wrap_s", s.wrap_s);
    j.field("wrap_t", s.wrap_t).field("bilinear", s.bilinear).field("mip_levels", s.mip_levels).field("aem", s.aem);
    j.field("clut_offset", s.clut_offset).field("gouraud", s.gouraud).field("colour_clamp", s.colour_clamp);
    constexpr const char* cull_names[] = {"none", "back", "front"};
    j.field("mesh_cull", cull_names[static_cast<size_t>(s.mesh_cull)]);
    j.field("dither", s.dither).field("pabe", s.alpha_blend_per_pixel).field("fba", s.fba);
    j.field("scissor", std::format("{} {} {} {}", s.scissor[0], s.scissor[1], s.scissor[2], s.scissor[3]));
    j.end_object();
}

} // namespace

Captures::~Captures() {
    for (std::thread& t : writers_)
        if (t.joinable()) t.join();
}

fs::path Captures::stamped(std::string_view prefix) const {
    const system::DateTime t = system::date_time_from_unix(system::host_unix_seconds(), host_time_zone_minutes());
    return directory_ / std::format("{}_{:04}{:02}{:02}_{:02}{:02}{:02}", prefix, t.year, t.month, t.day, t.hour,
                                    t.minute, t.second);
}

void Captures::request_performance(double seconds) {
    if (perf_running_.load()) return;
    samples_.assign(kMaxSamples, perf::Sample{});
    sample_count_.store(0);
    perf_seconds_ = seconds;
    perf_end_ns_.store(now_ns() + static_cast<u64>(seconds * 1e9));
    perf_running_.store(true);
}

void Captures::before_list(const graphics::DrawList& list) {
    if (!frame_requested_.load(std::memory_order_relaxed)) return;
    if (!frame_requested_.exchange(false)) return;
    captured_ = std::make_unique<graphics::DrawList>(list);
    frame_running_.store(true);
}

void Captures::after_list(render::Renderer& renderer, bool presented, double render_ms) {
    if (captured_ && presented) {
        std::vector<u8> rgba;
        u32 w = 0, h = 0;
        if (!renderer.capture_presented(rgba, w, h)) rgba.clear();
        fs::path dir = stamped("frame");
        std::unique_ptr<graphics::DrawList> list = std::move(captured_);
        writers_.emplace_back([this, l = std::move(list), r = std::move(rgba), w, h, dir]() mutable {
            write_frame(std::move(l), std::move(r), w, h, dir);
        });
    } else if (captured_) {
        captured_.reset();
        frame_requested_.store(true); // not a frame that shows anything: take the next
    }
    if (!perf_running_.load(std::memory_order_relaxed) || !presented) return;
    const size_t i = sample_count_.fetch_add(1);
    if (i >= samples_.size()) return;
    const system::PacerSample p = pacer_.last();
    perf::Sample& s = samples_[i];
    s.ee_ms = p.ee_ms, s.late_ms = p.late_ms, s.hitch = p.hitch;
    s.render_ms = static_cast<float>(render_ms);
    s.gpu_ms = static_cast<float>(renderer.recent_stats(3).gpu_ms); // a list's GPU time is known a few lists later
    const render::FrameStats now = renderer.recent_stats(0);        // this list's counts
    s.present = now.frame;
    s.counts = {static_cast<u32>(now.draws), static_cast<u32>(now.state_changes), static_cast<u32>(now.texture_uploads),
                static_cast<u32>(now.vertices), static_cast<u32>(now.commands), static_cast<u32>(now.mesh_draws)};
    if (adapter_.empty()) adapter_ = renderer.device().adapter;
    scale_.store(renderer.scale(), std::memory_order_relaxed);
    widescreen_.store(renderer.widescreen(), std::memory_order_relaxed);
    filters_.store(renderer.filters(), std::memory_order_relaxed);
}

void Captures::write_frame(std::unique_ptr<graphics::DrawList> list, std::vector<u8> rgba, u32 width, u32 height,
                           fs::path dir) {
    std::string message;
    try {
        // The meshes the list draws by reference become the vertices they stand for: the capture is the whole frame.
        list->resolve_cached();
        fs::create_directories(dir);
        JsonWriter j;
        j.begin_object();
        j.field("commands", list->commands.size()).field("states", list->states.size());
        j.field("vertices", list->vertices.size()).field("upload_pool_bytes", list->pool.size());
        j.field("draws", list->draws).field("state_changes", list->state_changes);
        j.key("command_list").begin_array();
        u32 state = ~0u;
        for (const graphics::Command& c : list->commands) {
            j.begin_object().field("op", command_name(c.op));
            if (c.op == graphics::Cmd::SetState) state = c.handle;
            if (c.op == graphics::Cmd::Draw)
                j.field("prim", prim_name(c.prim))
                    .field("count", c.count)
                    .field("first_vertex", c.a)
                    .field("state", state);
            else
                j.field("handle", c.handle)
                    .field("prim", c.prim)
                    .field("count", c.count)
                    .field("a", c.a)
                    .field("b", c.b)
                    .field("c", c.c)
                    .field("d", c.d)
                    .field("address", c.address)
                    .field("reserved", c.reserved);
            j.end_object();
        }
        j.end_array();
        j.key("state_list").begin_array();
        for (const graphics::GsState& s : list->states) write_state(j, s);
        j.end_array();
        j.end_object();
        write_text(dir / "draw_list.json", j.text());
        write_file(dir / "vertices.bin", {reinterpret_cast<const u8*>(list->vertices.data()),
                                          list->vertices.size() * sizeof(graphics::Vertex)});
        std::string missing; // why there is no picture
        if (rgba.empty())
            missing = "the picture could not be read back";
        else
            render::write_png(dir / "frame.png", width, height, rgba.data(), missing);
        message = missing.empty() ? "Frame captured: " + display(dir)
                                  : std::format("Frame captured without its picture ({}): {}", missing, display(dir));
    } catch (const std::exception& e) {
        message = std::string("The frame capture failed: ") + e.what();
    }
    std::lock_guard lock(message_mutex_);
    message_ = message;
}

std::string Captures::poll() {
    if (perf_running_.load() && now_ns() >= perf_end_ns_.load()) {
        perf_running_.store(false);
        std::this_thread::sleep_for(std::chrono::milliseconds(20)); // a sample in flight lands
        const size_t n = std::min(sample_count_.load(), samples_.size());
        perf::CaptureData data;
        data.source = "p3fes F10";
        data.name = "F10";
        data.machine = perf::host_machine();
        data.machine.adapter = adapter_;
        data.machine.resolution_scale = scale_.load(std::memory_order_relaxed);
        data.machine.widescreen = widescreen_.load(std::memory_order_relaxed);
        data.machine.filters = filters_.load(std::memory_order_relaxed);
        data.host_seconds = perf_seconds_;
        data.first_present = n ? samples_[0].present : 0;
        data.pacer_hitches_total = pacer_.hitches();
        data.memory = perf::process_memory();
        data.samples.assign(samples_.begin(), samples_.begin() + static_cast<std::ptrdiff_t>(n));
        data.presents_asked = n;
        const std::string text = perf::capture_json(data);
        try {
            fs::path file = stamped("performance");
            file += ".json";
            write_text(file, text);
            return "Performance captured: " + display(file);
        } catch (const std::exception& e) {
            return std::string("The performance capture failed: ") + e.what();
        }
    }
    std::lock_guard lock(message_mutex_);
    std::string out = std::move(message_);
    message_.clear();
    if (!out.empty()) frame_running_.store(false);
    return out;
}

} // namespace p3fes::ui
