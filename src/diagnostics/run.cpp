#include "diagnostics/run.h"

#include <algorithm>
#include <print>
#include <sstream>

#include "cpu/arena.h"
#include "cpu/fault.h"
#include "cpu/guest.h"
#include "diagnostics/perf_capture.h"
#include "diagnostics/perf_recorder.h"
#include "diagnostics/vu1_compare.h"
#include "diagnostics/vu1_machine.h"
#include "recompiler/census.h"
#include "recompiler/ps2_tables.h"
#include "recompiler/recompile.h"
#include "recompiler/vu.h"
#include "install/disc.h"
#include "system/program.h"

#if P3FES_HAVE_GUEST
#include "functions.h"
#endif

using namespace p3fes::cpu;

namespace p3fes {

namespace {

// ---- run --selftest fault ----
// Small stand-ins for generated code: each does one thing a translated function can do. The hardware and
// unmapped addresses are the ones the arena leaves inaccessible (DESIGN.txt section 2).

void probe_ram(Context& c) { c.gpr[2].lo = lw(0x1000, 0x0020'0000); }
void probe_hardware_load(Context& c) { c.gpr[2].lo = lw(0x1000'F000u, 0x0020'0010); }
void probe_gs_store(Context&) { sw(0x1200'1000u, 7, 0x0020'0020); }
void probe_unmapped_load(Context& c) { c.gpr[2].lo = lbu(0x0400'0000u); }
void probe_discarded_load(Context&) { (void)lq(0x0400'0008); }
void probe_partial_store(Context&) { swr(0x0400'0001, 42); }
void probe_misaligned(Context& c) { c.gpr[2].lo = lw(0x1002, 0x0020'0040); }

std::optional<GuestStop> run_probe(GuestFn probe) {
    Context c;
    context_reset(c);
    try {
        run_guest(c, probe);
    } catch (const GuestStop& s) {
        return s;
    }
    return std::nullopt;
}

int fault_selftest(JsonWriter& out) {
    bool all = true;
    out.begin_object().key("checks").begin_array();
    const auto check = [&](std::string_view name, bool ok, const std::string& detail = {}) {
        out.begin_object().field("check", name).field("ok", ok);
        if (!detail.empty()) out.field("detail", detail);
        out.end_object();
        if (!ok) std::println(stderr, "FAILED {} {}", name, detail);
        all &= ok;
    };
    std::optional<Arena> arena;
    try {
        arena.emplace();
    } catch (const Failure& e) {
        check("the guest window can be reserved", false, e.what());
        out.end_array().field("ok", false).end_object();
        return 1;
    }

    check("an access to mapped memory is untouched", !run_probe(probe_ram));

    const auto hardware = run_probe(probe_hardware_load);
    const auto intc = ps2::hardware_register(0x1000'F000);
    check("a load from a hardware register page is a HardwareReached stop naming the register",
          hardware && intc && hardware->reason == StopReason::HardwareReached && hardware->arg0 == 0x1000'F000 &&
              !(hardware->arg1 & 0x100) &&
              std::string_view(hardware->text) == (intc->name.empty() ? intc->unit : intc->name),
          hardware ? std::string(stop_report_json(*hardware)) : "no stop");

    const auto gs = run_probe(probe_gs_store);
    check("a store to a GS register is a HardwareReached stop with the store flag",
          gs && gs->reason == StopReason::HardwareReached && gs->arg0 == 0x1200'1000 && (gs->arg1 & 0x100) &&
              std::string_view(gs->text) == "CSR");

    const auto unmapped = run_probe(probe_unmapped_load);
    check("a load from an address nothing maps is a MemoryFault stop",
          unmapped && unmapped->reason == StopReason::MemoryFault && unmapped->arg0 == 0x0400'0000 &&
              !(unmapped->arg1 & 0x100));

    const auto discarded = run_probe(probe_discarded_load);
    check("a discarded quadword load still faults", discarded && discarded->reason == StopReason::MemoryFault);
    const auto partial = run_probe(probe_partial_store);
    check("a partial store faults as a write at the first addressed byte",
          partial && partial->reason == StopReason::MemoryFault && partial->arg0 == 0x0400'0001 && (partial->arg1 & 0x100));

    const auto misaligned = run_probe(probe_misaligned);
    check("a stop thrown by guest code passes through unchanged",
          misaligned && misaligned->reason == StopReason::AddressError && misaligned->pc == 0x0020'0040);

    Context context{};
    const auto error = run_guest_catching(context, [](Context&) { throw std::runtime_error("native failure"); });
    check("a native exception retains its message and internal-error classification",
          error && error->reason == StopReason::HostError && std::string_view(error->text) == "native failure");
    check("the window works after the faults", !run_probe(probe_ram));
    out.end_array().field("ok", all).end_object();
    return all ? 0 : 1;
}

#if P3FES_HAVE_GUEST

std::string hex32(u32 v) { return std::format("0x{:08x}", v); }

// What the census knows about the guest function that holds `pc`.
void describe_function(JsonWriter& out, std::string_view key, const ee::Analysis& analysis,
                       const std::map<u32, NamedFunction>& named, u32 pc) {
    const ee::Function* f = analysis.function_containing(pc);
    if (!f) return;
    out.key(key).begin_object();
    out.field("start", hex32(f->start)).field("end", hex32(f->end));
    if (const auto it = named.find(f->start); it != named.end())
        out.field("name", it->second.name).field("library", it->second.library).field("evidence", it->second.evidence);
    out.end_object();
}

int run_guest_program(const Paths& paths, const std::map<std::string, std::string>& options, JsonWriter& out) {
    const EeImage image = load_executable(paths);
    system::ProgramOptions program;
    program.real_seconds = 10;
    if (const auto it = options.find("seconds"); it != options.end()) program.real_seconds = std::stod(it->second);
    if (const auto it = options.find("virtual-seconds"); it != options.end())
        program.kernel.time_limit_cycles = static_cast<u64>(std::stod(it->second) * static_cast<double>(system::kEeHz));
    // DESIGN.txt section 2 stops at any timer mode that enables an overflow interrupt; the game's own timer 0 needs
    // one (K-TIMER-OVF), so it is allowed unless this is asked for.
    if (options.contains("stop-on-timer-overflow")) program.kernel.timer_overflow_interrupts = 0;

    program.services.iso = paths.iso.empty() ? find_iso(paths.root) : paths.iso;
    program.services.knowledge = paths.knowledge;
    program.services.trace_calls = options.contains("trace-calls");
    if (const auto it = options.find("frames"); it != options.end())
        program.services.frame_limit = std::stoull(it->second);
    program.services.card_directory = system::scratch_card_directory(paths.local);
    // The scratch card starts with a copy of these saves (a folder holding save folders, such as a copy of
    // data/user/memcards/slot1): scripted runs can load a save instead of playing up to it.
    if (const auto it = options.find("card-seed"); it != options.end())
        program.services.card_seed = utf8_path(it->second);
    // The renderer draws every frame offscreen (DESIGN.txt section 10); --no-render turns it off for a fast boot check.
    program.services.render = !options.contains("no-render");
    program.services.render_warp = options.contains("warp");
    program.services.render_debug = options.contains("d3d-debug");
    // The internal resolution scale (an enhancement, knowledge/render_rules.md R-SCALE): 1 is the reference.
    if (const auto it = options.find("scale"); it != options.end()) {
        int scale = 0;
        try {
            scale = std::stoi(it->second);
        } catch (const std::exception&) {
        }
        if (scale < 1 || scale > 8) fail("run --scale wants a whole number from 1 to 8, not '{}'", it->second);
        program.services.render_scale = static_cast<u32>(scale);
    }
    // Widescreen 16:9 (an enhancement, knowledge/graphics_bindings.md G-WIDE and render_rules.md R-WIDE).
    program.services.render_widescreen = options.contains("widescreen");
    program.services.stop_on_opaque = options.contains("stop-on-opaque");
    program.services.screenshot_dir = paths.local / "screenshots";
    if (const auto it = options.find("screenshots"); it != options.end()) {
        std::string list = it->second.empty() ? "last" : it->second;
        std::ranges::replace(list, ',', ' ');
        std::istringstream tokens(list);
        std::string token;
        while (tokens >> token) {
            if (token == "last") {
                program.services.screenshot_last = true;
                continue;
            }
            try {
                program.services.screenshot_frames.push_back(std::stoull(token));
            } catch (const std::exception&) {
                fail("run --screenshots wants frame numbers separated by commas, or last: '{}'", token);
            }
        }
    }
    if (const auto it = options.find("screenshot-every"); it != options.end())
        program.services.screenshot_every = std::stoull(it->second);
    if (!program.services.screenshot_frames.empty() || program.services.screenshot_every ||
        program.services.screenshot_last)
        fs::create_directories(program.services.screenshot_dir);
    if (const auto it = options.find("input"); it != options.end()) {
        const auto bytes = read_file(utf8_path(it->second));
        program.services.input_script.assign(bytes.begin(), bytes.end());
    }
    // What the mixer produced (16-bit PCM WAV): headless runs are muted for the user.
    if (const auto it = options.find("audio-capture"); it != options.end())
        program.services.audio_capture = utf8_path(it->second);
    // A performance capture of a window of presents (DESIGN.txt section 8): zones, per-present times, the sampling
    // profiler and the fingerprint; the run ends at the window's last present unless --frames asks for earlier.
    std::unique_ptr<perf::Recorder> recorder;
    if (const auto it = options.find("perf-capture"); it != options.end()) {
        perf::RecorderOptions ro;
        const std::string& spec = it->second;
        const size_t colon = spec.find(':');
        try {
            ro.first = std::stoull(spec.substr(0, colon));
            if (colon != std::string::npos) ro.count = std::stoull(spec.substr(colon + 1));
        } catch (const std::exception&) {
            fail("run --perf-capture wants <first present>[:<count>], not '{}'", spec);
        }
        if (const auto n = options.find("perf-name"); n != options.end()) ro.name = n->second;
        ro.profile = options.contains("profile");
        if (const auto n = options.find("profile-lines"); n != options.end()) ro.profile_lines = n->second;
        if (const auto n = options.find("profile-hz"); n != options.end()) ro.sampler.hz = std::stod(n->second);
        if (const auto n = options.find("profile-seconds"); n != options.end()) ro.sampler.max_seconds = std::stod(n->second);
        ro.sampler.render_thread = !options.contains("no-profile-render");
        ro.fingerprint = !options.contains("no-fingerprint");
        ro.zones = !options.contains("no-zones");
        if (const auto n = options.find("hash-presents"); n != options.end()) {
            std::string list = n->second;
            std::ranges::replace(list, ',', ' ');
            std::istringstream tokens(list);
            std::string token;
            while (tokens >> token) ro.hash_presents.push_back(std::stoull(token));
        }
        ro.knowledge = paths.knowledge;
        ro.warp = options.contains("warp");
        recorder = std::make_unique<perf::Recorder>(ro);
        if (program.services.frame_limit == 0 || program.services.frame_limit > recorder->last_present())
            program.services.frame_limit = recorder->last_present();
        program.services.hash_frames = recorder->hash_presents();
        program.on_finish = [&recorder](system::Services& services) { recorder->collect(services); };
        perf::g_recorder.store(recorder.get());
    }
    // The VU1 reference machine (p3fes-tool only, src/diagnostics/vu1_machine.h): with --vu-census every VIF1 transfer the
    // game starts runs through it as the console would, and the report lists the microprograms that ran
    // (knowledge/vu1_programs.md, "The reference machine").
    // With --vu-check the kicks of each frame are also compared with the renderer's vertex shader model (vu1_compare.h).
    std::unique_ptr<vu1check::Machine> vu1;
    std::unique_ptr<vu1check::Compare> vu1_compare;
    if (options.contains("vu-census") || options.contains("vu-check") || options.contains("vu-listing")) {
        vu1 = std::make_unique<vu1check::Machine>();
        if (options.contains("vu-check")) {
            vu1_compare = std::make_unique<vu1check::Compare>();
            const auto number = [&](const char* key) -> u64 {
                const auto it = options.find(key);
                return it == options.end() ? 0 : std::stoull(it->second);
            };
            vu1_compare->set_window(number("vu-check-from"), number("vu-check-every"));
            vu1->set_running(vu1_compare->machine_needed_after(0));
        }
        vu1->enable_listing(options.contains("vu-listing"));
        vu1->capture_constants(options.contains("vu-dump-constants"));
        program.services.transfer_observer = [&vu1, &vu1_compare](u32 path, u32 address, u32 qwords, u32) {
            if (path == 2) return vu1->send_gif(address, qwords); // GIF (PATH3): the register writes (XYOFFSET)
            if (path != 1) return;                                // VIF1
            if (qwords) vu1->send_normal(address, qwords);
            else vu1->send_chain(address);
            if (!vu1_compare) vu1->take_kicks();
        };
        if (vu1_compare)
            program.services.present_observer = [&vu1, &vu1_compare](const graphics::DrawList& list) {
                vu1_compare->add_frame(list);
                vu1_compare->compare(vu1->take_kicks());
                vu1->set_running(vu1_compare->machine_needed_after(vu1_compare->presents_seen()));
            };
    }
    system::ProgramOutcome outcome =
        system::run_program(image, guest::kFunctionTable, guest::kFunctionTableSize, guest::f_00100008, program);
    perf::g_recorder.store(nullptr);
    const system::RunResult& r = outcome.result;
    std::optional<perf::CaptureData> capture;
    if (recorder) {
        capture = recorder->finish();
        capture->detail = true;
        write_text(paths.local / "reports" / std::format("perf_{}.json", recorder->options().name), perf::capture_json(*capture));
    }

    const bool clean = r.stop && ((r.stop->reason == StopReason::Exit && r.stop->arg0 == 0) ||
                                  (r.stop->reason == StopReason::Frames && program.services.frame_limit != 0));
    out.begin_object();
    out.field("ok", clean);
    out.field("ended", r.stop ? stop_reason_name(r.stop->reason) : "no_stop");
    out.field("entry", "0x00100008").field("host_seconds", outcome.seconds);
    out.field("watchdog_fired", outcome.watchdog_fired);
    if (capture) {
        // The report carries the summary; the file perf_<name>.json has the per-present rows and the profile.
        perf::CaptureData brief = *capture;
        brief.detail = false;
        brief.has_profile = false;
        const std::string text = perf::capture_json(brief);
        out.key("perf").json(std::string_view(text).substr(0, text.size() - 1));
        out.field("perf_file", std::format("data/local/reports/perf_{}.json", recorder->options().name));
    }

    out.key("virtual_time").begin_object();
    out.field("ee_cycles", r.cycles);
    out.field("seconds", static_cast<double>(r.cycles) / static_cast<double>(system::kEeHz));
    out.field("vertical_blanks", r.vblanks);
    out.end_object();

    out.key("kernel").begin_object();
    out.field("kernel_calls", r.kernel_calls).field("thread_switches", r.thread_switches);
    out.field("interrupts_delivered", r.interrupts_delivered);
    out.field("interrupts_with_no_handler", r.interrupts_unhandled);
    out.field("handler_chains_stopped", r.handler_chains_stopped);
    out.field("safe_point_slow_paths", r.slow_safe_points).field("timer_events", r.events_run);
    out.field("alarms_fired", r.alarms_fired).field("tlb_entries_set", r.tlb_entries_set);
    out.field("intc_mask", hex32(r.intc_mask)).field("dmac_mask", hex32(r.dmac_mask));
    out.field("gs_imr", std::format("0x{:016x}", r.gs_imr)).field("osd_config", hex32(r.osd_config));
    out.key("timers").begin_array();
    for (size_t i = 0; i < r.timers.size(); ++i) {
        const system::TimerState& t = r.timers[i];
        if (!t.loads && !t.stores) continue;
        out.begin_object().field("timer", i).field("mode", hex32(t.mode)).field("comp", t.comp).field("hold", t.hold);
        out.field("loads", t.loads).field("stores", t.stores).field("overflow_interrupts", t.overflow_interrupts);
        out.end_object();
    }
    out.end_array();
    out.key("display").begin_object();
    out.field("configured", r.display.configured).field("interlace", r.display.interlace);
    out.field("mode", r.display.mode).field("frame", r.display.frame).field("fields", r.display.fields);
    out.end_object();
    out.end_object();

    if (!outcome.services_json.empty())
        out.key("services").json(std::string_view(outcome.services_json).substr(0, outcome.services_json.size() - 1));
    if (vu1) {
        // Each program by the instruction index MSCAL started it at, named by the upload of knowledge/vu_code.tsv its code
        // came from (the upload with the greatest header at or below the code's address).
        std::vector<std::pair<u32, u32>> uploads; // header, load address
        {
            const auto bytes = read_file(paths.knowledge / "vu_code.tsv");
            std::istringstream lines(std::string(bytes.begin(), bytes.end()));
            std::string line;
            while (std::getline(lines, line)) {
                if (!line.starts_with("0x")) continue;
                std::istringstream cols(line);
                std::string header, chunks, tags, count, load;
                std::getline(cols, header, '\t'), std::getline(cols, chunks, '\t'), std::getline(cols, tags, '\t');
                std::getline(cols, count, '\t'), std::getline(cols, load, '\t');
                uploads.emplace_back(static_cast<u32>(std::stoul(header, nullptr, 16)),
                                     static_cast<u32>(std::stoul(load, nullptr, 16)));
            }
            std::ranges::sort(uploads);
        }
        out.key("vu1_census").begin_object();
        out.field("chains", vu1->chains()).field("vif_unsupported", vu1->vif_unsupported());
        out.field("problem", vu1->last_problem());
        out.key("programs").begin_array();
        for (const auto& [pc, s] : vu1->programs()) {
            const u32 source = vu1->code_source(pc);
            const auto it = std::ranges::upper_bound(uploads, std::pair<u32, u32>{source, ~0u});
            out.begin_object().field("start", pc).field("code_from", hex32(source));
            if (source && it != uploads.begin()) {
                const auto& [header, load] = *std::prev(it);
                out.field("upload", hex32(header)).field("load_address", load / 8).field("entry_in_upload", pc - load / 8);
            }
            out.field("runs", s.runs).field("kicks", s.kicks).field("vertices", s.vertices).field("cycles", s.cycles);
            out.field("efu_ops", s.efu_ops).field("unsupported", s.unsupported).field("overruns", s.overruns);
            out.end_object();
        }
        out.end_array();
        out.end_object();
    }
    if (vu1_compare) {
        out.key("vu1_check");
        vu1_compare->report(out);
    }
    if (vu1 && options.contains("vu-listing")) {
        // Per entry point, every instruction it executed, in address order: pc, where the code came from, how often it ran.
        std::string text;
        for (const auto& [entry, lines] : vu1->listing()) {
            text += std::format("entry {} ({} instructions executed)\n", entry, lines.size());
            for (const auto& [pc, x] : lines)
                text += std::format("  {:4} {:08x} {:9}  {}\n", pc, x.source, x.count,
                                    vu::disassemble(vu::decode(static_cast<u32>(x.code), static_cast<u32>(x.code >> 32)), pc));
        }
        write_text(paths.local / "reports" / "vu1_listing.txt", text);
        out.field("vu1_listing", "data/local/reports/vu1_listing.txt");
    }
    out.key("threads").begin_array();
    for (const system::ThreadSnapshot& t : r.threads) {
        out.begin_object().field("id", t.id).field("state", t.state).field("priority", t.priority);
        out.field("initial_priority", t.initial_priority).field("entry", hex32(t.entry));
        out.field("stack", hex32(t.stack)).field("stack_size", hex32(t.stack_size));
        if (!t.wait.empty()) out.field("waiting_on", t.wait).field("wait_id", t.wait_id);
        out.field("wakeups", t.wakeups).field("last_pc", hex32(t.pc)).field("current", t.current);
        out.end_object();
    }
    out.end_array();
    out.key("interrupt_handlers").begin_array();
    for (const system::HandlerSnapshot& h : r.handlers)
        out.begin_object()
            .field("kind", h.kind)
            .field("cause", h.cause)
            .field("id", h.id)
            .field("function", hex32(h.function))
            .field("enabled", h.enabled)
            .end_object();
    out.end_array();
    out.key("kernel_calls_made").begin_array();
    for (const auto& [name, count] : r.kernel_call_counts)
        out.begin_object().field("name", name).field("count", count).end_object();
    out.end_array();

    if (r.stop) {
        const std::string report = stop_report_json(*r.stop, r.context ? &*r.context : nullptr);
        out.key("stop").json(std::string_view(report).substr(0, report.size() - 1));
        const u32 where = r.stop->function ? r.stop->function : r.stop->pc;
        if (where || r.stop->caller) {
            std::println(stderr, "Naming the functions involved in the stop");
            const ee::Analysis analysis(image);
            const auto named = identify_functions(analysis);
            if (where) describe_function(out, "function", analysis, named, where);
            if (r.stop->caller) describe_function(out, "caller_function", analysis, named, r.stop->caller - 8);
        }
    }
    out.end_object();
    if (r.stop && r.stop->reason == StopReason::HostError) return 3;
    if (capture && !capture->complete) return 1;
    return clean ? 0 : 1;
}

#endif

}  // namespace

int run_command(const Paths& paths, const std::map<std::string, std::string>& options, JsonWriter& out) {
    if (const auto it = options.find("selftest"); it != options.end()) {
        if (it->second == "fault") return fault_selftest(out);
        if (it->second == "threads") return thread_selftest(out);
        if (it->second == "services") return services_selftest(paths, out);
        if (it->second == "graphics") return graphics_selftest(paths, out);
        if (it->second == "render") return render_selftest(paths, out);
        if (it->second == "audio") return audio_selftest(paths, out);
        if (it->second == "cards") return cards_selftest(paths, out);
        if (it->second == "input") return input_selftest(out);
        if (it->second == "play") return play_selftest(paths, out);
        if (it->second == "all") {
            JsonWriter fault, threads, services, graphics, render, audio, cards, input, play;
            const int a = fault_selftest(fault);
            const int b = thread_selftest(threads);
            const int d = services_selftest(paths, services);
            const int e = graphics_selftest(paths, graphics);
            const int f = render_selftest(paths, render);
            const int g = cards_selftest(paths, cards), h = input_selftest(input), i = play_selftest(paths, play);
            const int j = audio_selftest(paths, audio);
            const bool all = a == 0 && b == 0 && d == 0 && e == 0 && f == 0 && g == 0 && h == 0 && i == 0 && j == 0;
            out.begin_object().field("ok", all);
            out.key("fault").json(std::string_view(fault.text()).substr(0, fault.text().size() - 1));
            out.key("threads").json(std::string_view(threads.text()).substr(0, threads.text().size() - 1));
            out.key("services").json(std::string_view(services.text()).substr(0, services.text().size() - 1));
            out.key("graphics").json(std::string_view(graphics.text()).substr(0, graphics.text().size() - 1));
            out.key("render").json(std::string_view(render.text()).substr(0, render.text().size() - 1));
            out.key("audio").json(std::string_view(audio.text()).substr(0, audio.text().size() - 1));
            out.key("cards").json(std::string_view(cards.text()).substr(0, cards.text().size() - 1));
            out.key("input").json(std::string_view(input.text()).substr(0, input.text().size() - 1));
            out.key("play").json(std::string_view(play.text()).substr(0, play.text().size() - 1));
            out.end_object();
            return all ? 0 : 1;
        }
        fail("run --selftest knows: fault, threads, services, graphics, render, audio, cards, input, play, all");
    }
#if P3FES_HAVE_GUEST
    return run_guest_program(paths, options, out);
#else
    (void)paths;
    fail("the guest code is not built: run p3fes-tool recompile --stage all, then build again");
#endif
}

}  // namespace p3fes
