// cpu --bench (DESIGN.txt sections 2 and 8): how long translated functions take, the translated side only. Each
// function is called with fixed inputs (the whole-function check's pointers and small integers, a scratch area
// of random words) many times in a row; the report is nanoseconds per call. The same command on code generated
// with and without register promotion is what compares the two.

#include <windows.h>

#include <malloc.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <print>
#include <set>
#include <thread>

#include "cpu/arena.h"
#include "cpu/fault.h"
#include "cpu/guest.h"
#include "diagnostics/cpu_check.h"
#include "recompiler/recompile.h"

#if P3FES_HAVE_GUEST
#include "functions.h"
#endif

using namespace p3fes::cpu;

namespace p3fes {

namespace {

#if P3FES_HAVE_GUEST

using Clock = std::chrono::steady_clock;

constexpr u32 kScratch = 0x00B0'0000;
constexpr u32 kScratchSize = 0x2'0000;
constexpr u32 kStackTop = kScratch + kScratchSize - 0x100;
constexpr u32 kReturnAddress = 0x01F0'0000;

// What the driver function calls: `target` `iterations` times with the argument registers set again each time.
struct Job {
    GuestFn target = nullptr;
    u32 iterations = 0;
    u64 args[4]{};
    u64 gp = 0;
};
Job g_job;

void driver(Context& c) {
    for (u32 i = 0; i < g_job.iterations; ++i) {
        c.gpr[4].lo = g_job.args[0];
        c.gpr[5].lo = g_job.args[1];
        c.gpr[6].lo = g_job.args[2];
        c.gpr[7].lo = g_job.args[3];
        c.gpr[28].lo = g_job.gp;
        c.gpr[29].lo = kStackTop;
        c.gpr[31].lo = kReturnAddress;
        g_job.target(c);
    }
}
void nothing(Context&) {}

// Ends a run that does not return (a loop on these inputs) through the runtime's time limit.
class Watchdog {
public:
    Watchdog() : thread_([this](std::stop_token token) { watch(token); }) {}
    void arm(std::chrono::milliseconds limit) {
        std::lock_guard lock(mutex_);
        deadline_ = Clock::now() + limit;
        armed_ = true;
    }
    void disarm() {
        std::lock_guard lock(mutex_);
        armed_ = false;
        clear_stop_request();
    }

private:
    void watch(std::stop_token token) {
        while (!token.stop_requested()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            std::lock_guard lock(mutex_);
            if (armed_ && Clock::now() > deadline_) {
                armed_ = false;
                request_stop();
            }
        }
    }
    std::mutex mutex_;
    Clock::time_point deadline_;
    bool armed_ = false;
    std::jthread thread_;
};

// Runs the job; the seconds it took, or nothing when the guest code stopped.
std::optional<double> run_job(Context& c, Watchdog& watchdog, std::chrono::milliseconds limit) {
    watchdog.arm(limit);
    const auto begin = Clock::now();
    bool stopped = false;
    try {
        run_guest(c, driver);
    } catch (const GuestStop&) {
        stopped = true;
    }
    const auto end = Clock::now();
    watchdog.disarm();
    if (stopped) return std::nullopt;
    return std::chrono::duration<double>(end - begin).count();
}

struct Timing {
    u32 address = 0;
    double ns = 0;
};

struct Summary {
    u32 attempted = 0, timed = 0;
    std::vector<Timing> times;
};

void write_summary(JsonWriter& out, std::string_view key, const Summary& s, bool detail) {
    std::vector<double> ns;
    for (const Timing& t : s.times) ns.push_back(t.ns);
    std::ranges::sort(ns);
    const auto at = [&](double q) {
        return ns.empty() ? 0.0 : ns[std::min(ns.size() - 1, static_cast<size_t>(q * ns.size()))];
    };
    double sum = 0;
    for (const double v : ns) sum += v;
    out.key(key).begin_object();
    out.field("functions_attempted", s.attempted).field("functions_timed", s.timed);
    out.field("ns_per_call_mean", s.timed ? sum / s.timed : 0.0).field("ns_per_call_median", at(0.5));
    out.field("ns_per_call_p90", at(0.9)).field("ns_per_call_p99", at(0.99)).field("ns_per_call_total", sum);
    if (detail) {
        out.key("functions").begin_array();
        for (const Timing& t : s.times)
            out.begin_array().value(std::format("0x{:08x}", t.address)).value(t.ns).end_array();
        out.end_array();
    }
    out.end_object();
}

// ---- signatures: what each function leaves behind, to compare two builds of the generated code ----

u64 mix(u64 h, u64 v) {
    h = (h ^ v) * 0x0000'0100'0000'01B3ull;
    return h ^ (h >> 29);
}

// The architectural state that survives a function: registers (both halves), HI, LO, SA, COP0, the FPU's registers and
// accumulator and its condition bit, the VU0 registers, Q and I, and both accumulators' overflow latches, which later
// multiply-adds read. The cause and sticky bits of FCR31 and the VU0 flags are left out: code generated without exact
// flags does not compute them.
u64 hash_registers(const Context& c) {
    u64 h = 0xCBF2'9CE4'8422'2325ull;
    for (unsigned r = 1; r < 32; ++r) h = mix(mix(h, c.gpr[r].lo), c.gpr[r].hi);
    h = mix(mix(h, c.hi.lo), c.hi.hi);
    h = mix(mix(h, c.lo.lo), c.lo.hi);
    h = mix(mix(h, c.sa), c.fcr31 & fpu::fcr31::C);
    h = mix(h, c.fpu_acc);
    for (const u32 f : c.fpr) h = mix(h, f);
    for (unsigned r = 1; r < 32; ++r)
        for (const u32 lane : c.vf[r]) h = mix(h, lane);
    for (const u32 lane : c.vu_acc) h = mix(h, lane);
    for (const u16 v : c.vi) h = mix(h, v);
    for (const u32 v : c.cop0) h = mix(h, v);
    h = mix(mix(h, c.fpu_acc_overflow), c.vu_acc_overflow);
    return mix(mix(h, c.vu_q), c.vu_i);
}

// The pages of RAM that differ from `pristine`, their numbers and contents, put back as they were. From `zeros` on, pristine
// RAM is all zero, and a page of zeros is known by itself.
u64 hash_and_restore_memory(const std::vector<u8>& pristine, size_t zeros) {
    constexpr size_t kPage = 4096;
    u8* now = layout::host_address(0);
    u64 h = 0x1234'5678'9ABC'DEF0ull;
    for (size_t at = 0; at < pristine.size(); at += kPage) {
        if (at >= zeros ? !now[at] && std::memcmp(now + at, now + at + 1, kPage - 1) == 0
                        : std::memcmp(now + at, pristine.data() + at, kPage) == 0)
            continue;
        h = mix(h, at);
        for (size_t k = 0; k < kPage; k += 8) {
            u64 word;
            std::memcpy(&word, now + at + k, 8);
            h = mix(h, word);
        }
        std::memcpy(now + at, pristine.data() + at, kPage);
    }
    return h;
}

// How many loop back-edges a function may take for its signature. A count of the guest's own work, so that the point where
// a function that waits for something is cut does not depend on the host.
constexpr s32 kSignatureBackEdges = 1 << 20;

// A function that recurses without end on these inputs uses up the host's stack: a stop, not a crash.
bool on_this_stack(u64 address, u64* bytes) {
    ULONG_PTR low = 0, high = 0;
    GetCurrentThreadStackLimits(&low, &high);
    *bytes = high - low;
    return address >= low && address < high;
}

#endif

}  // namespace

u64 run_bench(const Paths& paths, const CpuOptions& options, JsonWriter& out) {
#if !P3FES_HAVE_GUEST
    (void)paths;
    (void)options;
    (void)out;
    fail("the guest code is not built: run p3fes-tool recompile --stage all, then build again");
#else
    const EeImage image = load_executable(paths);
    const ee::Analysis analysis(image);
    std::map<std::string, u32> rejected;
    std::set<u32> leaves;
    for (const LeafCandidate& c : leaf_candidates(analysis, rejected, bound_function_addresses(paths)))
        leaves.insert(c.start);

    cpu::Arena arena;
    arena.load_image(image);
    set_function_table(guest::kFunctionTable, guest::kFunctionTableSize);
    // Each function starts from the memory the image was loaded with, so what an earlier one did (or where the
    // time limit cut it short) cannot change the path a later one takes.
    const std::vector<u8> pristine(layout::host_address(0), layout::host_address(0) + layout::kRamSize);
    Context c;
    context_reset(c);
    Watchdog watchdog;

    // The cost of the driver's own loop, taken off every measurement.
    g_job = {};
    g_job.target = nothing;
    g_job.iterations = 2'000'000;
    double overhead = 1e9;
    for (u32 r = 0; r < 5; ++r)
        if (const auto t = run_job(c, watchdog, std::chrono::milliseconds(2000))) overhead = std::min(overhead, *t);
    const double overhead_ns = overhead * 1e9 / g_job.iterations;

    const u32 repeats = std::max(options.repeat, 1u);
    Summary leaf, other;
    for (const auto& [start, f] : analysis.functions()) {
        if (options.only && start != *options.only) continue;
        Summary& set = leaves.contains(start) ? leaf : other;
        if (!leaves.contains(start) && options.leaf_only) continue;
        ++set.attempted;
        GuestFn target = lookup_function(start);
        // Inputs: the first of a few seeds under which the function returns.
        bool usable = false;
        for (u32 attempt = 0; attempt < 8 && !usable; ++attempt) {
            Rng rng(options.seed * 104729 + start + attempt * 977);
            std::vector<u8> scratch(kScratchSize);
            for (size_t at = 0; at < scratch.size(); at += 4) {
                const u32 word =
                    rng.below(2) ? kScratch + 0x1000 + (rng.below(0x4000) & ~15u) : static_cast<u32>(rng.next());
                std::memcpy(&scratch[at], &word, 4);
            }
            std::memcpy(layout::host_address(0), pristine.data(), pristine.size());
            std::memcpy(layout::host_address(kScratch), scratch.data(), scratch.size());
            static constexpr u64 kPlain[] = {0, 1, 2, 4, 8, 16, 0xFF, 0x100, 0x1000, 0xFFFF'FFFF'FFFF'FFFFull,
                                             0xFFFF'FFFF'FFFF'FFFEull, 0x7FFF'FFFFull, 0x1234'5678ull,
                                             0xFFFF'FFFF'8000'0000ull};
            g_job = {};
            g_job.target = target;
            g_job.gp = image.gp();
            for (u64& arg : g_job.args)
                arg = rng.below(2) ? kScratch + 0x1000 + (rng.below(0x4000) & ~15u) : kPlain[rng.below(14)];
            // A whole new machine: a function that stopped leaves registers as of its last write-back, and that
            // differs between builds of the generated code.
            context_reset(c);
            for (unsigned r = 1; r < 32; ++r)
                c.gpr[r].lo = static_cast<u64>(static_cast<s64>(static_cast<s32>(rng.next())));
            for (u32& word : c.fpr) word = static_cast<u32>(rng.next());
            g_job.iterations = 1;
            usable = run_job(c, watchdog, std::chrono::milliseconds(20)).has_value();
        }
        if (!usable) continue;

        // Calibrate the iteration count to about three milliseconds a run, then keep the fastest of a few runs.
        g_job.iterations = 1;
        double first = run_job(c, watchdog, std::chrono::milliseconds(100)).value_or(-1);
        if (first < 0) continue;
        const double per_call = std::max(first, 1e-9);
        g_job.iterations = static_cast<u32>(std::clamp(0.003 / per_call, 1.0, static_cast<double>(options.iterations)));
        double best = 1e9;
        bool stable = true;
        for (u32 r = 0; r < repeats && stable; ++r) {
            const auto t = run_job(c, watchdog, std::chrono::milliseconds(2000));
            if (!t) stable = false;
            else best = std::min(best, *t);
        }
        if (!stable) continue;
        ++set.timed;
        set.times.push_back({start, std::max(0.0, best * 1e9 / g_job.iterations - overhead_ns)});
    }

    out.field("driver_overhead_ns_per_call", overhead_ns);
    out.field("iterations_at_most", options.iterations).field("repeats", repeats);
    write_summary(out, "leaf_functions", leaf, options.detail);
    if (!options.leaf_only) write_summary(out, "other_functions", other, options.detail);
    return 0;
#endif
}

u64 run_signatures(const Paths& paths, const CpuOptions& options, JsonWriter& out) {
#if !P3FES_HAVE_GUEST
    (void)paths;
    (void)options;
    (void)out;
    fail("the guest code is not built: run p3fes-tool recompile --stage all, then build again");
#else
    const EeImage image = load_executable(paths);
    const ee::Analysis analysis(image);
    cpu::Arena arena;
    arena.load_image(image);
    set_function_table(guest::kFunctionTable, guest::kFunctionTableSize);
    const std::vector<u8> pristine(layout::host_address(0), layout::host_address(0) + layout::kRamSize);
    size_t zeros = pristine.size();
    while (zeros && !pristine[zeros - 1]) --zeros;
    zeros = (zeros + 4095) & ~size_t{4095};
    // One scratch area for all functions; their arguments differ.
    Rng scratch_rng(options.seed * 104729);
    std::vector<u8> scratch(kScratchSize);
    for (size_t at = 0; at < scratch.size(); at += 4) {
        const u32 word = scratch_rng.below(2) ? kScratch + 0x1000 + (scratch_rng.below(0x4000) & ~15u)
                                              : static_cast<u32>(scratch_rng.next());
        std::memcpy(&scratch[at], &word, 4);
    }
    Context c;
    // Only for code that hangs without a loop of its own; a function it ends has no signature.
    Watchdog watchdog;
    u32 cut = 0, unsigned_count = 0;
    set_safe_point_handler([](Context&, u32 pc) { stop(StopReason::TimeLimit, pc); });
    set_stack_fault_classifier(on_this_stack);

    out.field("note", "per function: address, how it ended, a hash of the registers (when it returned) and of the "
                      "memory it changed; loop_limit: still running after back_edge_limit loop back-edges; none: ended by "
                      "the host (its stack or its time), where a hash would not repeat");
    out.field("back_edge_limit", kSignatureBackEdges);
    out.key("functions").begin_array();
    for (const auto& [start, f] : analysis.functions()) {
        Rng rng(options.seed * 104729 + start);
        std::memcpy(layout::host_address(kScratch), scratch.data(), scratch.size());
        static constexpr u64 kPlain[] = {0, 1, 2, 4, 8, 16, 0xFF, 0x100, 0x1000, 0xFFFF'FFFF'FFFF'FFFFull,
                                         0xFFFF'FFFF'FFFF'FFFEull, 0x7FFF'FFFFull, 0x1234'5678ull,
                                         0xFFFF'FFFF'8000'0000ull};
        context_reset(c);
        for (unsigned r = 1; r < 32; ++r)
            c.gpr[r].lo = static_cast<u64>(static_cast<s64>(static_cast<s32>(rng.next())));
        for (u32& word : c.fpr) word = static_cast<u32>(rng.next());
        c.budget = kSignatureBackEdges;
        g_job = {};
        g_job.target = lookup_function(start);
        g_job.gp = image.gp();
        g_job.iterations = 1;
        for (u64& arg : g_job.args)
            arg = rng.below(2) ? kScratch + 0x1000 + (rng.below(0x4000) & ~15u) : kPlain[rng.below(14)];

        std::string status = "returned";
        watchdog.arm(std::chrono::seconds(10));
        try {
            run_guest(c, driver);
        } catch (const GuestStop& stop) {
            status = stop_reason_name(stop.reason);
            if (stop.pc) status += std::format(" at 0x{:08x}", stop.pc);
            else if (stop.function) status += std::format(" in function 0x{:08x}", stop.function);
            status += std::format(" ({:#x}, {:#x})", stop.arg0, stop.arg1);
            if (stop.reason == StopReason::TimeLimit) status = stop_requested() ? "host_time_limit" : "loop_limit";
            if (stop.reason == StopReason::StackOverflow) status = "stack_overflow", _resetstkoflw();
        }
        watchdog.disarm();
        const bool repeats = status != "host_time_limit" && status != "stack_overflow";
        cut += status == "loop_limit", unsigned_count += !repeats;
        // A function that stopped leaves the registers as of its last write-back, which is not the same in every
        // build of the code, so only its memory counts.
        const u64 registers = status == "returned" ? hash_registers(c) : 0;
        const u64 memory = hash_and_restore_memory(pristine, zeros);
        out.begin_array().value(std::format("0x{:08x}", start)).value(status);
        out.value(repeats ? std::format("{:016x}", mix(registers, memory)) : "none").end_array();
    }
    out.end_array();
    set_safe_point_handler(nullptr);
    set_stack_fault_classifier(nullptr);
    out.field("ended_by_the_loop_limit", cut).field("without_a_signature", unsigned_count);
    return 0;
#endif
}

}  // namespace p3fes
