#pragma once
// The headless performance capture (`p3fes-tool run --perf-capture <first>[:<count>]`, DESIGN.txt sections 7 and 8).
// The graphics binding calls on_present() on the EE thread at every present, after the draw list went to the renderer.
// From the present before `first` the recorder turns the runtime zones on (perf_zones.h) and takes a time stamp and
// the zones' totals at each present, so the window's samples are, per present, the wall time, the EE thread's time by
// zone, and (afterwards, from the renderer's own per-list numbers) the render thread's CPU time, the GPU time and the
// draw counts. With the profiler on it also starts the sampling thread (perf_sampler.h). With the fingerprint on it
// asks the renderer to hash the presented image at three presents of the window and the mixer to hash its output over
// it; those three presents are marked excluded in the statistics (reading an image back stalls the pipeline).
//
// Nothing here allocates on the EE thread inside the window: the sample rows are reserved before it starts.

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "common/file.h"
#include "diagnostics/perf_capture.h"
#include "diagnostics/perf_sampler.h"

namespace p3fes::system {
class Services;
}

namespace p3fes::perf {

struct RecorderOptions {
    u64 first = 2;     // the first present of the window (at least 2: the present before it is the baseline)
    u64 count = 300;   // presents in the window
    std::string name = "run";
    bool profile = false;
    std::string profile_lines;      // a native function's name: the profile also reports its samples by source line
    SamplerOptions sampler;
    bool fingerprint = true;
    bool zones = true;              // false: no zone accounting (to measure what it costs); ee_ms is then the wall time
    std::vector<u64> hash_presents; // empty: first + count / 4, first + count / 2 and the window's last present
    fs::path knowledge;             // where functions.tsv names the guest functions
    bool warp = false;
};

class Recorder {
public:
    explicit Recorder(RecorderOptions options);
    ~Recorder();
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;

    u64 last_present() const { return options_.first + options_.count - 1; }
    const std::vector<u64>& hash_presents() const { return hash_presents_; }
    const RecorderOptions& options() const { return options_; }

    // The EE thread, once a present (the number counts from 1; `cycles` is the virtual time in EE cycles).
    void on_present(u64 present, u64 cycles);
    // The EE thread, once the run has ended and before the services go away: the renderer's per-list numbers, the
    // image and audio hashes, the process's memory and the generated function table.
    void collect(system::Services& services);
    // After the run: the capture, with the profile named.
    CaptureData finish();
    bool window_done() const { return state_ == State::Done; }

private:
    enum class State { Waiting, Running, Done };
    struct Raw {
        u64 present = 0, cycles = 0, tsc = 0, qpc = 0;
        std::array<u64, kZoneCount> zone_ticks{};
    };
    struct RenderRow {
        u64 frame = 0;
        float cpu_ms = -1, gpu_ms = -1;
        Counts counts;
    };
    void prepare();
    void begin(u64 tsc, u64 cycles);
    void end();

    RecorderOptions options_;
    std::vector<u64> hash_presents_;
    State state_ = State::Waiting;
    bool prepared_ = false;
    std::vector<Raw> raw_;
    u64 run_start_qpc_ = 0, window_begin_qpc_ = 0;
    std::array<u64, kZoneCount> entries_{};
    std::unique_ptr<Sampler> sampler_;
    void* ee_handle_ = nullptr;

    // collected inside the run
    std::vector<RenderRow> render_rows_;
    std::vector<ImageHash> images_;
    std::string audio_hash_;
    u64 audio_from_ = 0, audio_to_ = 0;
    Memory memory_;
    Machine machine_;
    const cpu::FunctionEntry* table_ = nullptr;
    size_t table_size_ = 0;
    bool collected_ = false;
};

// The recorder of the run in progress (set by the run command), or null: a present then costs one load.
extern std::atomic<Recorder*> g_recorder;
inline Recorder* recorder() { return g_recorder.load(std::memory_order_relaxed); }

} // namespace p3fes::perf
