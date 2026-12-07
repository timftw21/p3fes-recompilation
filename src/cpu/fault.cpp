#include "cpu/fault.h"

#include <windows.h>

#include <algorithm>

#include "cpu/layout.h"
#include "cpu/runtime.h"
#include "recompiler/ps2_tables.h"

// Why structured exception handling: the faulting instruction is somewhere inside generated code, in frames
// that have unwind data and no handlers. A __try/__except at the one place guest code starts catches the
// access violation, lets the stack unwind through those frames the way C++ exceptions do, and returns here,
// where a normal C++ throw can raise the stop. A vectored handler that redirects the thread to a throwing
// stub would have to fake a call from the faulting instruction, which gets harder as the generated code
// uses musttail. A GuestStop thrown by the generated code is a C++ exception, which the filter does not
// claim, so it passes through untouched.

namespace p3fes::cpu {

namespace {

struct Fault {
    u64 address = 0;  // the host address that faulted
    u64 rip = 0;      // the host instruction that faulted
    bool write = false;
};

int claim_fault(EXCEPTION_POINTERS* info, Fault* fault) {
    const EXCEPTION_RECORD& record = *info->ExceptionRecord;
    if (record.ExceptionCode != EXCEPTION_ACCESS_VIOLATION || record.NumberParameters < 2)
        return EXCEPTION_CONTINUE_SEARCH;
    const u64 address = record.ExceptionInformation[1];
    if (address < layout::kWindowBase || address - layout::kWindowBase >= layout::kWindowSize)
        return EXCEPTION_CONTINUE_SEARCH;
    fault->address = address;
    fault->rip = reinterpret_cast<u64>(record.ExceptionAddress);
    fault->write = record.ExceptionInformation[0] == 1;
    return EXCEPTION_EXECUTE_HANDLER;
}

// No C++ object with a destructor may live in a function that uses __try.
bool call_guarded(GuestFn entry, Context* c, Fault* fault) {
    __try {
        entry(*c);
        return true;
    } __except (claim_fault(GetExceptionInformation(), fault)) {
        return false;
    }
}

// The guest function whose generated code holds a host address: the table entry with the highest host address at
// or below it. Generated code contains nothing but these functions, so the nearest entry below is the one.
u32 guest_function_at(u64 rip) {
    size_t count = 0;
    const FunctionEntry* table = function_table(count);
    const FunctionEntry* best = nullptr;
    for (size_t i = 0; i < count; ++i) {
        const u64 host = reinterpret_cast<u64>(table[i].function);
        if (host <= rip && (!best || host > reinterpret_cast<u64>(best->function))) best = &table[i];
    }
    return best ? best->address : 0;
}

}  // namespace

void run_guest(Context& c, GuestFn entry) {
    Fault fault;
    if (call_guarded(entry, &c, &fault)) return;
    const u32 address = static_cast<u32>(fault.address - layout::kWindowBase);
    const u32 function = guest_function_at(fault.rip);
    const u32 access = (fault.write ? 0x100u : 0u);
    const std::string where = function ? std::format("in the function at 0x{:08x}", function) : std::string();
    if (const auto reg = ps2::hardware_register(address)) {
        const std::string name = (reg->name.empty() ? reg->unit : reg->name);
        throw GuestStop(StopReason::HardwareAccess, function, address, access, name);
    }
    throw GuestStop(StopReason::MemoryFault, function, address, access, where);
}

}  // namespace p3fes::cpu
