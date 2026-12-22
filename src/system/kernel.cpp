#include "system/kernel.h"

#include <algorithm>
#include <bit>
#include <cstring>

#include "cpu/fault.h"
#include "cpu/layout.h"
#include "cpu/vu0.h"
#include "diagnostics/perf_zones.h"
#include "mods/patches.h"
#include "recompiler/ps2_tables.h"
#include "system/console_clock.h"
#include "system/guest_memory.h"

namespace p3fes::system {

namespace {

Kernel* g_kernel = nullptr;

// One interlaced field is 262.5 lines at 9370 bus clocks, which the console's NTSC timing makes 59.94 fields a second
// (60000 / 1001): 294,912,000 * 1001 / 60000 = 24,600,576 / 5 EE cycles. The vertical blank starts after the
// 240th line of the field and ends where the next field begins (ps2tek: NTSC VBOFF 240).
constexpr u64 kFieldCyclesNumerator = 24'600'576;
constexpr u64 kFieldCyclesDenominator = 5;
constexpr u64 kFieldHalfLines = 525, kActiveHalfLines = 480;

u64 vblank_start_time(u64 field) {
    const unsigned __int128 half_lines = static_cast<unsigned __int128>(field) * kFieldHalfLines + kActiveHalfLines;
    return static_cast<u64>(half_lines * kFieldCyclesNumerator / (kFieldCyclesDenominator * kFieldHalfLines));
}
u64 vblank_end_time(u64 field) {
    return static_cast<u64>(static_cast<unsigned __int128>(field + 1) * kFieldCyclesNumerator /
                            kFieldCyclesDenominator);
}

} // namespace

Kernel* running_kernel() { return g_kernel; }

u64 vsync_csr_value(const DisplayState& display) {
    // CSR (ps2tek, GS privileged registers): VSINT is bit 3 and FIELD bit 13. UNVERIFIED (K-VSYNC-CSR).
    return (static_cast<u64>(display.field_parity) << 13) | (1u << 3);
}

Kernel::Kernel(const KernelOptions& options) : options_(options) {
    ready_head_.fill(0xFFFF);
    ready_tail_.fill(0xFFFF);
    for (u32 i = 0; i < kMaxThreads; ++i) threads[i].id = i + 1;
    for (size_t i = 0; i < kAlarmCount; ++i) free_alarms_[i] = kAlarmCount - 1 - i;
    pending_alarms_.reserve(kAlarmCount);
    for (auto& chain : intc_handlers) chain.reserve(4);
    for (auto& chain : dmac_handlers) chain.reserve(4);
    main_gp = options.gp;
    // ConfigParam as PS2SDK defines it (K-OSD-LAYOUT): spdif bit 0, screen type
    // bits 1-2, video output bit 3, Japanese-language bit 4, PS1 driver bits 5-12, version bits 13-15, language
    // bits 16-20, time zone offset bits 21-31.
    const u32 language = options.language <= 7 ? options.language : 1; // primary word supports Japanese through Portuguese
    osd_config = ((options.screen_type & 3u) << 1) | ((language != 0) << 4) | (2u << 13) | (language << 16) |
                 ((options.timezone_offset_minutes & 0x7FFu) << 21);
    osd_config2 = osd_config2_word(options.clock_24h, options.date_format, options.daylight_saving) |
                  (2u << 16) | ((options.language & 0xFFu) << 24);
    cpu::context_reset(handler_context_);
}

Kernel::~Kernel() {
    if (g_kernel == this) {
        cpu::set_syscall_handler(nullptr);
        cpu::set_safe_point_handler(nullptr);
        cpu::set_count_handler(nullptr);
        cpu::set_timer_handlers(nullptr, nullptr);
        cpu::set_execution_point({});
        g_kernel = nullptr;
        cpu::clear_stop_request();
    }
}

// ---------------------------------------------------------------------------------------------------------
// Ready queues
// ---------------------------------------------------------------------------------------------------------

void Kernel::make_ready(Thread& t) {
    const u16 index = static_cast<u16>(t.id - 1);
    const u32 p = t.priority;
    t.state = ThreadState::Ready;
    t.in_ready_queue = true;
    t.ready_next = 0xFFFF;
    t.ready_prev = ready_tail_[p];
    if (ready_tail_[p] != 0xFFFF)
        threads[ready_tail_[p]].ready_next = index;
    else
        ready_head_[p] = index;
    ready_tail_[p] = index;
    ready_mask_[p >> 6] |= u64{1} << (p & 63);
}

void Kernel::remove_ready(Thread& t) {
    if (!t.in_ready_queue) return;
    const u32 p = t.priority;
    if (t.ready_prev != 0xFFFF)
        threads[t.ready_prev].ready_next = t.ready_next;
    else
        ready_head_[p] = t.ready_next;
    if (t.ready_next != 0xFFFF)
        threads[t.ready_next].ready_prev = t.ready_prev;
    else
        ready_tail_[p] = t.ready_prev;
    if (ready_head_[p] == 0xFFFF) ready_mask_[p >> 6] &= ~(u64{1} << (p & 63));
    t.in_ready_queue = false;
    t.ready_next = t.ready_prev = 0xFFFF;
}

void Kernel::rotate_queue(u32 priority) {
    const u16 head = ready_head_[priority];
    if (head == 0xFFFF || head == ready_tail_[priority]) return;
    Thread& t = threads[head];
    remove_ready(t);
    make_ready(t);
}

Thread* Kernel::best_ready() {
    for (u32 word = 0; word < 2; ++word)
        if (ready_mask_[word]) {
            const u32 p = word * 64 + static_cast<u32>(std::countr_zero(ready_mask_[word]));
            return &threads[ready_head_[p]];
        }
    return nullptr;
}

// ---------------------------------------------------------------------------------------------------------
// Threads
// ---------------------------------------------------------------------------------------------------------

s32 Kernel::create_thread(u32 entry, u32 stack, u32 stack_size, u32 gp, u32 priority, u32 attr, u32 option,
                          cpu::GuestFn function) {
    if (priority >= kPriorityCount) return -1;
    for (Thread& t : threads) {
        if (t.state != ThreadState::Free) continue;
        const u32 id = t.id;
        t = Thread{};
        t.id = id;
        t.state = ThreadState::Dormant;
        t.entry = entry;
        t.stack = stack;
        t.stack_size = stack_size;
        t.gp = gp;
        t.attr = attr;
        t.option = option;
        t.initial_priority = t.priority = priority;
        t.entry_function = function;
        t.context = std::make_unique<cpu::Context>();
        cpu::context_reset(*t.context);
        t.context->thread_id = id;
        return static_cast<s32>(id);
    }
    return -1;
}

bool Kernel::start_thread(Thread& t, u32 argument) {
    if (t.state != ThreadState::Dormant) return false;
    // A host stack as big as the guest stack's frames can need: guest frames are small and generated frames are
    // not, so eight times the guest stack, between 1 and 32 MiB.
    size_t host = t.host_stack_bytes ? t.host_stack_bytes
                                     : std::clamp<size_t>(size_t{t.stack_size} * 8, size_t{1} << 20, size_t{32} << 20);
    if (!fiber_prepare(t.fiber, host, &Kernel::thread_entry, &t))
        kernel_error(t.last_pc, "no memory for a thread's host stack");
    cpu::Context& c = *t.context;
    cpu::context_reset(c);
    c.thread_id = t.id;
    c.gpr[4].lo = argument;
    c.gpr[28].lo = t.gp;
    c.gpr[29].lo = (t.stack + t.stack_size) & ~15u;
    c.gpr[31].lo = kReturnToKernel;
    t.argument = argument;
    t.wakeups = 0;
    t.wait = WaitKind::None;
    t.wait_id = 0;
    t.wait_result = 0;
    t.priority = t.initial_priority;
    make_ready(t);
    return true;
}

void Kernel::thread_entry(void* p) {
    Thread& t = *static_cast<Thread*>(p);
    Kernel& k = *g_kernel;
    perf::zone_set(perf::Zone::Guest); // a thread's first instruction is guest code
    cpu::GuestFn fn = t.entry_function ? t.entry_function : cpu::lookup_function(t.entry);
    std::optional<cpu::GuestStop> stop;
    if (!fn) {
        stop.emplace(cpu::StopReason::UnknownIndirectTarget, t.entry, t.entry, 0, "the thread's entry function");
    } else {
        stop = cpu::run_guest_catching(*t.context, fn);
    }
    if (stop) {
        k.finish_with_stop(*stop, t.context.get());
    } else {
        // The thread function returned: ExitThread, as the kernel's return stub would do.
        k.exit_current(false);
    }
    // Never resumed: a finished or stopped thread's stack is abandoned (or restarted from its first frame).
    for (;;) {
        k.yield_to_scheduler();
        k.finish_with_stop(cpu::GuestStop(cpu::StopReason::KernelError, 0, 0, 0, "an ended thread was resumed"),
                           nullptr);
    }
}

void Kernel::exit_current(bool and_delete) {
    Thread& t = *current_;
    remove_ready(t);
    t.state = ThreadState::Dormant;
    t.wait = WaitKind::None;
    t.wakeups = 0;
    t.delete_pending = and_delete;
    yield_to_scheduler();
    // Resumed only after a restart, which builds a new frame: this line never runs.
    kernel_error(t.last_pc, "an ended thread was resumed");
}

void Kernel::release_thread(Thread& t) {
    remove_ready(t);
    t.fiber.stack.release();
    t.fiber = Fiber{};
    t.context.reset();
    const u32 id = t.id;
    t = Thread{};
    t.id = id;
}

void Kernel::free_deleted_threads() {
    for (Thread& t : threads)
        if (t.state == ThreadState::Dormant && t.delete_pending && &t != current_) release_thread(t);
}

void Kernel::block_current(WaitKind kind, u32 id) {
    if (in_handler_ || !current_ || running_context_.load() != current_->context.get())
        kernel_error(current_ ? current_->last_pc : 0, "a kernel call that waits was made from an interrupt handler");
    Thread& t = *current_;
    t.wait = kind;
    t.wait_id = id;
    // A thread suspended by the SuspendThread that does not reschedule goes on running until it waits.
    t.state = t.state == ThreadState::Suspended ? ThreadState::WaitingSuspended : ThreadState::Waiting;
    remove_ready(t);
    yield_to_scheduler();
}

void Kernel::release_waiter(Thread& t, s32 result) {
    t.wait_result = result;
    t.wait = WaitKind::None;
    t.wait_id = 0;
    if (t.state == ThreadState::Waiting)
        make_ready(t);
    else if (t.state == ThreadState::WaitingSuspended)
        t.state = ThreadState::Suspended;
}

void Kernel::wait_queue_push(Semaphore& s, Thread& t) {
    const u16 index = static_cast<u16>(t.id - 1);
    t.wait_next = 0xFFFF;
    if (s.wait_tail != 0xFFFF)
        threads[s.wait_tail].wait_next = index;
    else
        s.wait_head = index;
    s.wait_tail = index;
    ++s.waiting;
}

bool Kernel::wait_queue_remove(Semaphore& s, Thread& t) {
    const u16 index = static_cast<u16>(t.id - 1);
    u16 previous = 0xFFFF;
    for (u16 at = s.wait_head; at != 0xFFFF; previous = at, at = threads[at].wait_next) {
        if (at != index) continue;
        if (previous != 0xFFFF)
            threads[previous].wait_next = t.wait_next;
        else
            s.wait_head = t.wait_next;
        if (s.wait_tail == index) s.wait_tail = previous;
        t.wait_next = 0xFFFF;
        --s.waiting;
        return true;
    }
    return false;
}

Thread* Kernel::wait_queue_pop(Semaphore& s) {
    if (s.wait_head == 0xFFFF) return nullptr;
    Thread& t = threads[s.wait_head];
    s.wait_head = t.wait_next;
    if (s.wait_head == 0xFFFF) s.wait_tail = 0xFFFF;
    t.wait_next = 0xFFFF;
    --s.waiting;
    return &t;
}

s32 Kernel::i_wakeup_thread(u32 id) {
    Thread* t = thread_by_id(static_cast<s32>(id == 0 && current_ ? current_->id : id));
    if (!t || t->state == ThreadState::Dormant) return -1;
    if (t == current_ && t->state == ThreadState::Ready) return -1; // RUN: no effect (K-WAKEUP)
    if (t->wait == WaitKind::Sleep && (t->state == ThreadState::Waiting || t->state == ThreadState::WaitingSuspended))
        release_waiter(*t, 0);
    else
        ++t->wakeups;
    request_reschedule();
    return static_cast<s32>(t->id);
}

s32 Kernel::i_signal_sema(u32 id) {
    Semaphore* s = semaphore_by_id(static_cast<s32>(id));
    if (!s) return -1;
    if (Thread* waiter = wait_queue_pop(*s)) {
        release_waiter(*waiter, static_cast<s32>(id));
        request_reschedule();
        return static_cast<s32>(id);
    }
    if (s->count >= s->max_count) return -1;
    ++s->count;
    return static_cast<s32>(id);
}

void Kernel::kernel_error(u32 pc, std::string_view what) {
    cpu::GuestStop s(cpu::StopReason::KernelError, pc, 0, 0, what);
    throw s;
}

// ---------------------------------------------------------------------------------------------------------
// Switching
// ---------------------------------------------------------------------------------------------------------

void Kernel::switch_to(Thread& t) {
    current_ = &t;
    t.ever_started = true;
    cpu::set_execution_point({t.id, cpu::StopWhere::Thread, t.entry});
    refill_budget(*t.context);
    running_context_.store(t.context.get());
    ++switches_;
    // The thread runs guest code unless it is inside a kernel scope of its own, whose end restores the zone it entered
    // from. A scope that began while the zones were off does nothing, so the zone has to be set here and not left to
    // whatever the thread that ran before it was doing.
    perf::zone_set(perf::Zone::Guest);
    fiber_switch(scheduler_, t.fiber);
    perf::zone_set(perf::Zone::Kernel); // the scheduler is running again
    sync_time(*t.context);
    running_context_.store(nullptr);
    current_ = nullptr;
    cpu::set_execution_point({0, cpu::StopWhere::Scheduler, 0});
}

void Kernel::yield_to_scheduler() {
    Thread& t = *current_;
    fiber_switch(t.fiber, scheduler_);
}

void Kernel::reschedule_if_needed() {
    if (in_handler_ || !current_) return;
    if (best_ready() != current_) yield_to_scheduler();
}

void Kernel::finish_with_stop(const cpu::GuestStop& s, const cpu::Context* context) {
    if (stop_) return; // the first stop is the one that matters
    stop_ = s;
    if (context) stop_context_ = *context;
}

void Kernel::scheduler_loop() {
    in_scheduler_ = true;
    cpu::set_execution_point({0, cpu::StopWhere::Scheduler, 0});
    for (;;) {
        if (stop_) return;
        free_deleted_threads();
        check_stop_conditions(0);
        run_due_events();
        Thread* next = best_ready();
        if (interrupts_pending() && (!next || cpu::interrupts_enabled(*next->context))) {
            deliver_interrupts(0);
            continue; // a handler may have readied a higher-priority thread
        }
        if (!next) {
            if (deadlocked() || !advance_to_next_event()) {
                cpu::GuestStop s(cpu::StopReason::Deadlock, 0, 0, 0, {});
                throw s;
            }
            continue;
        }
        // This selection also satisfies requests made by events or handlers while idle.
        want_reschedule_ = false;
        switch_to(*next);
    }
}

RunResult Kernel::run(cpu::GuestFn main_function) {
    g_kernel = this;
    cpu::vu0::reset_control();
    main_function_ = main_function;
    cpu::set_syscall_handler(&Kernel::on_syscall);
    cpu::set_safe_point_handler(&Kernel::on_safe_point);
    cpu::set_count_handler(&Kernel::on_count);
    cpu::set_timer_handlers(&Kernel::on_timer_load, &Kernel::on_timer_store);
    fiber_adopt_current(scheduler_);
    cpu::context_reset(handler_context_);

    schedule_vblank();
    const u32 stack_size = 0x1'0000;
    const s32 id =
        create_thread(entry_address, options_.ram_size - stack_size, stack_size, options_.gp, 0, 0, 0, main_function);
    Thread& main_thread = *thread_by_id(id);
    main_thread.host_stack_bytes = options_.main_host_stack;
    start_thread(main_thread, 0);

    try {
        scheduler_loop();
    } catch (const cpu::GuestStop& s) {
        finish_with_stop(s, nullptr);
    }

    RunResult r;
    r.stop = stop_;
    r.context = stop_context_;
    r.cycles = now_;
    r.vblanks = vblanks_;
    r.interrupts_delivered = delivered_;
    r.interrupts_unhandled = unhandled_;
    r.handler_chains_stopped = chains_stopped_;
    r.kernel_calls = calls_;
    r.thread_switches = switches_;
    r.slow_safe_points = slow_;
    r.events_run = events_run_;
    r.alarms_fired = alarms_fired_;
    r.threads = snapshot_threads();
    for (u32 cause = 0; cause < intc::Count; ++cause)
        for (const InterruptHandler& h : intc_handlers[cause])
            r.handlers.push_back({"intc", cause, h.id, h.function, ((intc_mask >> cause) & 1u) != 0});
    for (u32 channel = 0; channel < 16; ++channel)
        for (const InterruptHandler& h : dmac_handlers[channel])
            r.handlers.push_back({"dmac", channel, h.id, h.function, ((dmac_mask >> channel) & 1u) != 0});
    for (const CallEntry& e : all_calls())
        if (const u64 n = call_counts_[static_cast<size_t>(e.number + 300)])
            r.kernel_call_counts.emplace_back(e.name, n);
    r.display = display_;
    r.intc_mask = intc_mask;
    r.dmac_mask = dmac_mask;
    r.gs_imr = gs_imr;
    r.osd_config = osd_config;
    r.tlb_entries_set = tlb_entries_set;
    r.timers = timers;
    return r;
}

std::vector<ThreadSnapshot> Kernel::snapshot_threads() const {
    std::vector<ThreadSnapshot> out;
    for (const Thread& t : threads) {
        if (t.state == ThreadState::Free) continue;
        ThreadSnapshot s;
        s.id = t.id;
        switch (t.state) {
        case ThreadState::Dormant:
            s.state = "DORMANT";
            break;
        case ThreadState::Ready:
            s.state = &t == current_ ? "RUN" : "READY";
            break;
        case ThreadState::Waiting:
            s.state = "WAIT";
            break;
        case ThreadState::Suspended:
            s.state = "SUSPEND";
            break;
        case ThreadState::WaitingSuspended:
            s.state = "WAITSUSPEND";
            break;
        case ThreadState::Free:
            break;
        }
        s.priority = t.priority;
        s.initial_priority = t.initial_priority;
        s.entry = t.entry;
        s.stack = t.stack;
        s.stack_size = t.stack_size;
        s.wait = t.wait == WaitKind::Sleep   ? "sleep"
                 : t.wait == WaitKind::Sema  ? "semaphore"
                 : t.wait == WaitKind::Event ? "event"
                                             : "";
        s.wait_id = t.wait_id;
        s.wakeups = t.wakeups;
        s.pc = t.last_pc;
        s.current = &t == current_;
        out.push_back(std::move(s));
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------------
// Time and events
// ---------------------------------------------------------------------------------------------------------

u64 Kernel::now() const {
    u64 t = now_;
    if (const cpu::Context* c = running_context_.load())
        t += static_cast<u64>(std::max<s64>(0, static_cast<s64>(quantum_) - c->budget)) * cpu::kCyclesPerBackEdge;
    return t;
}

void Kernel::sync_time(cpu::Context& c) {
    const s64 used = std::max<s64>(0, static_cast<s64>(quantum_) - c.budget);
    now_ += static_cast<u64>(used) * cpu::kCyclesPerBackEdge;
    c.budget = quantum_;
}

std::optional<size_t> Kernel::earliest_event() const {
    std::optional<size_t> best;
    for (size_t i = 0; i < events_.size(); ++i) {
        const Event& e = events_[i];
        if (e.kind == EventKind::None) continue;
        if (!best || std::pair{e.time, e.sequence} < std::pair{events_[*best].time, events_[*best].sequence}) best = i;
    }
    return best;
}

void Kernel::refill_budget(cpu::Context& c) {
    s64 q = kMaxQuantum;
    u64 horizon = UINT64_MAX;
    if (const auto e = earliest_event())
        horizon = events_[*e].time > now_ ? events_[*e].time - now_ : 0;
    if (options_.time_limit_cycles) {
        const u64 left = options_.time_limit_cycles > now_ ? options_.time_limit_cycles - now_ : 0;
        horizon = std::min(horizon, left);
    }
    if (horizon < u64{kMaxQuantum} * cpu::kCyclesPerBackEdge)
        q = std::max<u64>(1, (horizon + cpu::kCyclesPerBackEdge - 1) / cpu::kCyclesPerBackEdge);
    if (interrupts_pending()) q = std::min<s64>(q, kBlockedInterruptQuantum);
    quantum_ = static_cast<s32>(q);
    c.budget = quantum_;
}

void Kernel::schedule_event(const Event& e) {
    for (Event& slot : events_)
        if (slot.kind == EventKind::None) {
            slot = e;
            slot.sequence = event_sequence_++;
            return;
        }
    kernel_error(0, "too many pending timer events");
}

void Kernel::schedule_native(u64 time, NativeEventFn function, u64 a, u64 b) {
    Event e;
    e.time = time;
    e.kind = EventKind::Native;
    e.function = function;
    e.a = a;
    e.b = b;
    schedule_event(e);
    if (auto* c = running_context_.load()) {
        sync_time(*c);
        refill_budget(*c);
    }
}

void Kernel::cancel_native(NativeEventFn function, u64 a) {
    for (auto& e : events_)
        if (e.kind == EventKind::Native && e.function == function && e.a == a) e.kind = EventKind::None;
}

void Kernel::schedule_vblank() {
    Event start;
    start.kind = EventKind::VblankStart;
    start.a = 0;
    start.time = vblank_start_time(0);
    schedule_event(start);
    Event end;
    end.kind = EventKind::VblankEnd;
    end.a = 0;
    end.time = vblank_end_time(0);
    schedule_event(end);
}

void Kernel::fire(const Event& e) {
    ++events_run_;
    switch (e.kind) {
    case EventKind::VblankStart: {
        if (options_.data_patches) options_.data_patches->apply_data(guest_ptr(0), false);
        if (options_.vblank_hook) options_.vblank_hook->vblank(e.a + 1); // play: wait for this blank's host time
        ++vblanks_;
        display_.fields = e.a + 1;
        display_.field_parity = static_cast<u32>(e.a & 1);
        // The kernel's default VSYNC handler (SetVSyncFlag, K-VSYNC): it stores 1 in the flag, and the GS status in
        // the second variable when both are given. The pointers serve one blank: sceGsSyncV's are on its stack.
        if (vsync_flag_pointer) wr32(vsync_flag_pointer, 1);
        if (vsync_flag_pointer && vsync_csr_pointer) wr64(vsync_csr_pointer, vsync_csr_value(display_));
        vsync_flag_pointer = vsync_csr_pointer = 0;
        intc_stat |= 1u << intc::VblankStart;
        // The GS raises its own interrupt at the start of the vertical blank unless IMR's VSMSK is set.
        if (!(gs_imr & (u64{1} << 11))) intc_stat |= 1u << intc::Gs;
        Event next;
        next.kind = EventKind::VblankStart;
        next.a = e.a + 1;
        next.time = vblank_start_time(next.a);
        schedule_event(next);
        break;
    }
    case EventKind::VblankEnd: {
        intc_stat |= 1u << intc::VblankEnd;
        Event next;
        next.kind = EventKind::VblankEnd;
        next.a = e.a + 1;
        next.time = vblank_end_time(next.a);
        schedule_event(next);
        break;
    }
    case EventKind::Alarm:
        if (e.a < alarms_.size() && alarms_[e.a].used && alarms_[e.a].active && alarms_[e.a].sequence == e.b)
            pending_alarms_.push_back(static_cast<size_t>(e.a));
        break;
    case EventKind::Native:
        if (e.function) e.function(e.a, e.b);
        break;
    case EventKind::None:
        break;
    }
}

void Kernel::run_due_events() {
    for (;;) {
        const auto index = earliest_event();
        if (!index || events_[*index].time > now_) return;
        const Event e = events_[*index];
        events_[*index].kind = EventKind::None;
        fire(e);
    }
}

// The thread dump of the stop is the report's `threads` (every thread: state, priority, wait object, address).
bool Kernel::deadlocked() const {
    if (io_in_flight != 0 || !pending_alarms_.empty()) return false;
    for (const Event& e : events_)
        if (e.kind == EventKind::Alarm || e.kind == EventKind::Native) return false;
    for (u32 cause = 0; cause < intc::Count; ++cause)
        if (((intc_mask >> cause) & 1u) && !intc_handlers[cause].empty()) return false;
    for (u32 channel = 0; channel < 16; ++channel)
        if (((dmac_mask >> channel) & 1u) && !dmac_handlers[channel].empty()) return false;
    for (const Thread& t : threads) // a ready thread would have been run: only waiting and dormant ones are left
        if (t.state == ThreadState::Ready) return false;
    return true;
}

bool Kernel::advance_to_next_event() {
    const auto index = earliest_event();
    if (!index) return false;
    u64 next = events_[*index].time;
    if (options_.time_limit_cycles) next = std::min(next, options_.time_limit_cycles);
    now_ = std::max(now_, next);
    return true;
}

void Kernel::check_stop_conditions(u32 pc) {
    if (cpu::stop_requested()) {
        cpu::GuestStop s(cpu::StopReason::TimeLimit, pc, 0, 0, {});
        throw s;
    }
    if (options_.time_limit_cycles && now_ >= options_.time_limit_cycles) {
        cpu::GuestStop s(cpu::StopReason::TimeLimit, pc, 0, 0, "virtual time");
        throw s;
    }
}

u32 Kernel::on_count(cpu::Context&) { return static_cast<u32>(g_kernel->now()); }

// ---------------------------------------------------------------------------------------------------------
// Interrupts
// ---------------------------------------------------------------------------------------------------------

void Kernel::raise_intc(u32 cause) {
    if (cause < intc::Count) intc_stat |= 1u << cause;
}

void Kernel::raise_dmac(u32 channel) {
    if (channel < 16) dmac_pending |= 1u << channel;
}

bool Kernel::interrupts_pending() const {
    return (intc_stat & intc_mask) != 0 || (dmac_pending & dmac_mask) != 0 || !pending_alarms_.empty();
}

u64 Kernel::call_handler(u32 function, u32 gp, u32 a0, u64 a1, u64 a2, u32 a3, u32 t0, u32 cause, u32 pc) {
    cpu::GuestFn fn = cpu::lookup_function(function);
    if (!fn) {
        cpu::GuestStop s(cpu::StopReason::UnknownIndirectTarget, pc, function, 0, "an interrupt handler");
        throw s;
    }
    cpu::Context& hc = handler_context_;
    cpu::context_reset(hc);
    hc.gpr[4].lo = a0;
    hc.gpr[5].lo = a1;
    hc.gpr[6].lo = a2;
    hc.gpr[7].lo = a3;
    hc.gpr[8].lo = t0;
    hc.gpr[28].lo = gp;
    hc.gpr[29].lo = kInterruptStackTop - 0x10;
    hc.gpr[31].lo = kReturnToKernel;
    hc.cop0[cpu::cop0reg::Status] &= ~cpu::status_bit::EIE; // handlers run with interrupts off (UNVERIFIED K-IRQ-EIE)
    hc.thread_id = 0;

    const cpu::ExecutionPoint saved_point = cpu::execution_point();
    cpu::Context* const saved_context = running_context_.load();
    const s32 saved_quantum = quantum_;
    in_handler_ = true;
    cpu::set_execution_point({current_ ? current_->id : 0, cpu::StopWhere::InterruptHandler, cause});
    refill_budget(hc);
    running_context_.store(&hc);
    std::optional<cpu::GuestStop> failure;
    {
        perf::ZoneScope handler_zone(perf::Zone::Guest); // the guest's handler is guest code, not the kernel
        failure = cpu::run_guest_catching(hc, fn);
    }
    sync_time(hc);
    running_context_.store(saved_context);
    in_handler_ = false;
    cpu::set_execution_point(saved_point);
    quantum_ = saved_quantum;
    if (failure) {
        finish_with_stop(*failure, &hc);
        throw *failure;
    }
    return hc.gpr[2].lo;
}

void Kernel::fire_alarm(size_t index, u32 pc) {
    Alarm& a = alarms_[index];
    if (!a.used || !a.active) return;
    ++alarms_fired_;
    const u64 elapsed = (now_ - a.start) / kCyclesPerBusClock;
    const u32 id = a.id, handler = a.handler, argument = a.argument, gp = a.gp;
    const u64 delay = a.delay_ticks;
    // libkernl's alarm layer (0x0050f030 under the timer handler 0x0050e250) calls the handler as
    // handler(id, delay, elapsed, argument) with the gp of the caller of SetAlarm, times in bus clocks. Its result:
    // 0 returns the user node to its free list. A direct -1 stops the timer and leaves the user node allocated.
    const u64 result = call_handler(handler, gp, id, delay, elapsed, argument, pc, 0, pc);
    Alarm& after = alarms_[index];
    if (!after.used || after.id != id) return;
    if (result == 0) {
        after.used = after.active = false;
        free_alarms_[free_alarm_count_++] = index;
    } else if (result == UINT64_MAX) {
        after.active = false;
    } else {
        // 0x0050e3dc compares the full unsigned return value and enforces a minimum of 14,745 bus clocks.
        const u64 interval = std::max<u64>(14'745, result);
        after.delay_ticks += std::min(interval, UINT64_MAX - after.delay_ticks);
        after.sequence = event_sequence_;
        Event e;
        e.kind = EventKind::Alarm;
        e.time = std::max(now_, after.due());
        e.a = index;
        e.b = after.sequence;
        schedule_event(e);
    }
}

void Kernel::deliver_interrupts(u32 pc) {
    for (;;) {
        const u32 intc_ready = intc_stat & intc_mask;
        const u32 ready = intc_ready ? intc_ready : dmac_pending & dmac_mask;
        if (ready) {
            const u32 cause = static_cast<u32>(std::countr_zero(ready));
            (intc_ready ? intc_stat : dmac_pending) &= ~(1u << cause);
            ++delivered_;
            // Registered handlers may change the chain while this interrupt is being delivered.
            handler_snapshot = intc_ready ? intc_handlers[cause] : dmac_handlers[cause];
            if (handler_snapshot.empty()) ++unhandled_;
            for (size_t i = 0; i < handler_snapshot.size(); ++i) {
                const InterruptHandler h = handler_snapshot[i];
                if (static_cast<s32>(call_handler(h.function, main_gp, cause, h.argument, pc, 0, 0, cause, pc)) < 0) {
                    ++chains_stopped_;
                    break;
                }
            }
            continue;
        }
        if (!pending_alarms_.empty()) {
            const size_t index = pending_alarms_.front();
            pending_alarms_.erase(pending_alarms_.begin());
            fire_alarm(index, pc);
            continue;
        }
        break;
    }
}

// ---------------------------------------------------------------------------------------------------------
// The two ways into the kernel from guest code
// ---------------------------------------------------------------------------------------------------------

void Kernel::finish_entry(cpu::Context& c, u32 pc) {
    if (&c == &handler_context_) {
        // A kernel call or slow safe point inside a handler: time and events only; a reschedule waits until the
        // handler returns.
        run_due_events();
        refill_budget(c);
        return;
    }
    run_due_events();
    if (!in_handler_ && interrupts_pending() && cpu::interrupts_enabled(c)) {
        deliver_interrupts(pc);
        // iResumeThread and iRotateThreadReadyQueue can change the ready
        // queues without requesting a switch. Recheck after the entire chain.
        request_reschedule();
    }
    if (want_reschedule_) {
        want_reschedule_ = false;
        reschedule_if_needed();
    }
    // The thread may have waited and come back, or been preempted: its budget starts fresh either way.
    refill_budget(c);
}

void Kernel::on_safe_point(cpu::Context& c, u32 pc) {
    perf::ZoneScope zone(perf::Zone::Kernel);
    Kernel& k = *g_kernel;
    ++k.slow_;
    k.sync_time(c);
    if (k.current_ && &c == k.current_->context.get()) k.current_->last_pc = pc;
    k.check_stop_conditions(pc);
    k.finish_entry(c, pc);
}

bool Kernel::on_syscall(cpu::Context& c, s32 number, u32 pc) {
    // Menu draw callbacks reach FlushCache and the disconnected debug TTY. These bindings
    // only return constants. A display step cannot advance the kernel clock or its counters.
    if (cpu::g_frame_fraction && number != 100 && number != -104 && number != 124)
        cpu::require_full_tick(pc);
    const CallEntry* call = find_call(number);
    if (!call) return false;
    perf::ZoneScope zone(perf::Zone::Kernel);
    Kernel& k = *g_kernel;
    if (cpu::g_frame_fraction) {
        call->function(k, c, pc);
        return true;
    }
    ++k.calls_;
    ++k.call_counts_[static_cast<size_t>(number + 300)];
    k.sync_time(c);
    k.now_ += kKernelCallCycles;
    k.check_stop_conditions(pc);
    if (k.current_ && &c == k.current_->context.get()) k.current_->last_pc = pc;
    call->function(k, c, pc);
    k.finish_entry(c, pc);
    return true;
}

} // namespace p3fes::system
