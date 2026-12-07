#pragma once
// Running guest code with host faults turned into stops (DESIGN.txt section 2: a stray access faults and
// becomes a structured guest crash report naming the address and, for a register, its name).

#include <optional>

#include "cpu/context.h"
#include "cpu/stop.h"

namespace p3fes::cpu {

// Calls `entry` and returns when it does. A GuestStop thrown by the generated code or its hooks passes through
// to the caller. A fault on a page of the guest window that is not mapped (the hardware registers, VU1's memory,
// anything the arena leaves inaccessible) is reported as a GuestStop instead of crashing the process:
// HardwareReached when the address is a hardware register, MemoryFault otherwise. The stop's address is the
// guest address; its pc is the guest function whose code was running when the table registered with
// set_function_table lets the host address be mapped to one, and zero otherwise. A fault in the guard page of
// a guest thread's host stack is a StackOverflow stop.
//
// Every place that starts guest code (the run command, each guest thread's first call) goes through here, on
// whichever host stack the code will run: structured exception handling looks for the handler on the stack it
// is dispatching on, so a guest thread's own stack needs its own call.
void run_guest(Context& c, GuestFn entry);

// The same without the throw: the stop comes back as a value. Guest threads run on their own stacks, and C++
// exceptions never cross stacks, so a thread's trampoline calls this and hands the result to the host side.
std::optional<GuestStop> run_guest_catching(Context& c, GuestFn entry) noexcept;

// The host stacks of guest threads register their guard pages here: `classify` says whether a faulting host
// address is in one (and how big the stack is). Set once by system/fiber.cpp.
using StackFaultClassifier = bool (*)(u64 address, u64* stack_bytes);
void set_stack_fault_classifier(StackFaultClassifier classifier);

}  // namespace p3fes::cpu
