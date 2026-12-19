#pragma once
// Debug captures (DESIGN.txt section 11), into data/local/debug/. F9 captures the next frame: its draw list with every
// state and vertex, and a PNG of what it shows. F10 captures five seconds of performance: per frame the EE thread's
// time, the render thread's time, the GPU time, the renderer's counts and the hitches, with their median and 99th
// percentile, in the file format `p3fes-tool perf` reads (diagnostics/perf_capture.h, shared with
// `p3fes-tool run --perf-capture`). Until a key is pressed they cost two atomic loads per frame; a capture allocates on
// the render thread only while it runs.

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/file.h"
#include "diagnostics/perf_capture.h"
#include "render/renderer.h"
#include "system/pacer.h"

namespace p3fes::ui {

class Captures {
public:
    Captures(fs::path directory, system::FramePacer& pacer) : directory_(std::move(directory)), pacer_(pacer) {}
    ~Captures();

    // Any thread (the F9 and F10 keys, the overlay's buttons).
    void request_frame() { frame_requested_.store(true); }
    void request_performance(double seconds = 5.0);
    bool frame_pending() const { return frame_requested_.load() || frame_running_.load(); }
    bool performance_running() const { return perf_running_.load(); }

    // The render thread (the presenter's sink calls).
    void before_list(const graphics::DrawList& list);
    void after_list(render::Renderer& renderer, bool presented, double render_ms);

    // The SDL thread, once a loop: finishes a performance capture that ran its time and returns a message about any
    // capture that was written (empty when none).
    std::string poll();
    const fs::path& directory() const { return directory_; }

private:
    void write_frame(std::unique_ptr<graphics::DrawList> list, std::vector<u8> rgba, u32 width, u32 height,
                     fs::path dir);
    fs::path stamped(std::string_view prefix) const;

    fs::path directory_;
    system::FramePacer& pacer_;
    std::atomic<bool> frame_requested_{false}, frame_running_{false}, perf_running_{false};
    // The list being captured (copied in before_list, written after the present).
    std::unique_ptr<graphics::DrawList> captured_;
    // Performance samples: a fixed buffer, written by the render thread, read once the capture has ended.
    static constexpr size_t kMaxSamples = 4096;
    std::vector<perf::Sample> samples_;
    std::string adapter_; // the adapter the renderer chose, for the capture's machine record
    std::atomic<u32> scale_{1}; // the internal resolution scale the last list was drawn at
    std::atomic<bool> widescreen_{false}; // ... and whether it was 16:9
    std::atomic<render::Filters> filters_{};
    std::atomic<size_t> sample_count_{0};
    std::atomic<u64> perf_end_ns_{0};
    double perf_seconds_ = 5.0;
    std::vector<std::thread> writers_;
    std::mutex message_mutex_;
    std::string message_;
};

} // namespace p3fes::ui
