#include "diagnostics/perf_recorder.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <unordered_map>

#include <windows.h>

#include <intrin.h>
#include <psapi.h>

#include "common/file.h"
#include "system/services.h"

namespace p3fes::perf {

std::atomic<Recorder*> g_recorder{nullptr};

namespace {

u64 qpc() {
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    return static_cast<u64>(v.QuadPart);
}

double qpc_seconds(u64 ticks) {
    static const double per_second = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return static_cast<double>(f.QuadPart);
    }();
    return static_cast<double>(ticks) / per_second;
}

constexpr double kEeHz = 294'912'000.0;

// knowledge/functions.tsv: start, end, instructions, seed, direct_path_from_entry, name, library, evidence.
std::unordered_map<u32, std::string> load_guest_names(const fs::path& knowledge) {
    std::unordered_map<u32, std::string> names;
    if (knowledge.empty()) return names;
    std::ifstream in(knowledge / "functions.tsv");
    std::string line;
    bool header = true;
    while (std::getline(in, line)) {
        if (header) {
            header = false;
            continue;
        }
        std::vector<std::string_view> cols;
        std::string_view rest = line;
        while (true) {
            const size_t tab = rest.find('\t');
            cols.push_back(rest.substr(0, tab));
            if (tab == std::string_view::npos) break;
            rest.remove_prefix(tab + 1);
        }
        if (cols.size() < 7 || cols[5].empty()) continue;
        try {
            const u32 start = static_cast<u32>(std::stoul(std::string(cols[0]), nullptr, 16));
            std::string text(cols[5]);
            if (!cols[6].empty()) text += " (" + std::string(cols[6]) + ")";
            names.emplace(start, std::move(text));
        } catch (const std::exception&) {
        }
    }
    return names;
}

} // namespace

Recorder::Recorder(RecorderOptions options) : options_(std::move(options)) {
    options_.first = std::max<u64>(options_.first, 2);
    options_.count = std::max<u64>(options_.count, 1);
    hash_presents_ = options_.hash_presents;
    if (options_.fingerprint && hash_presents_.empty()) {
        hash_presents_ = {options_.first + options_.count / 4, options_.first + options_.count / 2, last_present()};
        std::ranges::sort(hash_presents_);
        hash_presents_.erase(std::unique(hash_presents_.begin(), hash_presents_.end()), hash_presents_.end());
    }
    raw_.reserve(options_.count + 2);
    run_start_qpc_ = qpc();
    machine_ = host_machine();
    machine_.warp = options_.warp;
}

Recorder::~Recorder() {
    g_zones.enabled.store(false);
    if (sampler_) sampler_->stop();
    sampler_.reset();
}

void Recorder::prepare() {
    prepared_ = true;
    if (!options_.profile) return;
    ee_handle_ = duplicate_current_thread();
    void* render = nullptr;
    if (system::Services* s = system::running_services(); s && s->graphics.renderer)
        render = duplicate_thread_handle(s->graphics.renderer->thread_handle());
    sampler_ = std::make_unique<Sampler>(options_.sampler, ee_handle_, render); // takes the handles
}

void Recorder::begin(u64 tsc, u64 cycles) {
    g_zones.ticks = {};
    g_zones.entries = {};
    g_zones.last = tsc;
    g_zones.current.store(static_cast<u8>(Zone::Guest), std::memory_order_relaxed);
    if (options_.zones) g_zones.enabled.store(true, std::memory_order_relaxed);
    Raw& r = raw_.emplace_back();
    window_begin_qpc_ = qpc();
    r.present = 0, r.cycles = cycles, r.tsc = tsc, r.qpc = window_begin_qpc_;
    if (options_.fingerprint)
        if (system::Services* s = system::running_services(); s && s->audio)
            s->audio->mixer.set_hash_window(audio::Mixer::samples_at(cycles), UINT64_MAX);
    if (sampler_) sampler_->start();
    state_ = State::Running;
}

void Recorder::end() {
    g_zones.enabled.store(false, std::memory_order_relaxed);
    entries_ = g_zones.entries;
    if (sampler_) sampler_->stop();
    if (options_.fingerprint)
        if (system::Services* s = system::running_services(); s && s->audio)
            s->audio->mixer.set_hash_end(audio::Mixer::samples_at(raw_.back().cycles));
    state_ = State::Done;
}

void Recorder::on_present(u64 present, u64 cycles) {
    if (state_ == State::Done) return;
    if (!prepared_) prepare();
    if (state_ == State::Waiting) {
        if (present + 1 < options_.first) return;
        begin(ticks(), cycles); // this present is the baseline: the window's first sample ends at the next one
        return;
    }
    const u64 t = ticks();
    zones_settle(t);
    Raw& r = raw_.emplace_back(); // reserved: no allocation
    r.present = present, r.cycles = cycles, r.tsc = t, r.qpc = qpc();
    r.zone_ticks = g_zones.ticks;
    if (present >= last_present() || raw_.size() >= raw_.capacity()) end();
}

void Recorder::collect(system::Services& s) {
    collected_ = true;
    size_t count = 0;
    table_ = cpu::function_table(count);
    table_size_ = count;
    if (state_ == State::Running) end(); // the run ended inside the window
    if (render::Renderer* r = s.graphics.renderer.get()) {
        r->wait_idle();
        const std::vector<render::FrameStats> stats = r->frame_stats();
        for (size_t i = 1; i < raw_.size(); ++i) {
            const u64 present = raw_[i].present;
            RenderRow row;
            row.frame = present;
            const render::FrameStats* f = present >= 1 && present <= stats.size() ? &stats[present - 1] : nullptr;
            if (!f || f->frame != present) {
                f = nullptr;
                for (const render::FrameStats& candidate : stats)
                    if (candidate.frame == present) {
                        f = &candidate;
                        break;
                    }
            }
            if (f) {
                row.cpu_ms = static_cast<float>(f->cpu_ms);
                row.gpu_ms = static_cast<float>(f->gpu_ms);
                row.counts.draws = static_cast<u32>(f->draws);
                row.counts.state_changes = static_cast<u32>(f->state_changes);
                row.counts.texture_uploads = static_cast<u32>(f->texture_uploads);
                row.counts.vertices = static_cast<u32>(f->vertices);
                row.counts.commands = static_cast<u32>(f->commands);
                row.counts.mesh_draws = static_cast<u32>(f->mesh_draws);
            }
            render_rows_.push_back(row);
        }
        for (const auto& [frame, hash] : r->image_hashes()) images_.push_back({frame, hash});
        machine_.adapter = r->device().adapter;
        machine_.warp = r->device().warp;
        machine_.rov = r->device().rov;
        machine_.resolution_scale = r->scale();
        machine_.widescreen = r->widescreen();
        machine_.filters = r->filters();
        memory_.vram_bytes = r->video_memory_in_use();
    }
    if (options_.fingerprint && s.audio) {
        audio_hash_ = s.audio->mixer.hash_hex();
        audio_from_ = s.audio->mixer.hash_from();
        audio_to_ = s.audio->mixer.hash_to();
    }
    const Memory m = process_memory();
    memory_.private_bytes = m.private_bytes, memory_.peak_private_bytes = m.peak_private_bytes,
    memory_.peak_working_set = m.peak_working_set;
}

CaptureData Recorder::finish() {
    CaptureData d;
    d.source = "p3fes-tool run";
    d.name = options_.name;
    d.machine = machine_;
    d.first_present = options_.first;
    d.presents_asked = options_.count;
    d.memory = memory_;
    d.notes =
        "wall_ms is the host time between presents; ee_ms is the EE thread's own time (guest code, kernel and "
        "bindings) with the waits left out; render_ms is the render thread's CPU time for the list; gpu_ms runs from "
        "the list's first GPU command to its last, so a CPU-starved GPU counts the gaps.";
    if (raw_.size() >= 2) {
        const Raw& first = raw_.front();
        const Raw& last = raw_.back();
        d.complete = state_ == State::Done && last.present >= last_present();
        const double window_seconds = qpc_seconds(last.qpc - first.qpc);
        d.host_seconds = window_seconds;
        d.warmup_host_seconds = qpc_seconds(window_begin_qpc_ - run_start_qpc_);
        d.virtual_seconds = static_cast<double>(last.cycles - first.cycles) / kEeHz;
        // Time stamp ticks to milliseconds, calibrated by the window itself against the performance counter.
        const double ticks_total = static_cast<double>(last.tsc - first.tsc);
        const double ms_per_tick = ticks_total > 0 ? window_seconds * 1000.0 / ticks_total : 0;
        d.machine.tsc_ghz = ms_per_tick > 0 ? 1e-6 / ms_per_tick : 0;
        d.samples.reserve(raw_.size() - 1);
        for (size_t i = 1; i < raw_.size(); ++i) {
            const Raw& a = raw_[i - 1];
            const Raw& b = raw_[i];
            Sample s;
            s.present = b.present;
            s.wall_ms = static_cast<float>(static_cast<double>(b.tsc - a.tsc) * ms_per_tick);
            double ee = 0;
            for (size_t z = 0; z < kZoneCount; ++z) {
                const double ms = static_cast<double>(b.zone_ticks[z] - a.zone_ticks[z]) * ms_per_tick;
                s.zone_ms[z] = static_cast<float>(ms);
                if (!zone_is_wait(static_cast<Zone>(z))) ee += ms;
            }
            s.ee_ms = static_cast<float>(options_.zones ? ee : static_cast<double>(s.wall_ms));
            if (i - 1 < render_rows_.size() && render_rows_[i - 1].frame == b.present) {
                s.render_ms = render_rows_[i - 1].cpu_ms;
                s.gpu_ms = render_rows_[i - 1].gpu_ms;
                s.counts = render_rows_[i - 1].counts;
            }
            s.excluded = std::ranges::find(hash_presents_, b.present) != hash_presents_.end();
            d.samples.push_back(s);
        }
        d.zone_entries = entries_;
    } else {
        d.complete = false;
    }
    if (options_.fingerprint) {
        d.fingerprint.enabled = true;
        d.fingerprint.images = images_;
        std::ranges::sort(d.fingerprint.images, {}, &ImageHash::present);
        d.fingerprint.audio_sha256 = audio_hash_;
        d.fingerprint.audio_from = audio_from_;
        d.fingerprint.audio_to = audio_to_;
    }
    if (sampler_) {
        sampler_->stop();
        const auto names = load_guest_names(options_.knowledge);
        ResolveOptions ro;
        ro.table = table_;
        ro.table_size = table_size_;
        ro.lines_of = options_.profile_lines;
        ro.guest_name = [&names](u32 address) {
            const auto it = names.find(address);
            return it == names.end() ? std::string() : it->second;
        };
        d.profile = sampler_->resolve(ro, d.host_seconds);
        d.has_profile = true;
    }
    return d;
}

} // namespace p3fes::perf
