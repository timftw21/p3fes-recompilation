#pragma once
// The runtime pieces translated code calls out to (DESIGN.txt sections 2 and 3): the table of verified call
// targets, the safe point, and the hooks for everything the generated code does not decide itself (system
// calls, hardware registers, COP0). Each hook that has no binding yet stops the run with a named reason;
// step 3 replaces those stops with native implementations. Nothing here decodes or interprets guest
// instructions.

#include "cpu/context.h"
#include "cpu/stop.h"

namespace p3fes::cpu {

// One verified call target: a function start or an extra entry point (an address inside another function's
// body that some branch or call reaches).
struct FunctionEntry {
    u32 address;
    GuestFn function;
};

// The table is sorted by address. It is registered once before guest code runs (the generated library holds
// the array; the tool or the game registers it), because the runtime must not depend on the generated library.
void set_function_table(const FunctionEntry* entries, size_t count);
const FunctionEntry* function_table(size_t& count);
// Binary search for a call target; null when the address is not a verified target.
GuestFn lookup_function(u32 address);

// The function an indirect call or jump goes to; stops with UnknownIndirectTarget at `pc` for an address that
// is not a verified target.
inline GuestFn resolve_function(u32 target, u32 pc) {
    GuestFn function = lookup_function(target);
    if (__builtin_expect(function == nullptr, 0)) stop(StopReason::UnknownIndirectTarget, pc, target);
    return function;
}

[[noreturn]] __attribute__((cold, noinline)) void stop_return_mismatch(u32 pc, u32 expected, u32 actual);

// Called at function entries and loop back-edges when Context::pending_event is set. Interrupts, timers and
// preemption will run here; for now it only ends the run when a time limit was requested.
//
// Translated functions keep their registers in locals (emit_state.h). A safe point reached in the middle of a
// function writes back the registers it changed before the call and does not load any after it, so whatever
// runs here (an interrupt handler, another thread) must leave this thread's context as it found it when it
// returns, as a thread switch or an interrupt return does on the real machine.
__attribute__((cold, noinline)) void safe_point(Context& c, u32 pc);
// Asks the running thread to stop at its next safe point (from another thread: a watchdog).
void request_stop(Context& c);

// SYSCALL: the call number is in $v1 (negative for the interrupt-context forms). The kernel binding (step 3)
// installs a handler that implements the calls it knows; without one, or for a call the handler does not
// know, the run stops with UnboundSyscall naming the number and its PS2SDK name.
using SyscallHandler = bool (*)(Context& c, s32 number, u32 pc);  // false: not bound
void set_syscall_handler(SyscallHandler handler);
void syscall(Context& c, u32 pc);

// A load or store whose address the analysis proved is a hardware register.
[[noreturn]] __attribute__((cold, noinline)) void hardware_access(u32 pc, u32 address, u32 size, bool store);

// MFC0 reads the COP0 registers the game can see; Count comes from the guest clock (a stub that counts up on
// every read for now). MTC0 is stop_unsupported: COP0 writes belong to the kernel binding.
u32 mfc0(Context& c, unsigned reg);

// BC0F/BC0T test CPCOND0 and BC2F/BC2T VU0's busy state; both belong to the system bindings. They stop.
bool cop0_condition(Context& c, u32 pc);
bool vu0_condition(Context& c, u32 pc);

// Instructions with no defined behaviour here: ERET, the TLB instructions, VCALLMS, VCALLMSR and the VU0
// forms nothing reaches.
[[noreturn]] __attribute__((cold, noinline)) void stop_unsupported(u32 pc, u32 word, const char* name);

}  // namespace p3fes::cpu
