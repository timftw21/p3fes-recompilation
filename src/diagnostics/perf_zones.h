#pragma once
// Runtime zones (DESIGN.txt sections 7 and 8): where the EE thread's host time goes. Exactly one zone is current at any
// moment. Translated guest code is the default (`Guest`); the kernel, the graphics bindings, the mesh recording, the
// audio, movie and disc bindings and the two places the thread blocks (the renderer's queue, the disc reader) enter
// their own zone with a ZoneScope and leave it again, and the time between two transitions is added to the zone that
// was current: each zone's total is exclusive, and the totals add up to the thread's time.
//
// Off during play and in ordinary runs: a scope then costs one relaxed load and a never-taken branch. A capture
// (perf::Recorder, `run --perf-capture`) turns them on at the first present of its window; a transition then reads the
// time stamp counter once. Only the EE thread ever enters a zone (the guest threads are user-mode contexts on it), so
// nothing here takes a lock, allocates or logs.

#include <array>
#include <atomic>
#include <string_view>

#include <intrin.h>

#include "common/bytes.h"

namespace p3fes::perf {

enum class Zone : u8 {
    Guest,      // translated guest code (and the library natives that are not bound to a zone)
    Kernel,     // the native kernel: kernel calls, safe points, events, interrupt delivery, the scheduler
    Graphics,   // the graphics bindings that build draw lists (system/graphics.cpp)
    Mesh,       // RenderWare's PS2All bridges recording meshes (system/rw_pipelines.cpp)
    Audio,      // the sound kit, libsdr and PS2RNA (audio/ and the mixer when it runs on the EE thread)
    Movie,      // the Sofdec player's bindings
    Disc,       // libcdvd and fileio
    Other,      // the other natives (pads, memory cards, the SIF layer, alarms)
    RenderWait, // blocked: the render thread's queue is full
    DiscWait,   // blocked: the disc reader has not finished a read the virtual clock says is due
    Count
};
inline constexpr size_t kZoneCount = static_cast<size_t>(Zone::Count);
inline constexpr std::array<std::string_view, kZoneCount> kZoneNames = {
    "guest", "kernel", "graphics", "mesh", "audio", "movie", "disc", "other", "render_wait", "disc_wait"};
inline constexpr bool zone_is_wait(Zone z) { return z == Zone::RenderWait || z == Zone::DiscWait; }
inline constexpr std::string_view zone_name(Zone z) { return kZoneNames[static_cast<size_t>(z)]; }
// The C++ enumerator name, for the code generator.
inline constexpr std::array<std::string_view, kZoneCount> kZoneEnumerators = {
    "Guest", "Kernel", "Graphics", "Mesh", "Audio", "Movie", "Disc", "Other", "RenderWait", "DiscWait"};

namespace detail {
constexpr bool starts(std::string_view s, std::string_view prefix) { return s.substr(0, prefix.size()) == prefix; }
} // namespace detail

// The zone a bound native belongs to, by the name it has in system/natives.h (the recompiler wraps each bound
// function's call in a scope of it).
constexpr Zone zone_for_native(std::string_view n) {
    using detail::starts;
    if (starts(n, "rw_bridge") || starts(n, "rw_probe") || starts(n, "rw_2d_fill") || starts(n, "skin_matrices") ||
        starts(n, "im3d"))
        return Zone::Mesh;
    if (starts(n, "gs_") || starts(n, "dma_") || starts(n, "sky_") || starts(n, "spr_") || starts(n, "rw_") ||
        starts(n, "game_"))
        return Zone::Graphics;
    if (starts(n, "sdr_") || starts(n, "sk_") || starts(n, "hsyn_") || starts(n, "sesq_") || starts(n, "ps2rna_"))
        return Zone::Audio;
    if (starts(n, "mwply_") || starts(n, "movie_")) return Zone::Movie;
    if (starts(n, "cd_") || starts(n, "fio_")) return Zone::Disc;
    if (starts(n, "alarm_") || starts(n, "timer_") || starts(n, "kernel_")) return Zone::Kernel;
    return Zone::Other;
}

struct ZoneState {
    std::atomic<bool> enabled{false};
    std::atomic<u8> current{0}; // the zone now; the sampling profiler reads it from its own thread
    u64 last = 0;               // the time stamp at the last transition (EE thread only)
    std::array<u64, kZoneCount> ticks{};   // exclusive time stamp ticks by zone
    std::array<u64, kZoneCount> entries{}; // scopes entered
};
extern ZoneState g_zones;

inline u64 ticks() { return __rdtsc(); }

// Adds the time since the last transition to the current zone (EE thread, zones on).
inline void zones_settle(u64 now) {
    ZoneState& z = g_zones;
    z.ticks[z.current.load(std::memory_order_relaxed)] += now - z.last;
    z.last = now;
}

// Makes `zone` current without a scope (the EE thread, zones on: a context switch lands in the kernel, a guest
// thread's first instruction is guest code).
inline void zone_set(Zone zone) {
    if (__builtin_expect(!g_zones.enabled.load(std::memory_order_relaxed), 1)) return;
    zones_settle(ticks());
    g_zones.current.store(static_cast<u8>(zone), std::memory_order_relaxed);
}

class ZoneScope {
public:
    explicit ZoneScope(Zone zone) {
        if (__builtin_expect(!g_zones.enabled.load(std::memory_order_relaxed), 1)) return;
        active_ = true;
        ZoneState& z = g_zones;
        const u64 now = ticks();
        const u8 current = z.current.load(std::memory_order_relaxed);
        z.ticks[current] += now - z.last;
        z.last = now;
        previous_ = current;
        z.current.store(static_cast<u8>(zone), std::memory_order_relaxed);
        ++z.entries[static_cast<u8>(zone)];
    }
    ~ZoneScope() {
        if (__builtin_expect(!active_, 1)) return;
        ZoneState& z = g_zones;
        const u64 now = ticks();
        z.ticks[z.current.load(std::memory_order_relaxed)] += now - z.last;
        z.last = now;
        z.current.store(previous_, std::memory_order_relaxed);
    }
    ZoneScope(const ZoneScope&) = delete;
    ZoneScope& operator=(const ZoneScope&) = delete;

private:
    bool active_ = false;
    u8 previous_ = 0;
};

} // namespace p3fes::perf
