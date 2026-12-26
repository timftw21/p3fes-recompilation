#pragma once
// The EE kernel, native (DESIGN.txt section 3). The EE has one core and its kernel schedules strictly by
// priority; guest threads are user-mode contexts with a host stack each (system/fiber.h), switched on one host
// thread (the EE thread). Everything here runs on that thread.
//
// Scheduling (knowledge/kernel_semantics.md has the rules and their sources): 128 priorities, 0 the highest; the
// highest-priority ready thread runs until it blocks, sleeps, exits, rotates the ready queue or a higher-priority
// thread becomes ready; threads of one priority queue first in, first out; no time slicing. Reschedules happen
// at kernel calls (the non-interrupt forms) and where an interrupt handler returns. Interrupts are delivered at
// safe points while the running thread has them enabled, to handlers that run on a context and a stack of their
// own; the interrupted thread's context is exactly as it was when the handler returns.
//
// Time is virtual and deterministic: the clock advances by what the guest does (a loop back-edge is
// kCyclesPerBackEdge cycles, a kernel call costs a fixed amount) and jumps to the next event when every thread
// waits. The display raises VBLANK start and end 59.94 times a second on that clock.

#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "cpu/context.h"
#include "cpu/runtime.h"
#include "cpu/stop.h"
#include "system/fiber.h"
#include "system/pacer.h"

namespace p3fes::mods { struct Patches; }

namespace p3fes::system {

inline constexpr u32 kMaxThreads = 256;
inline constexpr u32 kMaxSemaphores = 256;
inline constexpr u32 kPriorityCount = 128;
inline constexpr u64 kEeHz = 294'912'000;
inline constexpr u64 kBusHz = 147'456'000;
// A kernel call costs this many cycles (deterministic and arbitrary: the real cost varies).
inline constexpr u64 kKernelCallCycles = 200;
// The most back-edges one slice may count before the safe point's slow path runs (about half a millisecond).
inline constexpr s32 kMaxQuantum = 8192;
// A slice while an interrupt waits for the thread to enable them: the slow path looks again soon.
inline constexpr s32 kBlockedInterruptQuantum = 32;
// Where handlers' stacks are (kernel memory below the executable) and what a returning thread or handler
// returns to.
inline constexpr u32 kInterruptStackTop = 0x0008'0000;
inline constexpr u32 kReturnToKernel = 0xDEAD'0000;

// INTC interrupt causes (ps2tek, EE INTC).
namespace intc {
inline constexpr u32 Gs = 0, Sbus = 1, VblankStart = 2, VblankEnd = 3, Vif0 = 4, Vif1 = 5, Vu0 = 6, Vu1 = 7, Ipu = 8,
                     Timer0 = 9, Timer1 = 10, Timer2 = 11, Timer3 = 12, Sfifo = 13, Vu0Watchdog = 14, Count = 15;
}

enum class ThreadState : u8 { Free, Dormant, Ready, Waiting, Suspended, WaitingSuspended };
enum class WaitKind : u8 { None, Sleep, Sema, Event }; // Event: a native service's completion (system/services.h)

struct KernelOptions {
    u32 ram_size = 0x0200'0000;                       // what GetMemorySize returns
    u32 gp = 0;                                       // the program's global pointer, until SetupThread says
    std::string boot_path = "cdrom0:\\SLUS_216.21;1"; // argv[0]
    size_t main_host_stack = 64u << 20;
    u64 time_limit_cycles = 0; // a virtual time limit (0: none)
    // The system configuration the console would report (DESIGN.txt section 3): English, 4:3.
    u32 language = 1;    // 0 Japanese, 1 English, 2 French, 3 Spanish, 4 German, 5 Italian, ...
    u32 screen_type = 0; // 0 4:3, 1 full screen, 2 16:9
    u32 timezone_offset_minutes = 0;
    // Date and time notation (Config2Param, unused by this executable): 0 year/month/day, 1 month/day/year,
    // 2 day/month/year.
    u32 date_format = 0;
    bool clock_24h = true, daylight_saving = false;
    // Play: called on the EE thread at each VBLANK start, before the interrupt is raised (system/pacer.h). Null for
    // headless and benchmark runs, whose clock is exactly the virtual one.
    VblankHook* vblank_hook = nullptr;
    const mods::Patches* data_patches = nullptr;
    // The EE timers whose overflow interrupt is delivered (bit n: timer n; knowledge/kernel_semantics.md K-TIMER-OVF).
    // The game's own timer 0 counts overflows in software (the handler at 0x00196fe0 adds 0x10000 to a 64-bit
    // variable), so only timer 0 is allowed. Zero stops the run (HardwareReached) at any mode that enables one, as
    // DESIGN.txt section 2 words it for the timers in general.
    u32 timer_overflow_interrupts = 0x1;
    // Timer 0 counts from this many ticks after its first COUNT store: the time the console's IOP takes to boot, which
    // seeds the game's random numbers (K-TIMER-SEED). Zero in headless and benchmark runs, so that they repeat.
    u32 timer_boot_ticks = 0;
};

struct Thread {
    u32 id = 0;
    ThreadState state = ThreadState::Free;
    u32 entry = 0, stack = 0, stack_size = 0, gp = 0, attr = 0, option = 0;
    u32 initial_priority = 0, priority = 0;
    u32 argument = 0;
    cpu::GuestFn entry_function = nullptr; // set for a thread that is not started through the function table
    WaitKind wait = WaitKind::None;
    u32 wait_id = 0;
    u32 wakeups = 0;
    s32 wait_result = 0; // what the blocked call returns when the thread runs again
    bool delete_pending = false;
    bool ever_started = false;
    u16 ready_next = 0xFFFF, ready_prev = 0xFFFF, wait_next = 0xFFFF;
    bool in_ready_queue = false;
    u32 last_pc = 0; // where the thread last entered the kernel or a safe point
    u32 heap_start = 0, heap_end = 0;
    size_t host_stack_bytes = 0; // 0: sized from the guest stack
    std::unique_ptr<cpu::Context> context;
    Fiber fiber;
};

struct Semaphore {
    bool used = false;
    s32 count = 0, max_count = 0, init_count = 0;
    u32 attr = 0, option = 0;
    u16 wait_head = 0xFFFF, wait_tail = 0xFFFF;
    u32 waiting = 0;
};

struct InterruptHandler {
    s32 id = 0;
    u32 function = 0;
    u32 argument = 0;
};

// What a native service asks the clock to do at a time.
enum class EventKind : u8 { None, VblankStart, VblankEnd, Alarm, Native };
using NativeEventFn = void (*)(u64 a, u64 b);

struct Event {
    u64 time = 0;
    EventKind kind = EventKind::None;
    u64 a = 0, b = 0;
    NativeEventFn function = nullptr;
};

// The virtual display (DESIGN.txt section 3): SetGsCrt's mode and the vertical blanking it drives.
struct DisplayState {
    bool configured = false;
    s32 interlace = 1, mode = 2, frame = 1; // as SetGsCrt got them
    u64 fields = 0;                         // vertical blanks so far
    u32 field_parity = 0;                   // CSR.FIELD as of the last VBLANK start
};

// The SDK's alarm service (libkernl's SetAlarm on EE timer 2), bound natively onto the virtual clock.
struct Alarm {
    bool used = false, active = false;
    u32 id = 0, handler = 0, argument = 0, gp = 0;
    u64 start = 0, delay_ticks = 0;
    u64 sequence = 0;
    u64 due() const {
        return delay_ticks > (UINT64_MAX - start) / 2 ? UINT64_MAX : start + delay_ticks * 2;
    }
};

// One EE timer (T0-T3), as the guest clock shows it (system/timers.cpp). The counter is a view of the clock: while
// counting, total ticks = ticks(CLKS, now) + offset, and the counter is the low 16 bits.
struct TimerState {
    u32 mode = 0;              // MODE bits 0-9 as written (CLKS, CUE, OVFE ...); EQUF and OVFF are separate
    u32 comp = 0, hold = 0;    // recorded writes
    s64 offset = 0;            // counting: total = ticks + offset
    s64 frozen = 0;            // not counting: total
    s64 seen_epoch = 0;        // total >> 16 as of the last look: a larger one means an overflow happened
    bool overflow_flag = false;  // MODE bit 11 (OVFF)
    u32 generation = 0;        // invalidates a pending overflow event when the timer is reprogrammed
    u64 loads = 0, stores = 0, overflow_interrupts = 0;
};

struct ThreadSnapshot {
    u32 id = 0;
    std::string state;
    u32 priority = 0, initial_priority = 0, entry = 0, stack = 0, stack_size = 0;
    std::string wait;
    u32 wait_id = 0, wakeups = 0, pc = 0;
    bool current = false;
};

struct HandlerSnapshot {
    std::string kind; // "intc" or "dmac"
    u32 cause = 0;
    s32 id = 0;
    u32 function = 0;
    bool enabled = false;
};

struct RunResult {
    std::optional<cpu::GuestStop> stop;
    std::optional<cpu::Context> context; // the context of the thread (or handler) that stopped
    u64 cycles = 0;
    u64 vblanks = 0, interrupts_delivered = 0, interrupts_unhandled = 0, handler_chains_stopped = 0, kernel_calls = 0, thread_switches = 0,
        slow_safe_points = 0, events_run = 0, alarms_fired = 0;
    std::vector<ThreadSnapshot> threads;
    std::vector<HandlerSnapshot> handlers;
    std::vector<std::pair<std::string, u64>> kernel_call_counts; // by name, in call-number order
    DisplayState display;
    u32 intc_mask = 0, dmac_mask = 0;
    u64 gs_imr = 0;
    u32 osd_config = 0;
    u32 tlb_entries_set = 0;
    std::array<TimerState, 4> timers;
    u64 deadlock_checks = 0;
};

class Kernel {
public:
    explicit Kernel(const KernelOptions& options);
    ~Kernel();
    Kernel(const Kernel&) = delete;
    Kernel& operator=(const Kernel&) = delete;

    // Runs `main_function` as the main thread (id 1, priority 0) until a stop ends the run: the stop is always set
    // in the result (an exit is a stop with reason Exit).
    RunResult run(cpu::GuestFn main_function);

    // ---- for bindings ----
    const KernelOptions& options() const { return options_; }
    // Virtual time in EE cycles, including what the running context has counted so far.
    u64 now() const;
    Thread* current() { return current_; }
    u32 current_thread_id() const { return current_ ? current_->id : 0; }
    bool in_handler() const { return in_handler_; }
    DisplayState& display() { return display_; }
    // Raise an interrupt: it is delivered at a safe point where the running thread has interrupts enabled.
    void raise_intc(u32 cause);
    void raise_dmac(u32 channel);
    // Calls function(a, b) when the clock reaches `time`: from the scheduler, a kernel call or a slow safe point, also
    // one inside an interrupt handler, so the function must not call guest code or wait.
    void schedule_native(u64 time, NativeEventFn function, u64 a, u64 b);
    void cancel_native(NativeEventFn function, u64 a);
    // The alarm service (natives.cpp binds libkernl's timer module at its public functions). Alarm times are bus
    // clocks (147.456 MHz, two EE cycles each), whatever clock source the timer service was started with.
    s32 set_alarm(u64 bus_clocks, u32 handler, u32 argument, u32 gp);
    bool release_alarm(s32 id);
    static constexpr u32 kCyclesPerBusClock = 2;
    u32 timer_source = 0; // InitTimer's clock source (0 bus clock, 1 a sixteenth, 2 a 256th, 3 HBLANK)
    bool timer_started = false;
    // I/O the native services have in flight (a disc read, a card operation): the run is not deadlocked while any is.
    u32 io_in_flight = 0;

    // EE timers (system/timers.cpp).
    u32 timer_read(u32 address, u32 pc);
    void timer_write(u32 address, u32 value, u32 pc);
    std::array<TimerState, 4> timers;
    // Wake and signal from native code the way the interrupt-context calls do (no immediate reschedule).
    s32 i_wakeup_thread(u32 id);
    s32 i_signal_sema(u32 id);
    // Stops the run from native code: the stop unwinds to the thread's trampoline like one from guest code.
    [[noreturn]] void kernel_error(u32 pc, std::string_view what);

    // ---- the system calls (kernel_calls.cpp) ----
    using CallFn = void (*)(Kernel&, cpu::Context&, u32 pc);
    struct CallEntry {
        s32 number;
        const char* name;
        CallFn function;
    };
    static const CallEntry* find_call(s32 number);
    static std::span<const CallEntry> all_calls();

    // Interrupt state and the registers the kernel owns.
    u32 intc_mask = 0, intc_stat = 0;
    u32 dmac_mask = 0, dmac_pending = 0;
    u64 gs_imr = 0xFF00;
    u32 osd_config = 0;
    u32 osd_config2 = 0; // notation words: nothing in the executable reads them
    u32 vsync_flag_pointer = 0, vsync_csr_pointer = 0;
    u32 main_gp = 0;
    u32 heap_end_global = 0; // SetupHeap's result: the heap belongs to the program, not to the thread that set it up (K-HEAP)
    u32 tlb_entries_set = 0;
    u32 entry_address = 0; // the executable's entry point, for the main thread's report
    std::array<std::vector<InterruptHandler>, intc::Count> intc_handlers;
    std::array<std::vector<InterruptHandler>, 16> dmac_handlers;
    s32 next_handler_id = 1;
    std::vector<InterruptHandler> handler_snapshot;

    // Scheduler state used by the call implementations.
    std::array<Thread, kMaxThreads> threads;
    std::array<Semaphore, kMaxSemaphores> semaphores;
    Thread* thread_by_id(s32 id) {
        return id >= 1 && id <= static_cast<s32>(kMaxThreads) &&
                       threads[static_cast<size_t>(id - 1)].state != ThreadState::Free
                   ? &threads[static_cast<size_t>(id - 1)]
                   : nullptr;
    }
    Semaphore* semaphore_by_id(s32 id) {
        return id >= 1 && id <= static_cast<s32>(kMaxSemaphores) && semaphores[static_cast<size_t>(id - 1)].used
                   ? &semaphores[static_cast<size_t>(id - 1)]
                   : nullptr;
    }
    s32 create_thread(u32 entry, u32 stack, u32 stack_size, u32 gp, u32 priority, u32 attr, u32 option,
                      cpu::GuestFn function = nullptr);
    bool start_thread(Thread& t, u32 argument);
    void release_thread(Thread& t);     // a deleted thread: its stack and context are freed
    void exit_current(bool and_delete); // never returns to the caller's thread
    void make_ready(Thread& t);         // append to its priority's queue
    void remove_ready(Thread& t);
    void rotate_queue(u32 priority);
    void block_current(WaitKind kind, u32 id);  // the current thread waits; returns when it runs again
    void release_waiter(Thread& t, s32 result); // WAIT -> READY (WAITSUSPEND -> SUSPEND)
    void wait_queue_push(Semaphore& s, Thread& t);
    bool wait_queue_remove(Semaphore& s, Thread& t);
    Thread* wait_queue_pop(Semaphore& s);
    void request_reschedule() { want_reschedule_ = true; }
    bool want_reschedule() const { return want_reschedule_; }
    bool handler_context() const { return in_handler_; }

    // The report's data.
    std::vector<ThreadSnapshot> snapshot_threads() const;

private:
    friend struct KernelTestAccess;
    static void thread_entry(void* thread);
    static void on_safe_point(cpu::Context& c, u32 pc);
    static bool on_syscall(cpu::Context& c, s32 number, u32 pc);
    static u32 on_count(cpu::Context& c);

    void scheduler_loop();
    Thread* best_ready();
    void switch_to(Thread& t);
    void yield_to_scheduler();
    void reschedule_if_needed();
    void free_deleted_threads();
    void finish_with_stop(const cpu::GuestStop& stop, const cpu::Context* context);

    // Time and events.
    void sync_time(cpu::Context& c);
    void refill_budget(cpu::Context& c);
    void run_due_events();
    bool advance_to_next_event();
    void schedule_event(const Event& e);
    void schedule_vblank();
    void fire(const Event& e);
    void check_stop_conditions(u32 pc);
    // Nothing can ever run again: every thread waits or is dormant, no alarm or native event is pending, no I/O is
    // in flight and no enabled interrupt cause has a handler.
    bool deadlocked() const;
    void timer_sync(TimerState& t, u64 at);
    void timer_reschedule(size_t index);
    static void timer_overflow_event(u64 index, u64 generation);
    static u32 on_timer_load(cpu::Context& c, u32 pc, u32 address);
    static void on_timer_store(cpu::Context& c, u32 pc, u32 address, u32 value);
    // After a kernel call or a safe point: interrupts, then a reschedule if one is due.
    void finish_entry(cpu::Context& c, u32 pc);

    // Interrupts.
    bool interrupts_pending() const;
    void deliver_interrupts(u32 pc);
    // Runs a guest handler on the handler context and returns its result (v0).
    u64 call_handler(u32 function, u32 gp, u32 a0, u64 a1, u64 a2, u32 a3, u32 t0, u32 cause, u32 pc);
    void fire_alarm(size_t index, u32 pc);
    u32 alarm_generation_ = 0;

    KernelOptions options_;
    Fiber scheduler_;
    Thread* current_ = nullptr;
    std::atomic<cpu::Context*> running_context_{nullptr};
    cpu::Context handler_context_;
    bool in_handler_ = false;
    bool want_reschedule_ = false;
    bool in_scheduler_ = false;
    std::optional<cpu::GuestStop> stop_;
    std::optional<cpu::Context> stop_context_;
    cpu::GuestFn main_function_ = nullptr;

    u64 now_ = 0;
    s32 quantum_ = kMaxQuantum;
    u64 event_sequence_ = 0;
    static constexpr size_t kMaxEvents = 256;
    std::vector<Event> events_; // descending deadlines, earliest event at the back
    DisplayState display_;
    static constexpr u32 kAlarmNodeBase = 0x0096'D3C0;
    static constexpr size_t kAlarmCount = 64;
    std::array<Alarm, kAlarmCount> alarms_{};
    std::array<size_t, kAlarmCount> free_alarms_{};
    size_t free_alarm_count_ = kAlarmCount;
    std::vector<size_t> pending_alarms_;

    // Ready queues: heads and tails per priority, and which are not empty.
    std::array<u16, kPriorityCount> ready_head_{}, ready_tail_{};
    std::array<u64, 2> ready_mask_{};

    // Counters for the report.
    u64 vblanks_ = 0, delivered_ = 0, unhandled_ = 0, chains_stopped_ = 0, calls_ = 0, switches_ = 0, slow_ = 0, events_run_ = 0,
        alarms_fired_ = 0;
    std::array<u64, 600> call_counts_{};
};

// The kernel of the run in progress, or null.
Kernel* running_kernel();

// The CSR value the default VSYNC handler stores (SetVSyncFlag): FIELD and VSINT, as the console would show them.
u64 vsync_csr_value(const DisplayState& display);

} // namespace p3fes::system
