#include "diagnostics/run.h"

#include <atomic>
#include <chrono>
#include <print>
#include <thread>

#include "cpu/arena.h"
#include "cpu/fault.h"
#include "cpu/guest.h"
#include "recompiler/census.h"
#include "recompiler/ps2_tables.h"
#include "recompiler/recompile.h"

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
    const auto check = [&](std::string_view name, bool ok, std::string_view detail = {}) {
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
    check("a load from a hardware register page is a HardwareAccess stop naming the register",
          hardware && intc && hardware->reason == StopReason::HardwareAccess && hardware->arg0 == 0x1000'F000 &&
              !(hardware->arg1 & 0x100) &&
              std::string_view(hardware->text) == (intc->name.empty() ? intc->unit : intc->name),
          hardware ? std::string(stop_report_json(*hardware)) : "no stop");

    const auto gs = run_probe(probe_gs_store);
    check("a store to a GS register is a HardwareAccess stop with the store flag",
          gs && gs->reason == StopReason::HardwareAccess && gs->arg0 == 0x1200'1000 && (gs->arg1 & 0x100) &&
              std::string_view(gs->text) == "CSR");

    const auto unmapped = run_probe(probe_unmapped_load);
    check("a load from an address nothing maps is a MemoryFault stop",
          unmapped && unmapped->reason == StopReason::MemoryFault && unmapped->arg0 == 0x0400'0000 &&
              !(unmapped->arg1 & 0x100));

    const auto misaligned = run_probe(probe_misaligned);
    check("a stop thrown by guest code passes through unchanged",
          misaligned && misaligned->reason == StopReason::AddressError && misaligned->pc == 0x0020'0040);

    check("the window works after the faults", !run_probe(probe_ram));
    out.end_array().field("ok", all).end_object();
    return all ? 0 : 1;
}

#if P3FES_HAVE_GUEST

constexpr u32 kStackTop = layout::kRamSize - 0x1000;  // the top of main RAM, less a margin
constexpr u64 kExitAddress = 0xDEAD'0000;             // $ra on entry: the entry function returns to the host

// The guest function that holds `pc`, with what the census knows about it.
void describe_function(JsonWriter& out, const EeImage& image, u32 pc) {
    std::println(stderr, "Naming the function that stopped");
    const ee::Analysis analysis(image);
    const ee::Function* f = analysis.function_containing(pc);
    if (!f) return;
    out.key("function").begin_object();
    out.field("start", std::format("0x{:08x}", f->start)).field("end", std::format("0x{:08x}", f->end));
    const auto named = identify_functions(analysis);
    if (const auto it = named.find(f->start); it != named.end())
        out.field("name", it->second.name).field("library", it->second.library).field("evidence", it->second.evidence);
    out.end_object();
}

int run_guest_program(const Paths& paths, double seconds, JsonWriter& out) {
    const EeImage image = load_executable(paths);
    Arena arena;
    arena.load_image(image);
    set_function_table(guest::kFunctionTable, guest::kFunctionTableSize);

    Context c;
    context_reset(c);
    c.gpr[29].lo = kStackTop;
    c.gpr[28].lo = image.gp();
    c.gpr[31].lo = kExitAddress;

    std::atomic<bool> finished{false};
    std::thread watchdog([&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        while (!finished && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if (!finished) request_stop(c);
    });
    const auto started = std::chrono::steady_clock::now();
    std::optional<GuestStop> stop;
    try {
        run_guest(c, guest::f_00100008);
    } catch (const GuestStop& s) {
        stop = s;
    }
    finished = true;
    watchdog.join();
    const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();

    out.begin_object();
    if (!stop) {
        out.field("ok", true).field("ended", "returned").field("seconds", elapsed);
        out.field("note", "the entry function returned to the host");
        out.end_object();
        return 0;
    }
    out.field("ok", false).field("ended", stop->reason == StopReason::TimeLimit ? "time_limit" : "stop");
    out.field("seconds", elapsed).field("entry", "0x00100008");
    const std::string report = stop_report_json(*stop, &c);
    out.key("stop").json(std::string_view(report).substr(0, report.size() - 1));
    if (stop->pc) describe_function(out, image, stop->pc);
    out.end_object();
    return 1;
}

#endif

}  // namespace

int run_command(const Paths& paths, const std::map<std::string, std::string>& options, JsonWriter& out) {
    if (const auto it = options.find("selftest"); it != options.end()) {
        if (it->second != "fault") fail("run --selftest knows only: fault");
        return fault_selftest(out);
    }
#if P3FES_HAVE_GUEST
    double seconds = 10;
    if (const auto it = options.find("seconds"); it != options.end()) seconds = std::stod(it->second);
    return run_guest_program(paths, seconds, out);
#else
    (void)paths;
    fail("the guest code is not built: run p3fes-tool recompile --stage all, then build again");
#endif
}

}  // namespace p3fes
