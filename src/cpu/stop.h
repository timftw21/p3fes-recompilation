#pragma once
// Structured guest stops (DESIGN.txt sections 2 and 3: never fake success).
//
// Anything the translated code or its bindings cannot do exactly ends the run here: an address error, an
// integer overflow, a trap or BREAK, a system call or hardware access nothing is bound to, an indirect
// jump to an address that is not a verified target. A stop is a C++ exception that unwinds out of the
// generated code (which keeps its unwind tables) to the run's top level, where p3fes-tool and p3fes turn it
// into a JSON report and an exit code.

#include <exception>

#include "common/bytes.h"
#include "cpu/context.h"

namespace p3fes::cpu {

enum class StopReason : u8 {
    AddressError,            // misaligned LH/LW/LD/SH/SW/SD/LWC1/SWC1
    IntegerOverflow,         // ADD, ADDI, SUB, DADD, DADDI or DSUB overflowed
    Trap,                    // TEQ, TGE and the other conditional traps
    Break,                   // BREAK
    UnboundSyscall,          // SYSCALL with no native kernel call behind it
    UnsupportedInstruction,  // an instruction or register the runtime does not implement
    UnknownIndirectTarget,   // JALR or JR to an address that is not a verified target
    HardwareAccess,          // a load or store reached a hardware register nothing is bound to
    ReturnMismatch,          // a function returned to an address other than its caller's
    MemoryFault,             // the host faulted on a guest address that is not mapped
    TimeLimit,               // the run reached the time limit it was given
};

const char* stop_reason_name(StopReason reason);  // snake_case, for JSON
const char* stop_reason_text(StopReason reason);  // one sentence

// What a stop carries. `arg0` and `arg1` depend on the reason:
//   AddressError           the address; the access size in bytes, plus 0x100 for a store
//   IntegerOverflow, Trap  the two operands
//   Break                  the code field
//   UnboundSyscall         the system call number
//   UnsupportedInstruction the instruction word (0 when none); a register or other number
//   UnknownIndirectTarget  the target address
//   HardwareAccess         the address
//   ReturnMismatch         the expected and the actual return address
//   MemoryFault            the address; as AddressError
// `text` is a short name for the thing involved (a register or kernel call), when there is one.
class GuestStop : public std::exception {
public:
    GuestStop(StopReason reason, u32 pc, u64 arg0, u64 arg1, std::string_view text);
    const char* what() const noexcept override { return stop_reason_text(reason); }

    StopReason reason;
    u32 pc;
    u64 arg0, arg1;
    char text[96];
};

[[noreturn]] void stop(StopReason reason, u32 pc, u64 arg0 = 0, u64 arg1 = 0, std::string_view text = {});

// Cold entry points the helpers in guest.h call.
[[noreturn]] __attribute__((cold, noinline)) void stop_address_error(u32 pc, u32 address, u32 size, bool store);
[[noreturn]] __attribute__((cold, noinline)) void stop_integer_overflow(u32 pc, u64 a, u64 b);
[[noreturn]] __attribute__((cold, noinline)) void stop_trap(u32 pc, u64 a, u64 b);
[[noreturn]] __attribute__((cold, noinline)) void stop_break(u32 pc, u32 code);

// The stop as a JSON object (with a trailing newline). With a context it also lists the registers as of the
// last point where the stopping function wrote them back.
std::string stop_report_json(const GuestStop& stop, const Context* context = nullptr);

}  // namespace p3fes::cpu
