#pragma once
// The runtime pieces translated code calls out to (DESIGN.txt sections 2 and 3): the table of verified call
// targets, the safe point, and the hooks for everything the generated code does not decide itself (system
// calls, hardware registers, COP0). The kernel binding (src/system/kernel.cpp) installs the handlers; a hook
// with none stops the run with a named reason. Nothing here decodes or interprets guest instructions.

#include "cpu/context.h"
#include "cpu/stop.h"

namespace p3fes::cpu {

// One verified call target: a function start or an extra entry point (an address inside another function's
// body that some branch or call reaches).
struct FunctionEntry {
    u32 address;
    u32 end; // exclusive owner bound, zero for an extra entry inside the preceding function
    GuestFn function;

    constexpr FunctionEntry() = default;
    constexpr FunctionEntry(u32 start, GuestFn fn, u32 limit) : address(start), end(limit), function(fn) {}
    constexpr FunctionEntry(u32 start, GuestFn fn) : FunctionEntry(start, fn, start + 4) {}
};

// The table is sorted by address. It is registered once before guest code runs (the generated library holds
// the array; the tool or the game registers it), because the runtime must not depend on the generated library.
void set_function_table(const FunctionEntry* entries, size_t count);
const FunctionEntry* function_table(size_t& count);
// Look up a verified target on the EE thread, using binary search on a cache miss.
P3FES_API GuestFn lookup_function(u32 address);
// The owning guest function for stop reports, or zero outside any recorded range.
u32 function_containing(u32 pc);

// Called with every indirect call or jump's target when a run asks for the census of them (run --trace-calls): the
// functions the game reaches through pointers (RenderWare's device and pipeline callbacks, the engine's tables).
using CallTraceHandler = void (*)(u32 target, u32 pc);
extern P3FES_API CallTraceHandler g_call_trace;
void set_call_trace(CallTraceHandler handler);

// Optional EE-thread hooks for the task scheduler and writes made during a partial time step or a timing audit.
// Partial steps allow temporary writes, draw operations and constant-return kernel bindings.
// The bindings guard effects that require a complete tick (kernel.cpp, graphics.cpp, emit_function.cpp).
extern P3FES_API GuestFn g_frame_hook;
// One notification before each write. Partial stores report just the selected bytes.
// value holds the little-endian data for up to four bytes, or zero for wider writes.
using StoreHook = void (*)(u32 address, u32 bytes, u32 pc, u32 value);
extern P3FES_API StoreHook g_store_hook;
// Only the display journal can omit repeat notifications. A timing audit
// keeps this null and observes every write, including writes to the same block.
inline constexpr u32 kJournalBlock = 256;
extern P3FES_API const u32* g_saved_blocks;
extern P3FES_API float g_frame_fraction; // zero outside a partial step
struct FullTickRequired { u32 pc; };
[[noreturn]] P3FES_API void full_tick_required(u32 pc);
inline void require_full_tick(u32 pc) {
    if (__builtin_expect(g_frame_fraction != 0, 0)) full_tick_required(pc);
}

// The function an indirect call or jump goes to; stops with UnknownIndirectTarget at `pc` for an address that
// is not a verified target.
inline GuestFn resolve_function(u32 target, u32 pc) {
    GuestFn function = lookup_function(target);
    if (__builtin_expect(function == nullptr, 0)) unknown_target(pc, target);
    if (__builtin_expect(g_call_trace != nullptr, 0)) g_call_trace(target, pc);
    return function;
}

[[noreturn]] __attribute__((cold, noinline)) P3FES_API void stop_return_mismatch(u32 pc, u32 expected, u32 actual);

// Virtual time: one loop back-edge stands for this many EE cycles (294.912 MHz). Back-edges are the only way
// guest code can wait without a kernel call, so counting them makes time advance in busy-wait loops, and does so
// identically on every run.
inline constexpr u32 kCyclesPerBackEdge = 16;

// Called at function entries on a stop request and at loop back-edges on a request or an expired budget.
// The kernel handler advances the clock, runs due events, delivers interrupts and preempts the thread.
// Without a handler, a stop request ends the run.
//
// Translated functions keep their registers in locals (emit_state.h). A safe point reached in the middle of a
// function writes back the registers it changed before the call and does not load any after it, so whatever
// runs here (an interrupt handler, another thread) must leave this thread's context as it found it when it
// returns, as a thread switch or an interrupt return does on the real machine.
using SafePointHandler = void (*)(Context& c, u32 pc);
void set_safe_point_handler(SafePointHandler handler);
__attribute__((cold, noinline)) P3FES_API void safe_point(Context& c, u32 pc);
// A watchdog can stop the EE at a safe point even while the scheduler is changing contexts.
extern P3FES_API bool g_stop_requested;
void request_stop();
inline bool stop_requested() { return __atomic_load_n(&g_stop_requested, __ATOMIC_RELAXED); }
// Clears a request (a watchdog that is disarmed).
void clear_stop_request();

// SYSCALL: the call number is in $v1 (negative for the interrupt-context forms). The kernel binding installs a
// handler that implements the calls it knows; without one, or for a call the handler does not know, the run
// stops with UnboundKernelCall naming the number, its PS2SDK name, the caller and the thread.
using SyscallHandler = bool (*)(Context& c, s32 number, u32 pc);  // false: not bound
void set_syscall_handler(SyscallHandler handler);
P3FES_API void syscall(Context& c, u32 pc);

// A load or store whose address the analysis proved is a hardware register.
[[noreturn]] __attribute__((cold, noinline)) P3FES_API void hardware_access(u32 pc, u32 address, u32 size, bool store);

// A word load or store the analysis proved is an EE timer register (T0-T3 at 0x10000000 + 0x800 * n: COUNT +0,
// MODE +0x10, COMP +0x20, HOLD +0x30 on T0 and T1 only, including kseg mirrors). The kernel binding reads the guest clock for a
// counter and records the writes (system/timers.cpp); without one, or for what it does not model, the access is a
// HardwareReached stop naming the register.
using TimerLoadHandler = u32 (*)(Context& c, u32 pc, u32 address);
using TimerStoreHandler = void (*)(Context& c, u32 pc, u32 address, u32 value);
void set_timer_handlers(TimerLoadHandler load, TimerStoreHandler store);
P3FES_API u32 timer_load(Context& c, u32 pc, u32 address);
P3FES_API void timer_store(Context& c, u32 pc, u32 address, u32 value);

// A word or doubleword load or store the analysis proved is one of the hardware registers the native services answer
// themselves (ps2::hardware_hooked: the DMAC's status and control registers and the scratchpad channels 8 and 9, and
// the GS's privileged registers, which the virtual display answers; src/system/graphics.cpp,
// knowledge/graphics_bindings.md). The handlers get the width in bytes; they stop the run with HardwareReached for a
// register or a use they do not model, and so does the default when no service is attached.
using HardwareLoadHandler = u64 (*)(Context& c, u32 pc, u32 address, u32 size);
using HardwareStoreHandler = void (*)(Context& c, u32 pc, u32 address, u32 size, u64 value);
void set_hardware_handlers(HardwareLoadHandler load, HardwareStoreHandler store);
P3FES_API u32 hw_load32(Context& c, u32 pc, u32 address);
P3FES_API u64 hw_load64(Context& c, u32 pc, u32 address);
P3FES_API void hw_store32(Context& c, u32 pc, u32 address, u32 value);
P3FES_API void hw_store64(Context& c, u32 pc, u32 address, u64 value);

// What the generated thunk of an identified but unbound library function does: stop naming it, its caller and
// the thread (UnboundFunction).
[[noreturn]] __attribute__((cold, noinline)) P3FES_API void unbound_function(Context& c, u32 address, const char* name);

// MFC0 reads the COP0 registers the game can see; Count comes from the guest clock when the kernel provides
// one (otherwise it counts up on every read).
using CountHandler = u32 (*)(Context& c);
void set_count_handler(CountHandler handler);
P3FES_API u32 mfc0(Context& c, unsigned reg, u32 pc = 0, u32 word = 0);
// MTC0 accepts Wired during SDK TLB setup and changes to CU0-CU3 in Status (the game enables
// VU0's macro mode). Other changes stop the run. See kernel_semantics.md K-TLB and K-COP0-STATUS.
P3FES_API void mtc0_write(Context& c, u32 pc, unsigned reg, u32 value, u32 word = 0);

// BC0 tests CPCOND0. The graphics service supplies it while a game is running.
using Cop0ConditionHandler = bool (*)(Context& c, u32 pc);
void set_cop0_condition_handler(Cop0ConditionHandler handler);
P3FES_API bool cop0_condition(Context& c, u32 pc);
// BC2 reads whether VU1 is executing a microprogram. Its work runs as native draws.
inline constexpr bool vu1_busy() { return false; }

// Instructions with no defined behaviour here: ERET, the TLB instructions, VCALLMS, VCALLMSR and the VU0
// forms nothing reaches.
[[noreturn]] __attribute__((cold, noinline)) P3FES_API void stop_unsupported(u32 pc, u32 word, const char* name);

}  // namespace p3fes::cpu
