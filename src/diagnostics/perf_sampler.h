#pragma once
// The sampling profiler (DESIGN.txt section 8, `perf`): while a capture's window runs, a thread of its own suspends the
// EE thread (and the render thread) a thousand times a second, reads the instruction pointer, walks a few frames up the
// stack and lets it go again. Nothing is recorded by the sampled threads and nothing runs in them, so a run with the
// profiler off costs nothing; a run with it on stands still for roughly 20 to 60 microseconds a sample (the report
// says how long, as `pause_us_mean`), so its wall times are slower than an unprofiled run's and only its proportions
// are the profile's.
//
// While a thread is suspended the sampler allocates nothing, logs nothing and takes none of the program's locks: the
// samples go to a buffer made before the window. Afterwards resolve() names each address: a translated guest function (the generated
// function table's host pointers, with knowledge/functions.tsv's names for the guest addresses), a native function
// (dbghelp against the program's PDB), or a module (a driver, a system library).

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "cpu/runtime.h"
#include "diagnostics/perf_capture.h"

namespace p3fes::perf {

struct SamplerOptions {
    double hz = 1000;
    double max_seconds = 120;  // the buffer holds this many seconds of samples for each thread
    bool render_thread = true; // sample the render thread too
};

struct ResolveOptions {
    size_t top = 40;
    // The generated function table (guest address, host function): the run's own table is gone once it has ended.
    const cpu::FunctionEntry* table = nullptr;
    size_t table_size = 0;
    // The name a guest function has in knowledge/functions.tsv ("" when it has none).
    std::function<std::string(u32 guest_address)> guest_name;
    // A native function's name (a substring of its symbol): the report adds `lines`, the samples inside matching
    // functions by source line (the PDB's line tables, so inlined code is charged to the line it came from).
    std::string lines_of;
};

class Sampler {
public:
    static constexpr int kDepth = 8; // the instruction pointer and seven return addresses
    struct Raw {
        u64 pc[kDepth];
        u32 depth;
        u8 zone;
    };

    // `ee_thread` and `render_thread` are handles with THREAD_SUSPEND_RESUME, THREAD_GET_CONTEXT and
    // THREAD_QUERY_INFORMATION (the sampler closes them; the render handle may be null).
    Sampler(const SamplerOptions& options, void* ee_thread, void* render_thread);
    ~Sampler();
    Sampler(const Sampler&) = delete;
    Sampler& operator=(const Sampler&) = delete;

    void start();      // begin taking samples (any thread)
    void stop();       // stop taking them and wait until the sampler thread is idle
    bool running() const { return running_.load(); }

    // After stop(): names every address and totals the profile. Calls dbghelp: one thread at a time.
    Profile resolve(const ResolveOptions& options, double window_seconds);

private:
    struct Target {
        void* handle = nullptr;
        std::string name;
        std::vector<Raw> samples;
        std::atomic<u64> count{0};
        u64 failed = 0;
        double pause_us = 0;
    };
    void loop();
    void take(Target& t);

    SamplerOptions options_;
    std::vector<std::unique_ptr<Target>> targets_;
    std::thread thread_;
    std::atomic<bool> running_{false}, exit_{false}, busy_{false};
    void* wake_ = nullptr; // an event
};

// A duplicate of the calling thread's handle with the rights the sampler needs (close it with CloseHandle).
void* duplicate_current_thread();
void* duplicate_thread_handle(void* handle); // the same for another thread's handle (null when it cannot be)
void close_handle(void* handle);

} // namespace p3fes::perf
