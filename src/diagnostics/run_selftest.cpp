// run --selftest threads: the kernel, the scheduler, the context switch, the interrupt delivery and the virtual
// clock, exercised by small hand-written stand-ins for generated code (each does what a translated function can
// do: make kernel calls through the runtime's syscall hook, loop through back-edge safe points, fault, stop).
// Nothing here decodes guest instructions.

#include <chrono>
#include <functional>
#include <print>

#include "cpu/arena.h"
#include "cpu/guest.h"
#include "diagnostics/run.h"
#include "system/guest_memory.h"
#include "system/kernel.h"
#include "system/natives.h"
#include "system/watchdog.h"

using namespace p3fes::cpu;
using namespace p3fes::system;

namespace p3fes {

namespace {

// ---- the harness ----

std::vector<int>* g_trace = nullptr;
u32 g_next_block = 0;
u32 g_flag = 0;

void note(int value) { g_trace->push_back(value); }

// The diagnostic build (`recompile --safe-points blocks`) puts the safe point's slow path at the start of every
// basic block. A stand-in marks its block starts with bp(); in block mode each one takes the slow path, as the
// generated statement does (cpu/runtime.h safe_point).
bool g_blocks = false;
void bp(Context& c, u32 pc) {
    if (g_blocks) safe_point(c, pc);
}

// A kernel call the way translated code makes it: the number in $v1, the arguments in $a0 and on, through the
// runtime's hook (a stub's `syscall`).
u32 ksys(Context& c, s32 number, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0, u64 t0 = 0) {
    c.gpr[3].lo = static_cast<u64>(static_cast<s64>(number));
    c.gpr[4].lo = a0;
    c.gpr[5].lo = a1;
    c.gpr[6].lo = a2;
    c.gpr[7].lo = a3;
    c.gpr[8].lo = t0;
    syscall(c, 0x0020'8000u + static_cast<u32>(number + 300));
    return static_cast<u32>(c.gpr[2].lo);
}

enum Call : s32 {
    CreateThread = 32,
    StartThread = 34,
    ExitThread = 35,
    ChangePriority = 41,
    Rotate = 43,
    GetThreadId = 47,
    Refer = 48,
    Sleep = 50,
    Wakeup = 51,
    iWakeup = -52,
    CreateSema = 64,
    Signal = 66,
    Wait = 68,
    Poll = 69,
    KExit = 4,
    AddIntc = 16,
    EnableIntc = 20,
    SetVSyncFlag = 115,
    DisableIntc = 21,
};

constexpr u32 kParamArea = 0x0030'0000; // guest memory the harness builds kernel structures in
constexpr u32 kStackArea = 0x0040'0000;

u32 create_thread(Context& c, u32 entry, u32 priority, u32 stack_size = 0x1'0000) {
    const u32 block = g_next_block++;
    const u32 p = kParamArea + block * 0x40;
    wr32(p + 4, entry);
    wr32(p + 8, kStackArea + block * 0x10'0000);
    wr32(p + 12, stack_size);
    wr32(p + 16, 0x007D'2CF0);
    wr32(p + 20, priority);
    wr32(p + 32, 0x1000 + block); // the option field holds a name pointer in the SDK's threads
    return ksys(c, CreateThread, p);
}

u32 create_sema(Context& c, s32 init, s32 max) {
    const u32 p = kParamArea + 0x8000 + (g_next_block++) * 0x20;
    wr32(p + 0, 0);
    wr32(p + 4, static_cast<u32>(max));
    wr32(p + 8, static_cast<u32>(init));
    return ksys(c, CreateSema, p);
}

// The addresses the stand-ins have in the call table (a handler or a thread is started by address).
constexpr u32 kMain = 0x0020'0000, kThreadA = 0x0020'0100, kThreadB = 0x0020'0200, kHandler = 0x0020'0400,
              kHandler2 = 0x0020'0500;

struct Scenario {
    std::vector<FunctionEntry> table;
    KernelOptions options;
    double real_seconds = 0; // a watchdog on the host clock (0: none)
    GuestFn main = nullptr;
    // Results the harness reads after the run.
    std::vector<int> trace;
    RunResult result;
    std::chrono::duration<double> host_time{};
    bool watchdog_fired = false;
};

void run_scenario(Scenario& s) {
    std::ranges::sort(s.table, [](const FunctionEntry& a, const FunctionEntry& b) { return a.address < b.address; });
    set_function_table(s.table.data(), s.table.size());
    g_trace = &s.trace;
    g_next_block = 0;
    g_flag = 0;
    const auto started = std::chrono::steady_clock::now();
    {
        Kernel kernel(s.options);
        Watchdog watchdog(s.real_seconds);
        s.result = kernel.run(s.main);
        watchdog.finish();
        s.watchdog_fired = watchdog.fired();
    }
    s.host_time = std::chrono::steady_clock::now() - started;
    set_function_table(nullptr, 0);
    g_trace = nullptr;
}

bool stopped_with(const Scenario& s, StopReason reason) { return s.result.stop && s.result.stop->reason == reason; }

std::string describe(const Scenario& s) {
    std::string text;
    for (const int v : s.trace) text += std::format("{} ", v);
    if (s.result.stop) text += "| " + std::string(stop_reason_name(s.result.stop->reason));
    if (s.result.stop && s.result.stop->text[0]) text += std::format(" ({})", s.result.stop->text);
    if (s.result.stop) text += std::format(" thread {}", s.result.stop->thread);
    return text;
}

// ---- thread and semaphore scheduling ----

void thread_traces_id(Context& c) { // trace the thread's own id; the last of three wakes main
    const u32 id = ksys(c, GetThreadId);
    note(static_cast<int>(id));
    if (id == 3) ksys(c, Wakeup, 1);
}

void main_priority(Context& c) {
    // Priority 0 is the highest: main outranks the threads it starts, so they queue until it sleeps. T2 and T3 are
    // priority 5 (first in, first out), T4 is priority 3 and runs first.
    const u32 a = create_thread(c, kThreadA, 5);
    const u32 b = create_thread(c, kThreadA, 5);
    const u32 d = create_thread(c, kThreadA, 3);
    ksys(c, StartThread, a);
    ksys(c, StartThread, b);
    ksys(c, StartThread, d);
    note(100);
    ksys(c, Sleep);
    note(99);
    ksys(c, KExit, 0);
}

void main_preemption(Context& c) {
    ksys(c, ChangePriority, 0, 5);
    const u32 t = create_thread(c, kThreadA, 3);
    ksys(c, StartThread, t); // outranks main: it runs at once
    note(2);
    ksys(c, Wakeup, t);
    note(4);
    ksys(c, KExit, 0);
}
void thread_sleeps_then_runs(Context& c) {
    note(1);
    ksys(c, Sleep);
    note(3);
}

void main_rotate(Context& c) {
    ksys(c, ChangePriority, 0, 5);
    const u32 a = create_thread(c, kThreadA, 5);
    const u32 b = create_thread(c, kThreadB, 5);
    ksys(c, StartThread, a);
    ksys(c, StartThread, b);
    note(1); // equal priority: no preemption, no time slice
    ksys(c, Rotate, 5);
    note(4);
    ksys(c, KExit, 0);
}
// K-WAKEUP: a wakeup of the running thread does nothing and fails, by its id or as thread 0 of the interrupt form.
void main_wakes_itself(Context& c) {
    const u32 out = kParamArea + 0x9100;
    note(static_cast<int>(ksys(c, Wakeup, 1)));
    note(static_cast<int>(ksys(c, iWakeup, 1)));
    note(static_cast<int>(ksys(c, iWakeup, 0)));
    ksys(c, Refer, 0, out);
    note(static_cast<int>(rd32(out + 0x2C))); // no wakeup is pending
    ksys(c, KExit, 0);
}
void thread_notes_2(Context&) { note(2); }
void thread_notes_3(Context&) { note(3); }

u32 g_sema = 0;
void main_semaphore(Context& c) {
    ksys(c, ChangePriority, 0, 10);
    g_sema = create_sema(c, 0, 10);
    for (int i = 0; i < 3; ++i) {
        const u32 t = create_thread(c, kThreadA, 4);
        ksys(c, StartThread, t); // outranks main, waits at once
    }
    note(static_cast<int>(ksys(c, Poll, g_sema))); // -1: nothing to take
    for (int i = 0; i < 3; ++i) ksys(c, Signal, g_sema);
    ksys(c, Signal, g_sema);
    note(static_cast<int>(ksys(c, Poll, g_sema)) == static_cast<int>(g_sema) ? 77 : -77);
    ksys(c, KExit, 0);
}
void thread_waits_sema(Context& c) {
    ksys(c, Wait, g_sema);
    note(static_cast<int>(ksys(c, GetThreadId)));
}

// ---- faults and stops on a second guest thread ----

void main_starts_one(Context& c) {
    const u32 t = create_thread(c, kThreadA, 5);
    ksys(c, StartThread, t);
    ksys(c, Sleep); // the thread runs now
    note(99);       // never reached: the thread's stop ends the run
}
void thread_hardware_load(Context& c) { c.gpr[2].lo = lw(0x1000'F000u, 0x0020'0140u); }
void thread_break(Context&) { brk(0x0020'0150u, 7); }

// An odd frame size keeps the compiler from turning the recursion into a loop.
__attribute__((noinline)) u64 deep(Context& c, u32 depth) {
    volatile u8 pad[192];
    pad[0] = static_cast<u8>(depth);
    if (depth == 0) return pad[0];
    return deep(c, depth - 1) + pad[0] % 3;
}
__attribute__((noinline)) u64 deep_then_stop(Context& c, u32 depth) {
    volatile u8 pad[192];
    pad[0] = static_cast<u8>(depth);
    if (depth == 0) brk(0x0020'0250u, 8);
    return deep_then_stop(c, depth - 1) + pad[0] % 3;
}
volatile u32 g_recursion_limit = 0xFFFF'FFFFu; // never reached: the stack runs out first
__attribute__((noinline)) u64 forever(Context& c, u32 depth) {
    volatile u8 pad[192];
    pad[0] = static_cast<u8>(depth);
    if (depth == g_recursion_limit) return pad[0];
    return forever(c, depth + 1) + pad[0] % 3;
}
void thread_recurses(Context& c) {
    const u64 sum = deep(c, 20'000);
    note(static_cast<int>(sum % 1000) + 1);
    ksys(c, Wakeup, 1);
}
void thread_deep_stop(Context& c) { deep_then_stop(c, 3'000); }
void thread_overflows(Context& c) { forever(c, 0); }

void main_starts_big_thread(Context& c) {
    const u32 t = create_thread(c, kThreadA, 5, 0x10'0000);
    ksys(c, StartThread, t);
    ksys(c, Sleep);
    note(98);
    ksys(c, KExit, 0);
}
// LoadExecPS2 ends the run with a named reason that carries the file name; Exit carries the status.
void main_load_exec(Context& c) {
    const u32 name = kParamArea + 0xA000;
    const char path[] = "cdrom0:\\SLES_000.00;1";
    for (size_t i = 0; i < sizeof path; ++i) guest_write<u8>(name + static_cast<u32>(i), static_cast<u8>(path[i]));
    ksys(c, 6, name, 0, 0);
}
void main_exits_with_status(Context& c) { ksys(c, KExit, 3); }

void main_starts_returning_thread(Context& c) {
    ksys(c, ChangePriority, 0, 10);
    const u32 t = create_thread(c, kThreadA, 5);
    ksys(c, StartThread, t); // outranks main and returns at once
    note(98);
    ksys(c, KExit, 0);
}
void main_starts_small_thread(Context& c) {
    const u32 t = create_thread(c, kThreadA, 5, 0x1'0000);
    ksys(c, StartThread, t);
    ksys(c, Sleep);
}

// ---- interrupts ----

constexpr u32 kVblankStart = 2;

void handler_wakes(Context& c) {
    note(10);
    ksys(c, iWakeup, g_flag); // g_flag holds the id of the thread that waits
}
void thread_waits_for_handler(Context& c) {
    ksys(c, Sleep);
    note(20);
    g_flag = 1000; // main's loop ends
}
void main_busy_waits(Context& c) {
    ksys(c, ChangePriority, 0, 8);
    const u32 t = create_thread(c, kThreadA, 2);
    g_flag = t;
    ksys(c, StartThread, t); // outranks main and sleeps at once
    ksys(c, AddIntc, kVblankStart, kHandler, 0, 0, 0);
    ksys(c, EnableIntc, kVblankStart);
    // Registers the interrupted thread keeps (the handler runs on a context of its own).
    c.gpr[16].lo = 0x1111'2222'3333'4444ull;
    c.gpr[23].lo = 0x5555'6666'7777'8888ull;
    c.fpr[3] = 0x4040'0000;
    // Back-edge safe points: the loop spins until the thread that the handler woke clears the flag.
    while (g_flag != 1000) {
        bp(c, 0x0020'0054u);
        poll_loop(c, 0x0020'0050u);
    }
    note(30);
    note(c.gpr[16].lo == 0x1111'2222'3333'4444ull && c.gpr[23].lo == 0x5555'6666'7777'8888ull && c.fpr[3] == 0x4040'0000
             ? 1
             : -1);
    ksys(c, KExit, 0);
}

void main_sleeps_through_vblanks(Context& c) {
    ksys(c, AddIntc, kVblankStart, kHandler2, 0, 0, 0);
    ksys(c, EnableIntc, kVblankStart);
    ksys(c, Sleep); // every thread waits: the clock jumps to the third vertical blank, whose handler wakes main
    note(40);
    ksys(c, KExit, 0);
}
void handler_counts_to_three(Context& c) {
    note(11);
    if (g_flag++ == 2) ksys(c, iWakeup, 1);
}

// K-INTC-CHAIN: a handler that returns a negative value ends the chain for that interrupt. The gate, queued first like the
// game's 0x0019d320, returns -1 at every other VBLANK, so the counting handler after it runs at every second one.
u32 g_gate = 0;
void handler_gate(Context& c) {
    note(21);
    c.gpr[2].lo = (g_gate++ & 1) == 0 ? ~0ull : 0;
}
void main_gated_vblanks(Context& c) {
    g_gate = 0;
    ksys(c, AddIntc, kVblankStart, kHandler2, 0, 0, 0);
    ksys(c, AddIntc, kVblankStart, kHandler, 0, 0, 0); // next 0: queued before the counter
    ksys(c, EnableIntc, kVblankStart);
    ksys(c, Sleep);
    note(40);
    ksys(c, KExit, 0);
}

// A DMAC handler that is raised while the thread has interrupts disabled waits for EI; the safe point after EI
// delivers it. COP0 Count follows the back-edges exactly.
u32 g_count_delta = 0;
void handler_dmac(Context& c) {
    note(50 + static_cast<int>(c.gpr[4].lo)); // the channel
    g_flag = 1;
}
void main_dmac_and_count(Context& c) {
    constexpr u32 kChannel = 9;
    ksys(c, 18, kChannel, kHandler, 0, 0, 0); // AddDmacHandler
    ksys(c, 22, kChannel);                    // _EnableDmac
    const u32 before = mfc0(c, cop0reg::Count);
    for (int i = 0; i < 1000; ++i) {
        bp(c, 0x0020'0064u);
        poll_loop(c, 0x0020'0060u);
    }
    g_count_delta = mfc0(c, cop0reg::Count) - before;
    di(c);
    running_kernel()->raise_dmac(kChannel);
    for (int i = 0; i < 40'000; ++i) { // many slow paths, none may deliver
        bp(c, 0x0020'0074u);
        poll_loop(c, 0x0020'0070u);
    }
    note(1);
    ei(c);
    for (int i = 0; i < 40'000 && !g_flag; ++i) {
        bp(c, 0x0020'0084u);
        poll_loop(c, 0x0020'0080u);
    }
    note(2);
    ksys(c, KExit, 0);
}

// The kernel's own VSYNC handler stores 1 and the GS status at the next vertical blank, with the field parity. The
// pointers serve that blank only, and the status needs both (K-VSYNC).
void main_vsync_flag(Context& c) {
    const u32 flag = kParamArea + 0x9000, csr = kParamArea + 0x9008;
    const auto wait_a_field = [&] {
        const u64 fields = running_kernel()->display().fields;
        while (running_kernel()->display().fields == fields) {
            bp(c, 0x0020'0094u);
            poll_loop(c, 0x0020'0090u);
        }
    };
    for (int field = 0; field < 3; ++field) {
        wr32(flag, 0);
        ksys(c, SetVSyncFlag, flag, csr);
        while (rd32(flag) == 0) {
            bp(c, 0x0020'0094u);
            poll_loop(c, 0x0020'0090u);
        }
        note(static_cast<int>(((rd64(csr) >> 13) & 1) * 10 + ((rd64(csr) >> 3) & 1)));
    }
    wr32(flag, 0);
    wr64(csr, 0);
    wait_a_field(); // nothing is registered any more
    note(rd32(flag) == 0 && rd64(csr) == 0 ? 2 : -2);
    ksys(c, SetVSyncFlag, 0, csr);
    wait_a_field();
    note(rd64(csr) == 0 ? 3 : -3);
    ksys(c, SetVSyncFlag, flag, 0);
    wait_a_field();
    note(rd32(flag) == 1 && rd64(csr) == 0 ? 4 : -4);
    ksys(c, KExit, 0);
}

// K-FIELD and K-TIMER-COUNT: a field is 262.5 lines, so timer 0 on HBLANK counts 525 of them in two fields.
std::array<u32, 3> g_blank_time{}, g_blank_lines{};
void handler_reads_lines(Context& c) {
    if (g_flag < 3) {
        g_blank_time[g_flag] = mfc0(c, cop0reg::Count);
        g_blank_lines[g_flag] = timer_load(c, 0x0020'0500u, 0x1000'0000u);
    }
    if (g_flag++ == 2) ksys(c, iWakeup, 1);
    c.gpr[2].lo = 0;
}
void main_counts_lines(Context& c) {
    timer_store(c, 0x0020'00C0u, 0x1000'0000u, 0);
    timer_store(c, 0x0020'00C4u, 0x1000'0010u, 0x83); // HBLANK, count enable: the game's own mode
    ksys(c, AddIntc, kVblankStart, kHandler2, 0, 0, 0);
    ksys(c, EnableIntc, kVblankStart);
    ksys(c, Sleep);
    ksys(c, KExit, 0);
}

// K-TIMER-SEED: the first store to timer 0's COUNT adds the boot time, later stores and other timers do not.
void main_boot_ticks(Context& c) {
    constexpr u32 kPc = 0x0020'00D0u, kCount0 = 0x1000'0000u, kCount1 = 0x1000'0800u;
    timer_store(c, kPc, kCount1, 0);
    note(static_cast<int>(timer_load(c, kPc, kCount1)));
    timer_store(c, kPc, kCount0, 0);
    note(static_cast<int>(timer_load(c, kPc, kCount0)));
    timer_store(c, kPc, kCount0, 0);
    note(static_cast<int>(timer_load(c, kPc, kCount0)));
    ksys(c, KExit, 0);
}

// A kernel call that waits, made from an interrupt handler, is a stop (the real kernel would not survive it).
void handler_sleeps(Context& c) { ksys(c, Sleep); }
void main_handler_waits(Context& c) {
    ksys(c, AddIntc, kVblankStart, kHandler, 0, 0, 0);
    ksys(c, EnableIntc, kVblankStart);
    for (int i = 0; i < 1'000'000; ++i) poll_loop(c, 0x0020'00A0u);
}

// A thread that never waits and never leaves its loop: only the host-clock watchdog can end the run.
void main_spins(Context& c) {
    for (;;) poll_loop(c, 0x0020'00B0u);
}
void handler_nothing(Context& c) { c.gpr[2].lo = 0; }

// A VBLANK handler that is enabled can in principle wake something (the clock keeps jumping from VBLANK to VBLANK),
// so a thread that waits for ever is a time limit, not a deadlock.
void main_idles_for_ever(Context& c) {
    ksys(c, AddIntc, kVblankStart, kHandler, 0, 0, 0);
    ksys(c, EnableIntc, kVblankStart);
    const u32 s = create_sema(c, 0, 1);
    ksys(c, Wait, s);
}

void main_hangs(Context& c) {
    ksys(c, AddIntc, kVblankStart, kHandler, 0, 0, 0);
    ksys(c, EnableIntc, kVblankStart);
    const u32 s = create_sema(c, 0, 1);
    ksys(c, Wait, s); // nothing ever signals it
}

// Every thread waits, no alarm or event is pending, nothing is in flight and no enabled interrupt has a handler (a
// handler that is registered but not enabled does not count; neither does a VBLANK nobody handles): Deadlock.
void main_deadlocks(Context& c) {
    ksys(c, AddIntc, kVblankStart, kHandler, 0, 0, 0); // registered, never enabled
    const u32 s = create_sema(c, 0, 1);
    ksys(c, Wait, s);
}

// The same wait, with an alarm that will signal the semaphore (SetAlarm: 1 ms in bus clocks): not a deadlock.
void alarm_signals_sema(Context& c) {
    if (c.gpr[5].lo == 147'456) {
        c.gpr[2].lo = 1; // the SDK rounds this repeat interval up to 14,745 bus clocks
        return;
    }
    note(c.gpr[5].lo == 162'201 && c.gpr[6].lo >= 162'201 ? 3 : -3);
    const u64 sema = c.gpr[7].lo; // handler(id, delay, elapsed, argument)
    ksys(c, -67, sema);           // iSignalSema(argument)
    c.gpr[2].lo = 0;              // the alarm is over
}
void main_alarm_wakes(Context& c) {
    Kernel& k = *running_kernel();
    std::array<s32, 64> ids{};
    bool pool_ok = true;
    for (size_t i = 0; i < ids.size(); ++i) {
        ids[i] = k.set_alarm(UINT64_MAX, kHandler, 0, 0);
        pool_ok &= (static_cast<u32>(ids[i]) >> 8) == (0x0096D3C0u >> 4) + i;
    }
    pool_ok &= k.set_alarm(1, kHandler, 0, 0) < 0;
    for (const s32 id : ids) pool_ok &= k.release_alarm(id);
    for (int i = 0; i < 300; ++i) {
        const s32 id = k.set_alarm(UINT64_MAX, kHandler, 0, 0);
        pool_ok &= k.release_alarm(id);
    }
    note(pool_ok ? 4 : -4);
    const u32 s = create_sema(c, 0, 1);
    c.gpr[4].lo = 147'456; // one millisecond of bus clocks
    c.gpr[5].lo = kHandler;
    c.gpr[6].lo = s;
    c.gpr[28].lo = 0x007D'2CF0;
    natives::alarm_set(c);
    note(c.gpr[2].lo != 0 && (c.gpr[2].lo & 0x8000'0000u) == 0 ? 1 : -1);
    ksys(c, Wait, s);
    note(2);
    ksys(c, KExit, 0);
}
// A thread blocked in an I/O the services have in flight is not deadlocked either.
void main_io_pending(Context& c) {
    running_kernel()->io_in_flight = 1;
    const u32 s = create_sema(c, 0, 1);
    ksys(c, Wait, s);
}

} // namespace

int thread_selftest(JsonWriter& out) {
    bool all = true;
    out.begin_object().key("checks").begin_array();
    const auto check = [&](std::string_view name, bool ok, const std::string& detail = {}) {
        out.begin_object().field("check", name).field("ok", ok);
        if (!detail.empty()) out.field("detail", detail);
        out.end_object();
        std::println(stderr, "{} {}{}{}", ok ? "ok    " : "FAILED", name, ok || detail.empty() ? "" : ": ",
                     ok ? "" : detail);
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
    const auto exited = [](const Scenario& s) {
        return s.result.stop && s.result.stop->reason == StopReason::Exit && s.result.stop->arg0 == 0;
    };
    const auto base = [](GuestFn main) {
        Scenario s;
        s.main = main;
        s.table = {{kMain, main}};
        s.options.time_limit_cycles = 20 * kEeHz; // a scenario that waits for ever ends as a TimeLimit stop
        return s;
    };

    {
        Scenario s = base(main_priority);
        s.table.push_back({kThreadA, thread_traces_id});
        run_scenario(s);
        // Threads 2 and 3 have priority 5 and queue in the order they started; thread 4 has priority 3 and runs
        // first. Main (priority 0) sleeps; the first thread to find itself id 3 wakes it.
        check("threads run by priority, first in first out within one priority",
              exited(s) && s.trace == std::vector<int>{100, 4, 2, 3, 99}, describe(s));
    }
    {
        Scenario s = base(main_preemption);
        s.table.push_back({kThreadA, thread_sleeps_then_runs});
        run_scenario(s);
        check("a thread runs until it waits, and a higher-priority thread that wakes preempts at once",
              exited(s) && s.trace == std::vector<int>{1, 2, 3, 4}, describe(s));
    }
    {
        Scenario s = base(main_rotate);
        s.table.push_back({kThreadA, thread_notes_2});
        s.table.push_back({kThreadB, thread_notes_3});
        run_scenario(s);
        check("equal priorities do not time-slice; RotateThreadReadyQueue hands the processor on",
              exited(s) && s.trace == std::vector<int>{1, 2, 3, 4}, describe(s));
    }
    {
        Scenario s = base(main_wakes_itself);
        run_scenario(s);
        check("a wakeup of the running thread fails and leaves nothing pending",
              exited(s) && s.trace == std::vector<int>{-1, -1, -1, 0}, describe(s));
    }
    {
        Scenario s = base(main_semaphore);
        s.table.push_back({kThreadA, thread_waits_sema});
        run_scenario(s);
        // Poll of an empty semaphore fails (-1); the three waiters (threads 2, 3, 4) are released in the order
        // they waited; the fourth signal is left for the final poll.
        check("semaphore waiters wake first in first out and PollSema takes what is left",
              exited(s) && s.trace == std::vector<int>{-1, 2, 3, 4, 77}, describe(s));
    }
    {
        Scenario s = base(main_starts_one);
        s.table.push_back({kThreadA, thread_hardware_load});
        run_scenario(s);
        check("a hardware access on a second thread ends the run with HardwareReached naming register and thread",
              stopped_with(s, StopReason::HardwareReached) && s.result.stop->arg0 == 0x1000'F000 &&
                  std::string_view(s.result.stop->text) == "I_STAT" && s.result.stop->thread == 2 &&
                  s.result.stop->where == StopWhere::Thread && s.trace.empty(),
              describe(s));
    }
    {
        Scenario s = base(main_starts_one);
        s.table.push_back({kThreadA, thread_break});
        run_scenario(s);
        check("a stop on a second thread ends the run cleanly with its reason and thread",
              stopped_with(s, StopReason::Break) && s.result.stop->arg0 == 7 && s.result.stop->thread == 2 &&
                  s.result.threads.size() == 2,
              describe(s));
    }
    {
        Scenario s = base(main_starts_big_thread);
        s.table.push_back({kThreadA, thread_recurses});
        run_scenario(s);
        check("a guest thread can recurse 20,000 frames deep on its own host stack",
              exited(s) && s.trace.size() == 2 && s.trace[0] > 0 && s.trace[1] == 98, describe(s));
    }
    {
        Scenario s = base(main_starts_big_thread);
        s.table.push_back({kThreadA, thread_deep_stop});
        run_scenario(s);
        check("a stop raised 3,000 frames deep on a guest stack unwinds to the trampoline and ends the run",
              stopped_with(s, StopReason::Break) && s.result.stop->arg0 == 8 && s.result.stop->thread == 2,
              describe(s));
    }
    {
        Scenario s = base(main_starts_small_thread);
        s.table.push_back({kThreadA, thread_overflows});
        run_scenario(s);
        check("a runaway recursion on a guest thread is a StackOverflow stop, not a crash",
              stopped_with(s, StopReason::StackOverflow) && s.result.stop->thread == 2, describe(s));
    }
    {
        Scenario a = base(main_busy_waits);
        a.table.push_back({kThreadA, thread_waits_for_handler});
        a.table.push_back({kHandler, handler_wakes});
        run_scenario(a);
        Scenario b = base(main_busy_waits);
        b.table.push_back({kThreadA, thread_waits_for_handler});
        b.table.push_back({kHandler, handler_wakes});
        run_scenario(b);
        // The first vertical blank starts 240 of 262.5 lines into the first field: 4,498,391 cycles, reached by
        // counting back-edges alone.
        const u64 first = a.result.cycles;
        check("a busy-wait loop lets the virtual clock reach VBLANK; the handler wakes a higher-priority thread, which "
              "runs when the handler returns, and the interrupted thread's registers are as it left them",
              exited(a) && a.trace == std::vector<int>{10, 20, 30, 1} && first > 4'400'000 && first < 4'700'000 &&
                  a.result.vblanks >= 1 && a.result.interrupts_delivered >= 1,
              describe(a) + std::format(" cycles {}", first));
        check("the same run twice gives the same virtual time and trace (deterministic)",
              b.result.cycles == a.result.cycles && b.trace == a.trace && b.result.vblanks == a.result.vblanks,
              std::format("{} vs {} cycles", a.result.cycles, b.result.cycles));
    }
    {
        Scenario s = base(main_sleeps_through_vblanks);
        s.table.push_back({kHandler2, handler_counts_to_three});
        run_scenario(s);
        // Three vertical blanks of 16.68 ms each are 50 ms of virtual time; the clock jumps there.
        check("when every thread waits the clock jumps to the next event: three VBLANKs wake the sleeper without "
              "spending host time",
              exited(s) && s.trace == std::vector<int>{11, 11, 11, 40} && s.result.vblanks == 3 &&
                  s.result.cycles > 14'000'000ull && s.result.cycles < 15'000'000ull && s.host_time.count() < 1.0,
              describe(s) + std::format(" cycles {} host {:.3f}s", s.result.cycles, s.host_time.count()));
    }
    {
        Scenario s = base(main_gated_vblanks);
        s.table.push_back({kHandler, handler_gate});
        s.table.push_back({kHandler2, handler_counts_to_three});
        run_scenario(s);
        check("a handler that returns -1 ends the chain (K-INTC-CHAIN): a gate queued first lets the handler after it run "
              "at every second VBLANK",
              exited(s) && s.trace == std::vector<int>{21, 21, 11, 21, 21, 11, 21, 21, 11, 40} && s.result.vblanks == 6 &&
                  s.result.handler_chains_stopped == 3,
              describe(s) + std::format(" vblanks {} stopped {}", s.result.vblanks, s.result.handler_chains_stopped));
    }
    {
        Scenario s = base(main_dmac_and_count);
        s.table.push_back({kHandler, handler_dmac});
        run_scenario(s);
        check("a DMAC handler raised while interrupts are disabled runs after EI, with the channel in a0; "
              "COP0 Count advances 16 cycles per back-edge",
              exited(s) && s.trace == std::vector<int>{1, 59, 2} && g_count_delta == 16'000,
              describe(s) + std::format(" count delta {}", g_count_delta));
    }
    {
        Scenario s = base(main_vsync_flag);
        run_scenario(s);
        // CSR as stored: FIELD (bit 13) alternates from one vertical blank to the next, VSINT (bit 3) is set.
        check("SetVSyncFlag: the default VSYNC handler stores the flag and the GS status with an alternating field, "
              "once for each call, and the status only when both destinations are given",
              exited(s) && s.trace == std::vector<int>{1, 11, 1, 2, 3, 4}, describe(s));
    }
    {
        Scenario s = base(main_counts_lines);
        s.table.push_back({kHandler2, handler_reads_lines});
        run_scenario(s);
        // 240 lines of 24,600,576 / 5 / 262.5 cycles; then 262 or 263 lines a field, 525 in two.
        check("a field is 262.5 lines: the first blank comes after 240 of them, and timer 0 counts 525 HBLANKs in two "
              "fields",
              exited(s) && g_blank_time[0] == 4'498'391 && g_blank_time[2] - g_blank_time[0] == 9'840'230 &&
                  g_blank_lines[2] - g_blank_lines[0] == 525,
              describe(s) + std::format(" cycles {} {} {} lines {} {} {}", g_blank_time[0], g_blank_time[1],
                                        g_blank_time[2], g_blank_lines[0], g_blank_lines[1], g_blank_lines[2]));
    }
    {
        Scenario s = base(main_boot_ticks);
        s.options.timer_boot_ticks = 0x1234;
        run_scenario(s);
        Scenario plain = base(main_boot_ticks);
        run_scenario(plain);
        check("play's boot time is added once, to the first count timer 0 is given; without it timers start at "
              "zero",
              exited(s) && s.trace == std::vector<int>{0, 0x1234, 0} && exited(plain) &&
                  plain.trace == std::vector<int>{0, 0, 0},
              describe(s) + " / " + describe(plain));
    }
    // The diagnostic mode (recompile --safe-points blocks): the slow path at every basic block. The interrupt
    // scenarios give the same results when each stand-in block start takes it, and the clock still counts only
    // back-edges (COP0 Count 16 cycles per back-edge).
    {
        g_blocks = true;
        Scenario a = base(main_busy_waits);
        a.table.push_back({kThreadA, thread_waits_for_handler});
        a.table.push_back({kHandler, handler_wakes});
        run_scenario(a);
        Scenario d = base(main_dmac_and_count);
        d.table.push_back({kHandler, handler_dmac});
        run_scenario(d);
        Scenario v = base(main_vsync_flag);
        run_scenario(v);
        g_blocks = false;
        check("with the safe point's slow path at every basic block the interrupt scenarios give the same results: "
              "a handler that wakes a higher-priority thread, a DMAC handler held back by DI, Count and the VSYNC flag",
              exited(a) && a.trace == std::vector<int>{10, 20, 30, 1} && exited(d) &&
                  d.trace == std::vector<int>{1, 59, 2} && g_count_delta == 16'000 && exited(v) &&
                  v.trace == std::vector<int>{1, 11, 1, 2, 3, 4},
              describe(a) + " / " + describe(d) + " / " + describe(v) + std::format(" count delta {}", g_count_delta));
    }
    {
        Scenario s = base(main_handler_waits);
        s.table.push_back({kHandler, handler_sleeps});
        run_scenario(s);
        check("a kernel call that waits, made from an interrupt handler, is a KernelError stop naming the thread",
              stopped_with(s, StopReason::KernelError) && s.result.stop->where == StopWhere::InterruptHandler &&
                  s.result.stop->thread == 1,
              describe(s));
    }
    {
        Scenario s = base(main_hangs);
        s.table.push_back({kHandler, handler_nothing});
        s.options.time_limit_cycles = 10 * 5'000'000ull;
        run_scenario(s);
        const ThreadSnapshot* main_thread = s.result.threads.empty() ? nullptr : &s.result.threads[0];
        check("a wait that an enabled interrupt handler could end is not a deadlock: the run ends with TimeLimit and "
              "a dump of every thread (state, wait object, priority, address)",
              stopped_with(s, StopReason::TimeLimit) && main_thread && main_thread->state == "WAIT" &&
                  main_thread->wait == "semaphore" && main_thread->wait_id == 1 && main_thread->priority == 0 &&
                  main_thread->pc != 0,
              describe(s));
    }
    {
        Scenario s = base(main_deadlocks);
        s.table.push_back({kHandler, handler_nothing});
        run_scenario(s);
        const ThreadSnapshot* main_thread = s.result.threads.empty() ? nullptr : &s.result.threads[0];
        check("every thread waiting with no alarm, event, I/O or enabled interrupt handler is a Deadlock stop with the "
              "thread dump, at once (not at the time limit)",
              stopped_with(s, StopReason::Deadlock) && main_thread && main_thread->state == "WAIT" &&
                  main_thread->wait == "semaphore" && main_thread->wait_id == 1 && s.result.cycles < 5'000'000ull,
              describe(s) + std::format(" cycles {}", s.result.cycles));
    }
    {
        Scenario s = base(main_alarm_wakes);
        s.table.push_back({kHandler, alarm_signals_sema});
        run_scenario(s);
        // One millisecond of bus clocks is 294,912 EE cycles; the clock jumps to the alarm, whose handler signals
        // the semaphore main waits on.
        check("the 64-node alarm pool supports repeated releases and the SDK minimum repeat interval",
              exited(s) && s.trace == std::vector<int>{4, 1, 3, 2} && s.result.alarms_fired == 2 &&
                  s.result.cycles >= 324'402ull && s.result.cycles < 330'000ull,
              describe(s) + std::format(" cycles {}", s.result.cycles));
    }
    {
        Scenario s = base(main_io_pending);
        s.options.time_limit_cycles = 3 * 4'920'115ull;
        run_scenario(s);
        check("I/O in flight is not a deadlock either: the run goes on to the time limit",
              stopped_with(s, StopReason::TimeLimit), describe(s));
    }
    {
        Scenario a = base(main_load_exec);
        run_scenario(a);
        Scenario b = base(main_exits_with_status);
        run_scenario(b);
        check("LoadExecPS2 and Exit end the run with their own reasons, the file name and the status",
              stopped_with(a, StopReason::LoadExecPS2) &&
                  std::string_view(a.result.stop->text) == "cdrom0:\\SLES_000.00;1" &&
                  stopped_with(b, StopReason::Exit) && b.result.stop->arg0 == 3,
              describe(a) + " / " + describe(b));
    }
    {
        Scenario s = base(main_spins);
        s.options.time_limit_cycles = 0;
        s.real_seconds = 0.2;
        run_scenario(s);
        check("the host-clock watchdog ends a loop that never leaves the thread, with the thread dump",
              s.watchdog_fired && stopped_with(s, StopReason::TimeLimit) && s.result.threads.size() == 1 &&
                  s.result.threads[0].pc == 0x0020'00B0u && s.host_time.count() < 5.0,
              describe(s) + std::format(" host {:.2f} s", s.host_time.count()));
    }
    {
        Scenario s = base(main_idles_for_ever);
        s.table.push_back({kHandler, handler_nothing});
        s.options.time_limit_cycles = 0;
        s.real_seconds = 0.2;
        run_scenario(s);
        check("the host-clock watchdog ends a run where every thread waits for ever (the clock only jumps)",
              s.watchdog_fired && stopped_with(s, StopReason::TimeLimit) && s.result.threads.size() == 1 &&
                  s.result.threads[0].state == "WAIT" && s.host_time.count() < 5.0,
              describe(s) + std::format(" host {:.2f} s", s.host_time.count()));
    }
    {
        Scenario s = base(main_starts_returning_thread);
        s.table.push_back({kThreadA, thread_notes_2});
        run_scenario(s);
        check("a thread that returns exits (DORMANT) and the others carry on",
              exited(s) && s.trace == std::vector<int>{2, 98} && s.result.threads.size() == 2 &&
                  s.result.threads[1].state == "DORMANT",
              describe(s));
    }
    out.end_array().field("ok", all).end_object();
    return all ? 0 : 1;
}

} // namespace p3fes
