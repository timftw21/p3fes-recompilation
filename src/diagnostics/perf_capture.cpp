#include "diagnostics/perf_capture.h"

#include <algorithm>
#include <cstring>
#include <numeric>

#include <windows.h>

#include <intrin.h>
#include <psapi.h>

namespace p3fes::perf {

ZoneState g_zones;

Stats compute_stats(std::vector<double> v) {
    Stats s;
    s.samples = v.size();
    if (v.empty()) return s;
    std::ranges::sort(v);
    const auto at = [&](double p) {
        return v[std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size() - 1) + 0.5))];
    };
    s.median = at(0.5);
    s.p99 = at(0.99);
    s.min = v.front();
    s.max = v.back();
    s.mean = std::accumulate(v.begin(), v.end(), 0.0) / static_cast<double>(v.size());
    return s;
}

namespace {

const char* kCountKeys[] = {"draws", "state_changes", "texture_uploads", "vertices", "commands", "mesh_draws"};

double count_of(const Counts& c, size_t i) {
    switch (i) {
    case 0: return c.draws;
    case 1: return c.state_changes;
    case 2: return c.texture_uploads;
    case 3: return c.vertices;
    case 4: return c.commands;
    default: return c.mesh_draws;
    }
}

} // namespace

Summary summarize(const CaptureData& d) {
    Summary s;
    std::vector<double> wall, ee, render, gpu, late;
    std::array<std::vector<double>, 6> counts;
    std::array<std::vector<double>, kZoneCount> zone;
    std::array<double, kZoneCount> zone_total{};
    for (const Sample& x : d.samples) {
        if (x.excluded) {
            ++s.excluded;
            continue;
        }
        ++s.samples;
        if (x.wall_ms >= 0) {
            wall.push_back(x.wall_ms);
            s.wall_total_ms += x.wall_ms;
            if (x.wall_ms > kBudgetMs) ++s.over_budget;
        }
        ee.push_back(x.ee_ms);
        s.ee_total_ms += x.ee_ms;
        if (x.render_ms >= 0) {
            render.push_back(x.render_ms);
            s.render_total_ms += x.render_ms;
        }
        if (x.gpu_ms >= 0) {
            gpu.push_back(x.gpu_ms);
            s.gpu_total_ms += x.gpu_ms;
        }
        if (x.late_ms >= 0) late.push_back(x.late_ms);
        if (x.hitch) ++s.hitches;
        for (size_t i = 0; i < 6; ++i) counts[i].push_back(count_of(x.counts, i));
        for (size_t z = 0; z < kZoneCount; ++z) {
            zone[z].push_back(x.zone_ms[z]);
            zone_total[z] += x.zone_ms[z];
        }
    }
    s.wall = compute_stats(wall);
    s.ee = compute_stats(ee);
    s.render = compute_stats(render);
    s.gpu = compute_stats(gpu);
    s.late = compute_stats(late);
    for (size_t i = 0; i < 6; ++i) s.counts[i] = compute_stats(counts[i]);
    if (s.wall_total_ms > 0) s.presents_per_second = static_cast<double>(wall.size()) / (s.wall_total_ms / 1000.0);

    double ee_zones = 0;
    for (size_t z = 0; z < kZoneCount; ++z)
        if (!zone_is_wait(static_cast<Zone>(z))) ee_zones += zone_total[z];
    bool any_zone = false;
    for (size_t z = 0; z < kZoneCount; ++z) any_zone |= zone_total[z] > 0;
    if (any_zone) {
        for (size_t z = 0; z < kZoneCount; ++z) {
            ZoneSummary zs;
            zs.name = std::string(kZoneNames[z]);
            zs.total_ms = zone_total[z];
            const double base = zone_is_wait(static_cast<Zone>(z)) ? s.wall_total_ms : ee_zones;
            zs.percent = base > 0 ? 100.0 * zone_total[z] / base : 0;
            zs.per_present = compute_stats(zone[z]);
            zs.entries = d.zone_entries[z];
            s.zones.push_back(std::move(zs));
        }
    }

    // The verdict: which resource is busy for most of the wall time.
    Verdict& v = s.verdict;
    const bool timed = s.wall_total_ms > 0;
    const double wall_total = timed ? s.wall_total_ms : std::max({s.ee_total_ms, s.render_total_ms, s.gpu_total_ms, 1e-9});
    v.utilization.ee = s.ee_total_ms / wall_total;
    v.utilization.render_cpu = s.render_total_ms / wall_total;
    v.utilization.gpu = s.gpu_total_ms / wall_total;
    if (any_zone && timed) {
        v.utilization.render_wait = zone_total[static_cast<size_t>(Zone::RenderWait)] / wall_total;
        v.utilization.disc_wait = zone_total[static_cast<size_t>(Zone::DiscWait)] / wall_total;
    }
    double best = -1;
    for (size_t z = 0; z < kZoneCount; ++z)
        if (!zone_is_wait(static_cast<Zone>(z)) && zone_total[z] > best) {
            best = zone_total[z];
            v.dominant_zone = std::string(kZoneNames[z]);
            v.dominant_zone_percent = ee_zones > 0 ? 100.0 * zone_total[z] / ee_zones : 0;
        }
    if (!any_zone) v.dominant_zone.clear();

    const double u_ee = v.utilization.ee, u_r = v.utilization.render_cpu, u_g = v.utilization.gpu;
    const double top = std::max({u_ee, u_r, u_g});
    if (s.samples == 0) {
        v.limiting = "none";
        v.text = "no samples";
    } else if (!timed) {
        // A capture of the game in play: the display paces it, so nothing limits the frame but its own budget.
        v.limiting = "paced";
        v.text = std::format(
            "paced by the display (no wall time per present is measured): median EE {:.3f} ms between blanks, render "
            "CPU {:.3f} ms, GPU {:.3f} ms per present; {} hitches in {} presents",
            s.ee.median, s.render.median, s.gpu.median, s.hitches, s.samples);
    } else if (timed && top < 0.5) {
        v.limiting = "waiting";
        v.text = std::format(
            "nothing is busy for most of the wall time (EE {:.0f}%, render CPU {:.0f}%, GPU {:.0f}%): the run waited "
            "({:.0f}% on the render queue, {:.0f}% on the disc)",
            100 * u_ee, 100 * u_r, 100 * u_g, 100 * v.utilization.render_wait, 100 * v.utilization.disc_wait);
    } else if (top == u_ee) {
        v.limiting = "ee";
        v.text = std::format("limited by the EE thread: {:.0f}% of the wall time (render CPU {:.0f}%, GPU {:.0f}%)",
                             100 * u_ee, 100 * u_r, 100 * u_g);
        if (!v.dominant_zone.empty())
            v.text += std::format("; most of it in {} ({:.0f}% of the EE time)", v.dominant_zone, v.dominant_zone_percent);
    } else if (top == u_r) {
        v.limiting = "render";
        v.text = std::format(
            "limited by the render thread's CPU work: {:.0f}% of the wall time (EE {:.0f}%, GPU {:.0f}%); the EE "
            "thread waited {:.0f}% for the render queue",
            100 * u_r, 100 * u_ee, 100 * u_g, 100 * v.utilization.render_wait);
    } else {
        v.limiting = "gpu";
        v.text = std::format(
            "limited by the GPU: its lists take {:.0f}% of the wall time (EE {:.0f}%, render CPU {:.0f}%); the GPU "
            "time runs from a list's first command to its last, so CPU stalls inside a list count too",
            100 * u_g, 100 * u_ee, 100 * u_r);
    }
    return s;
}

namespace {

void write_stats(JsonWriter& j, std::string_view key, const Stats& s) {
    j.key(key).begin_object();
    j.field("median", round4(s.median)).field("p99", round4(s.p99)).field("mean", round4(s.mean));
    j.field("max", round4(s.max)).field("min", round4(s.min)).field("samples", s.samples);
    j.end_object();
}

void write_rows(JsonWriter& j, std::string_view key, const std::vector<ProfileRow>& rows, bool guest) {
    j.key(key).begin_array();
    for (const ProfileRow& r : rows) {
        j.begin_object();
        if (guest) j.field("address", std::format("0x{:08x}", r.guest)).field("name", r.detail).field("symbol", r.name);
        else {
            j.field("name", r.name);
            if (!r.detail.empty()) j.field("at", r.detail);
            if (!r.from.empty()) j.field("from", r.from);
        }
        j.field("samples", r.samples).field("percent", round4(r.percent));
        j.end_object();
    }
    j.end_array();
}

} // namespace

void write_summary_json(JsonWriter& j, const CaptureData& d, const Summary& s) {
    (void)d;
    j.key("hitches").value(s.hitches);
    j.field("over_budget", s.over_budget).field("budget_ms", round4(kBudgetMs));
    j.field("presents_per_second", round4(s.presents_per_second));
    write_stats(j, "wall_ms", s.wall);
    write_stats(j, "ee_ms", s.ee);
    write_stats(j, "render_ms", s.render);
    write_stats(j, "gpu_ms", s.gpu);
    write_stats(j, "late_ms", s.late);
    j.key("counts").begin_object();
    for (size_t i = 0; i < 6; ++i) write_stats(j, kCountKeys[i], s.counts[i]);
    j.end_object();
    if (!s.zones.empty()) {
        j.key("zones").begin_object();
        for (const ZoneSummary& z : s.zones) {
            j.key(z.name).begin_object();
            j.field("total_ms", round4(z.total_ms)).field("percent", round4(z.percent)).field("entries", z.entries);
            write_stats(j, "per_present_ms", z.per_present);
            j.end_object();
        }
        j.end_object();
    }
    j.key("totals_ms").begin_object();
    j.field("wall", round4(s.wall_total_ms)).field("ee", round4(s.ee_total_ms));
    j.field("render_cpu", round4(s.render_total_ms)).field("gpu", round4(s.gpu_total_ms));
    j.end_object();
    j.key("verdict").begin_object();
    j.field("limiting", s.verdict.limiting).field("text", s.verdict.text);
    j.key("utilization").begin_object();
    j.field("ee", round4(s.verdict.utilization.ee)).field("render_cpu", round4(s.verdict.utilization.render_cpu));
    j.field("gpu", round4(s.verdict.utilization.gpu)).field("render_wait", round4(s.verdict.utilization.render_wait));
    j.field("disc_wait", round4(s.verdict.utilization.disc_wait));
    j.end_object();
    if (!s.verdict.dominant_zone.empty())
        j.field("dominant_ee_zone", s.verdict.dominant_zone)
            .field("dominant_ee_zone_percent", round4(s.verdict.dominant_zone_percent));
    j.end_object();
}

std::string capture_json(const CaptureData& d) {
    const Summary s = summarize(d);
    JsonWriter j;
    j.begin_object();
    j.field("schema", "p3fes-perf").field("version", 1).field("source", d.source).field("name", d.name);
    j.key("machine").begin_object();
    j.field("adapter", d.machine.adapter).field("warp", d.machine.warp).field("rasterizer_ordered_views", d.machine.rov);
    j.field("resolution_scale", d.machine.resolution_scale).field("widescreen", d.machine.widescreen);
    const auto filters = d.machine.filters;
    j.field("anisotropy", filters.anisotropy).field("msaa", filters.msaa).field("fxaa", filters.fxaa);
    j.field("cpu", d.machine.cpu).field("logical_cores", d.machine.logical_cores);
    j.field("tsc_ghz", round4(d.machine.tsc_ghz));
    j.end_object();
    j.key("window").begin_object();
    j.field("first_present", d.first_present).field("presents_asked", d.presents_asked);
    j.field("presents", s.samples + s.excluded).field("complete", d.complete);
    j.field("host_seconds", round4(d.host_seconds)).field("warmup_host_seconds", round4(d.warmup_host_seconds));
    j.field("virtual_seconds", round4(d.virtual_seconds));
    j.end_object();
    // The keys F10's first version wrote stay: seconds, frames, hitches, pacer_hitches_total.
    j.field("seconds", round4(d.host_seconds)).field("frames", s.samples + s.excluded);
    j.field("excluded_samples", s.excluded).field("pacer_hitches_total", d.pacer_hitches_total);
    write_summary_json(j, d, s);
    j.key("memory").begin_object();
    j.field("peak_private_bytes", d.memory.peak_private_bytes).field("private_bytes", d.memory.private_bytes);
    j.field("peak_working_set_bytes", d.memory.peak_working_set).field("vram_bytes", d.memory.vram_bytes);
    j.end_object();
    if (!d.notes.empty()) j.field("notes", d.notes);
    if (d.fingerprint.enabled) {
        j.key("fingerprint").begin_object();
        j.key("images").begin_array();
        for (const ImageHash& h : d.fingerprint.images)
            j.begin_object().field("present", h.present).field("sha256", h.sha256).end_object();
        j.end_array();
        j.key("audio").begin_object();
        j.field("sha256", d.fingerprint.audio_sha256).field("from_sample", d.fingerprint.audio_from);
        j.field("to_sample", d.fingerprint.audio_to);
        j.end_object();
        j.end_object();
    }
    if (d.has_profile) {
        const Profile& p = d.profile;
        j.key("profile").begin_object();
        j.field("hz", p.hz).field("achieved_hz", round4(p.achieved_hz)).field("samples", p.samples);
        j.field("pause_us_mean", round4(p.pause_us_mean));
        j.field("failed", p.failed).field("window_seconds", round4(p.window_seconds)).field("stack_depth", p.stack_depth);
        j.key("threads").begin_array();
        for (const ThreadProfile& t : p.threads) {
            j.begin_object().field("thread", t.thread).field("samples", t.samples).field("idle", t.idle);
            j.field("in_guest", t.in_guest).field("in_native", t.in_native);
            j.key("zone_samples").begin_object();
            for (size_t z = 0; z < kZoneCount; ++z)
                if (t.zone_samples[z]) j.field(kZoneNames[z], t.zone_samples[z]);
            j.end_object();
            write_rows(j, "guest", t.guest, true);
            write_rows(j, "native", t.native, false);
            write_rows(j, "modules", t.modules, false);
            write_rows(j, "guest_inclusive", t.guest_inclusive, true);
            if (!t.lines.empty()) write_rows(j, "lines", t.lines, false);
            j.end_object();
        }
        j.end_array().end_object();
    }
    if (d.detail) {
        j.key("frames_detail").begin_array();
        for (const Sample& x : d.samples) {
            j.begin_object();
            j.field("present", x.present).field("wall_ms", round4(x.wall_ms)).field("ee_ms", round4(x.ee_ms));
            j.field("render_ms", round4(x.render_ms)).field("gpu_ms", round4(x.gpu_ms));
            j.field("late_ms", round4(x.late_ms)).field("hitch", x.hitch);
            if (x.excluded) j.field("excluded", true);
            j.field("draws", x.counts.draws).field("state_changes", x.counts.state_changes);
            j.field("texture_uploads", x.counts.texture_uploads).field("vertices", x.counts.vertices);
            bool zones = false;
            for (const float z : x.zone_ms) zones |= z > 0;
            if (zones) {
                j.key("zones_ms").begin_array();
                for (const float z : x.zone_ms) j.value(round4(z));
                j.end_array();
            }
            j.end_object();
        }
        j.end_array();
    }
    j.end_object();
    return j.text();
}

Memory process_memory() {
    Memory m;
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
        m.private_bytes = counters.PrivateUsage;
        m.peak_private_bytes = counters.PeakPagefileUsage;
        m.peak_working_set = counters.PeakWorkingSetSize;
    }
    return m;
}

Machine host_machine() {
    Machine m;
    int regs[4] = {};
    __cpuid(regs, 0x80000000);
    m.cpu = "unknown";
    if (static_cast<unsigned>(regs[0]) >= 0x80000004) {
        char text[49] = {};
        for (int i = 0; i < 3; ++i) {
            __cpuid(regs, 0x80000002 + i);
            std::memcpy(text + 16 * i, regs, 16);
        }
        std::string s = text;
        while (!s.empty() && s.front() == ' ') s.erase(s.begin());
        while (!s.empty() && s.back() == ' ') s.pop_back();
        m.cpu = s;
    }
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    m.logical_cores = si.dwNumberOfProcessors;
    return m;
}

const JsonValue* json_path(const JsonValue& root, std::string_view path) {
    const JsonValue* at = &root;
    while (!path.empty() && at) {
        const size_t dot = path.find('.');
        const std::string_view part = path.substr(0, dot);
        at = at->find(part);
        path = dot == std::string_view::npos ? std::string_view{} : path.substr(dot + 1);
    }
    return at;
}

double json_metric(const JsonValue& root, std::string_view path, double fallback) {
    const JsonValue* v = json_path(root, path);
    return v && v->is_number() ? v->number : fallback;
}

} // namespace p3fes::perf
