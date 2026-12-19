#pragma once
// Performance captures (DESIGN.txt sections 7, 8 and 11): the sample type, the statistics and the JSON every capture
// writes. F10 in the game (src/ui/capture.cpp) and `p3fes-tool run --perf-capture` build a CaptureData and call
// capture_json, so `p3fes-tool perf` and `bench` read one schema (version 1; knowledge/README.md, "Performance").
//
// A sample is one present: how long the host took to produce it (wall), what the EE thread spent of that (guest code,
// kernel and bindings, split by runtime zone: diagnostics/perf_zones.h), what the render thread spent on the CPU to
// record and submit the draw list, how long the GPU took on it (timestamp queries, known a few lists later), and what
// the renderer did (draws, state changes, texture uploads, vertices).

#include <array>
#include <cmath>
#include <string>
#include <vector>

#include "common/json.h"
#include "common/json_read.h"
#include "diagnostics/perf_zones.h"
#include "render/filters.h"

namespace p3fes::perf {

// 360 complete frames a second (DESIGN.txt section 7).
inline constexpr double kBudgetMs = 1000.0 / 360.0;

struct Counts {
    u32 draws = 0, state_changes = 0, texture_uploads = 0, vertices = 0, commands = 0, mesh_draws = 0;
};

struct Sample {
    u64 present = 0;       // the present's number (0: not known)
    float wall_ms = -1;    // the host time since the previous present (-1: not measured)
    float ee_ms = 0;       // the EE thread's own time: guest code, kernel and bindings (the waits excluded)
    float render_ms = -1;  // the render thread's CPU time for the draw list (-1: not measured)
    float gpu_ms = -1;     // the GPU's time from the list's first command to its last (-1: not measured)
    float late_ms = -1;    // play: how late the pacer delivered the vertical blank (-1: not measured)
    bool hitch = false;    // play: the pacer gave up catching up
    bool excluded = false; // a present the capture itself disturbed (the fingerprint's image readbacks)
    Counts counts;
    std::array<float, kZoneCount> zone_ms{}; // the EE thread's time by zone (the waits are zones too)
};

struct Stats {
    double median = 0, p99 = 0, mean = 0, max = 0, min = 0;
    u64 samples = 0;
};
// The 99th percentile and median pick the value at round(p * (n - 1)) of the sorted values.
Stats compute_stats(std::vector<double> values);

// One row of a profile: a function (guest or native) or a module, with its samples.
struct ProfileRow {
    std::string name;   // the host symbol, or the module for code without symbols
    std::string detail; // a guest function: its address and name from knowledge/functions.tsv; a native: an address in it
    std::string from;   // a native: the functions that called it most often ("caller (samples); ...")
    u32 guest = 0;      // a guest function's address (0: none)
    u64 samples = 0;
    double percent = 0; // of the thread's samples
};

struct ThreadProfile {
    std::string thread; // "ee" or "render"
    u64 samples = 0, idle = 0;        // idle: parked in a wait (the render thread between lists)
    u64 in_guest = 0, in_native = 0;  // samples whose instruction is in translated guest code, and in any other code
    std::vector<ProfileRow> guest, native, modules;
    // Native samples charged to the translated guest function that called the code (the nearest guest frame of the
    // stack): "guest function X spends N samples in the bindings and the library".
    std::vector<ProfileRow> guest_inclusive;
    // The samples of the native functions named by --profile-lines, by source line ("file:line"; `detail` is the
    // function the line was in, `from` its address in the module).
    std::vector<ProfileRow> lines;
    std::array<u64, kZoneCount> zone_samples{}; // the zone current when each sample was taken (EE thread)
};

struct Profile {
    double hz = 0;          // the rate asked for
    double achieved_hz = 0; // samples per second of window actually taken
    double pause_us_mean = 0; // how long a thread stood still for each sample (the profiler's cost: hz * this)
    u64 samples = 0, failed = 0;
    double window_seconds = 0;
    int stack_depth = 0;
    std::vector<ThreadProfile> threads;
};

struct ImageHash {
    u64 present = 0;
    std::string sha256;
};

// What must stay identical when only the speed of the program changes (the optimisation work's check).
struct Fingerprint {
    bool enabled = false;
    std::vector<ImageHash> images; // the presented display buffer (RGBA8, 4:3 at the buffer's width) at fixed presents
    std::string audio_sha256;      // the mixer's 16-bit output between the window's first and last present
    u64 audio_from = 0, audio_to = 0; // the mixer samples the hash covers
};

struct Memory {
    u64 peak_private_bytes = 0, private_bytes = 0, peak_working_set = 0;
    u64 vram_bytes = 0; // the process's use of the adapter's local memory when the run ended (0: not known)
};

struct Machine {
    std::string adapter, cpu;
    bool warp = false, rov = false;
    u32 resolution_scale = 1; // the renderer's internal resolution scale (R-SCALE)
    bool widescreen = false;  // the renderer drew 16:9 (R-WIDE)
    render::Filters filters;
    u32 logical_cores = 0;
    double tsc_ghz = 0;
};

struct CaptureData {
    std::string source = "p3fes-tool run"; // or "p3fes F10"
    std::string name;
    Machine machine;
    u64 first_present = 0;      // the first present of the window (0: not known)
    u64 presents_asked = 0;     // the window's length, in presents
    double host_seconds = 0;    // host time the window took
    double warmup_host_seconds = 0; // host time from the start of the run to the window
    double virtual_seconds = 0; // the guest's time over the window
    bool complete = true;       // the window ran to its end
    u64 pacer_hitches_total = 0;
    std::vector<Sample> samples;
    std::array<u64, kZoneCount> zone_entries{};
    Memory memory;
    bool has_profile = false;
    Profile profile;
    Fingerprint fingerprint;
    std::string notes;
    bool detail = true; // frames_detail (the per-present rows)
};

struct ZoneSummary {
    std::string name;
    double total_ms = 0, percent = 0; // percent of the EE time (the waits: of the wall time)
    Stats per_present;
    u64 entries = 0;
};

struct Utilization {
    double ee = 0, render_cpu = 0, gpu = 0, render_wait = 0, disc_wait = 0;
};

struct Verdict {
    std::string limiting; // "ee", "render", "gpu" or "waiting"
    std::string text;
    Utilization utilization;
    std::string dominant_zone; // the EE zone that takes most of its time
    double dominant_zone_percent = 0;
};

// What a capture adds up to (the samples that the capture itself disturbed are left out).
struct Summary {
    Stats wall, ee, render, gpu, late;
    std::array<Stats, 6> counts; // draws, state changes, texture uploads, vertices, commands, mesh draws
    std::vector<ZoneSummary> zones;
    u64 samples = 0, excluded = 0, hitches = 0, over_budget = 0;
    double wall_total_ms = 0, ee_total_ms = 0, render_total_ms = 0, gpu_total_ms = 0;
    double presents_per_second = 0;
    Verdict verdict;
};
inline constexpr std::array<const char*, 6> kCountNames = {"draws",    "state_changes", "texture_uploads",
                                                           "vertices", "commands",      "mesh_draws"};

Summary summarize(const CaptureData& d);

// The capture as JSON text (a trailing newline). `summary_only` leaves out frames_detail.
std::string capture_json(const CaptureData& d);
void write_summary_json(JsonWriter& j, const CaptureData& d, const Summary& s);

// ---- reading a capture back (p3fes-tool perf, bench) ----
// A value of a capture's JSON by path ("wall_ms.median"); `fallback` when it is missing.
double json_metric(const JsonValue& root, std::string_view path, double fallback = -1);
const JsonValue* json_path(const JsonValue& root, std::string_view path);

// The process's memory now (private bytes, and the peaks since it started), and the host's CPU (name, logical cores).
Memory process_memory();
Machine host_machine();

// Rounds for the JSON (four decimals): the files stay short and two runs of a deterministic number agree.
inline double round4(double v) { return std::round(v * 1e4) / 1e4; }

} // namespace p3fes::perf
