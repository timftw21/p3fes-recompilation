#include "system/natives.h"

#include <array>

#include "diagnostics/perf_zones.h"
#include "recompiler/ps2_tables.h"
#include "system/guest_memory.h"
#include "system/kernel.h"

namespace p3fes::system {

namespace profiled {
#define P3FES_DEFINE_PROFILED(name)                                    \
    void name(cpu::Context& c) {                                      \
        perf::ZoneScope zone(perf::zone_for_native(#name));           \
        natives::name(c);                                             \
    }
P3FES_NATIVES(P3FES_DEFINE_PROFILED)
#undef P3FES_DEFINE_PROFILED
} // namespace profiled

namespace natives {

namespace {

using cpu::Context;

Kernel& kernel() {
    Kernel* k = running_kernel();
    if (!k) throw cpu::GuestStop(cpu::StopReason::KernelError, 0, 0, 0, "a native binding ran without a kernel");
    return *k;
}

u32 return_address(const Context& c) { return static_cast<u32>(c.gpr[31].lo); }

// A SIF layer function reached: the run stops naming the RPC server and function number where they are known
// (IopReached). The call site is the instruction before the return address' delay slot.
[[noreturn]] void reach_iop(const Context& c, const char* name, u32 server, u32 function) {
    const u32 caller = return_address(c);
    cpu::GuestStop s(cpu::StopReason::IopReached, caller - 8, server, function, name);
    s.caller = caller;
    s.function = cpu::function_containing(caller - 8);
    throw s;
}

} // namespace

// libkernl patches the console's kernel at start-up (knowledge/platform-bindings.tsv gives the evidence): the
// native kernel is not the one those patches fix, and it has no kernel memory to patch.
void kernel_patch_noop(Context&) {}

// libkernl's timer and alarm module (0x0050dc10-0x0050f1bc and its public functions, knowledge/platform-bindings.tsv
// lists them). The SDK's own code runs EE timer 2 as a free-running 64-bit counter (T2 COUNT, MODE, COMP with an
// overflow count in memory), keeps a node pool of alarms sorted by due time and runs the timer 2 interrupt
// handler. The native module is the virtual clock itself: no timer is programmed, nothing of the SDK's pool is
// touched. The user ID combines the guest node address with the low seven bits of the allocation counter.

// InitTimer(source) is 0x0050dcb0: clock source 0 the bus clock, 1 a sixteenth, 2 a 256th of it, 3 HBLANK (the
// granularity of the SDK's counter; alarm times are bus clocks whatever it is).
void alarm_service_init(Context& c) {
    kernel().timer_source = arg32(c, 0) & 3;
    set_result(c, 0);
}

// StartTimerSystemTime-like 0x0050def0: enables the counter. The virtual clock always runs; the result is 0 for
// "was not running" (the SDK returns 1 when the counter was already enabled; nothing starts it twice).
void alarm_service_start(Context& c) {
    Kernel& k = kernel();
    set_result(c, k.timer_started ? 1 : 0);
    k.timer_started = true;
}

// SetAlarm(bus clocks, handler, argument): 0x0050f090 (thread context, interrupts masked around the work) and
// 0x0050f1c0 (interrupt context, the SIF retry paths). The time is a 64-bit count of bus clocks. The result is an
// id for the alarm, or an error with bit 31 set: 0x80000016 for no handler, 0x80008005 when the pool is empty.
void alarm_set(Context& c) {
    Kernel& k = kernel();
    const u32 handler = arg32(c, 1);
    if (handler == 0) return set_result(c, static_cast<s32>(0x8000'0016u));
    const s32 id = k.set_alarm(arg64(c, 0), handler, arg32(c, 2), static_cast<u32>(c.gpr[28].lo));
    set_result(c, id < 0 ? static_cast<s32>(0x8000'8005u) : id);
}

// USec2TimerBusClock-like 0x0050eee0(usec_high, usec_low): a 64-bit count of microseconds as two words, to bus
// clocks: usec * 147,456,000 / 1,000,000 (DelayThread's conversion).
void timer_usec_to_bus(Context& c) {
    const u64 usec = (arg64(c, 0) << 32) | (arg64(c, 1) & 0xFFFF'FFFFull);
    set_result64(c, static_cast<u64>(static_cast<unsigned __int128>(usec) * kBusHz / 1'000'000));
}

void iop_sif_send_cmd(Context& c) { reach_iop(c, "sceSifSendCmd", 0xFFFF'FFFFu, 0xFFFF'FFFFu); }
// sceSifBindRpc(client, server id, mode)
void iop_sif_bind_rpc(Context& c) { reach_iop(c, "sceSifBindRpc", arg32(c, 1), 0xFFFF'FFFFu); }
// sceSifCallRpc(client, function number, mode, ...): the server id is not in the client data until the bind
// has returned, so it is unknown here (a bound sceSifBindRpc will record it).
void iop_sif_call_rpc(Context& c) { reach_iop(c, "sceSifCallRpc", 0xFFFF'FFFFu, arg32(c, 1)); }

} // namespace natives

std::span<const NativeEntry> native_table() {
    static const NativeEntry table[] = {
#define P3FES_NATIVE_ENTRY(name) {#name, &natives::name},
        P3FES_NATIVES(P3FES_NATIVE_ENTRY)
#undef P3FES_NATIVE_ENTRY
    };
    return table;
}

const NativeEntry* find_native(std::string_view name) {
    for (const NativeEntry& e : native_table())
        if (name == e.name) return &e;
    return nullptr;
}

// The alarm service on the kernel's clock (kernel.h): the slot, the id the caller gets back and the event that
// will fire it.
s32 Kernel::set_alarm(u64 ticks, u32 handler, u32 argument, u32 gp) {
    if (!free_alarm_count_) return -1;
    const size_t i = free_alarms_[--free_alarm_count_];
    Alarm& a = alarms_[i];
    a = Alarm{};
    a.used = a.active = true;
    a.id = static_cast<u32>(((kAlarmNodeBase + 16 * i) << 4) | ((++alarm_generation_ & 0x7F) << 1) | 1);
    a.handler = handler;
    a.argument = argument;
    a.gp = gp;
    a.start = now();
    a.delay_ticks = ticks;
    a.sequence = event_sequence_;
    Event e;
    e.kind = EventKind::Alarm;
    e.time = a.due();
    e.a = i;
    e.b = a.sequence;
    schedule_event(e);
    if (auto* c = running_context_.load()) {
        sync_time(*c);
        refill_budget(*c);
    }
    return static_cast<s32>(a.id);
}

bool Kernel::release_alarm(s32 id) {
    const size_t index = (static_cast<u32>(id) - (kAlarmNodeBase << 4)) >> 8;
    if (index >= alarms_.size() || !alarms_[index].used || alarms_[index].id != static_cast<u32>(id)) return false;
    for (Event& e : events_)
        if (e.kind == EventKind::Alarm && e.a == index) e.kind = EventKind::None;
    std::erase(pending_alarms_, index);
    alarms_[index].used = alarms_[index].active = false;
    free_alarms_[free_alarm_count_++] = index;
    return true;
}

} // namespace p3fes::system
