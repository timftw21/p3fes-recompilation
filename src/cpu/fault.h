#pragma once
// Running guest code with host faults turned into stops (DESIGN.txt section 2: a stray access faults and
// becomes a structured guest crash report naming the address and, for a register, its name).

#include "cpu/context.h"

namespace p3fes::cpu {

// Calls `entry` and returns when it does. A GuestStop thrown by the generated code or its hooks passes through
// to the caller. A fault on a page of the guest window that is not mapped (the hardware registers, VU1's memory,
// anything the arena leaves inaccessible) is reported as a GuestStop instead of crashing the process:
// HardwareAccess when the address is a hardware register, MemoryFault otherwise. The stop's address is the
// guest address; its pc is the guest function whose code was running when the table registered with
// set_function_table lets the host address be mapped to one, and zero otherwise.
//
// Every place that starts guest code (the run command, each guest thread's first call) goes through here.
void run_guest(Context& c, GuestFn entry);

}  // namespace p3fes::cpu
