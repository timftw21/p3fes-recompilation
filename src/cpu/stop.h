#pragma once
// Structured guest stops (DESIGN.txt sections 2 and 3: never fake success).
//
// Anything the translated code or its bindings cannot do exactly ends the run here: an address error, an
// integer overflow, a trap or BREAK, a kernel call or library function nothing is bound to, a SIF RPC that
// reaches the IOP, a hardware register access outside a bound function, an indirect jump to an address that is
// not a verified target, the program's own exit. A stop is a C++ exception that unwinds out of the generated
// code (which keeps its unwind tables) to the stack's entry point. On a guest thread's own stack that is the
// thread's trampoline, which hands the stop to the host side (C++ exceptions never cross stacks, system/fiber.h);
// there the run's top level turns it into a JSON report and an exit code.

#ifndef P3FES_MODULE
#include <exception>
#endif

#include "common/bytes.h"
#include "cpu/context.h"

namespace p3fes::cpu {

enum class StopReason : u8 {
    AddressError,            // a misaligned scalar or coprocessor memory transfer
    IntegerOverflow,         // ADD, ADDI, SUB, DADD, DADDI or DSUB overflowed
    Trap,                    // TEQ, TGE and the other conditional traps
    Break,                   // BREAK
    UnboundKernelCall,       // SYSCALL with no native kernel call behind it
    UnboundFunction,         // an identified library function that reaches the hardware or the IOP, with no binding
    UnsupportedInstruction,  // an instruction or register the runtime does not implement
    UnknownIndirectTarget,   // JALR or JR to an address that is not a verified target
    HardwareReached,         // a load or store reached a hardware register outside every bound function
    IopReached,              // a SIF RPC (or a SIF kernel call) that would reach the IOP, with nothing bound above it
    ReturnMismatch,          // a function returned to an address other than its caller's
    MemoryFault,             // the host faulted on a guest address that is not mapped
    StackOverflow,           // a guest thread used up its host stack
    TimeLimit,               // the run reached the time limit it was given
    Exit,                    // the program called Exit (KExit) or its main thread ended the program
    LoadExecPS2,             // the program asked the kernel to load and run another executable
    Deadlock,                // every thread waits and nothing can wake one
    KernelError,             // a kernel call the real kernel would not survive (a blocking call in a handler, ...)
    Frames,                  // the run presented as many frames as it was asked to (run --frames)
    OpaqueTransfer,          // a transfer of GS packets whose builder is not bound, with run --stop-on-opaque
    HostError,               // a native exception trapped at a guest stack boundary
};

const char* stop_reason_name(StopReason reason);  // snake_case, for JSON
const char* stop_reason_text(StopReason reason);  // one sentence

// Where the guest code that stopped was running.
enum class StopWhere : u8 { None, Thread, InterruptHandler, Scheduler };

// What the kernel says is running now (it sets this when it switches); every stop records it.
struct ExecutionPoint {
    u32 thread = 0;     // the guest thread id (for a handler: the interrupted thread)
    StopWhere where = StopWhere::None;
    u32 detail = 0;     // for a handler: the interrupt cause or DMA channel; for a thread: its entry address
};
void set_execution_point(const ExecutionPoint& point);
const ExecutionPoint& execution_point();

// What a stop carries. `arg0` and `arg1` depend on the reason:
//   AddressError           the address; the access size in bytes, plus 0x100 for a store
//   IntegerOverflow, Trap  the two operands
//   Break                  the code field
//   UnboundKernelCall      the system call number
//   UnboundFunction        the function's address
//   UnsupportedInstruction the instruction word (0 when none); a register or other number
//   UnknownIndirectTarget  the target address
//   HardwareReached        guest address, byte count (zero if unknown) plus 0x100 for a store
//   IopReached             the RPC server id; the function number (0xFFFFFFFF for a bind or a kernel call)
//   ReturnMismatch         the expected and the actual return address
//   MemoryFault            guest address and direction as for HardwareReached, unknown byte count
//   StackOverflow          the host address of the fault; the stack's size
//   Exit                   the status; 0
//   LoadExecPS2            the argument count; 0
//   Deadlock, KernelError  0; 0
//   Frames                 the presents so far; the frame limit
//   OpaqueTransfer         the address of the packets; the quadwords (0: a chain), plus 0x100000000
//                          for a transfer on the GIF path (the VIF1 path otherwise), plus 0x200000000 when the stop is
//                          at a packet builder (the packet is being built, nothing is sent yet)
// `text` is a short name for the thing involved (a register, kernel call or function), when there is one.
// `function` is the guest function that was running when it is known, `caller` the address its caller will
// return to (the link register as of the last write-back) when the reason has one.
#ifndef P3FES_MODULE
class GuestStop : public std::exception {
public:
    GuestStop(StopReason reason, u32 pc, u64 arg0, u64 arg1, std::string_view text);
    const char* what() const noexcept override { return stop_reason_text(reason); }

    StopReason reason;
    u32 pc; // guest instruction when known, zero when only a function or no location is known
    u64 arg0, arg1;
    // Captured before the guest window is released, only for a readable, unresolved target.
    std::optional<std::array<u8, 4>> target_bytes;
    bool target_unreadable = false;
    char text[96];
    u32 function = 0;
    u32 caller = 0;
    u32 thread = 0;
    StopWhere where = StopWhere::None;
    u32 detail = 0;
};

[[noreturn]] void stop(StopReason reason, u32 pc, u64 arg0 = 0, u64 arg1 = 0, std::string_view text = {});

#endif

[[noreturn]] P3FES_API void unknown_target(u32 pc, u32 target);

// Cold entry points the helpers in guest.h call.
[[noreturn]] __attribute__((cold, noinline)) P3FES_API void stop_address_error(u32 pc, u32 address, u32 size, bool store);
[[noreturn]] __attribute__((cold, noinline)) P3FES_API void stop_integer_overflow(u32 pc, u64 a, u64 b);
[[noreturn]] __attribute__((cold, noinline)) P3FES_API void stop_trap(u32 pc, u64 a, u64 b);
[[noreturn]] __attribute__((cold, noinline)) P3FES_API void stop_break(u32 pc, u32 code);

// The stop as a JSON object (with a trailing newline). With a context it also lists the registers as of the
// last point where the stopping function wrote them back.
#ifndef P3FES_MODULE
std::string stop_report_json(const GuestStop& stop, const Context* context = nullptr);
#endif

}  // namespace p3fes::cpu
