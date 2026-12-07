#include "cpu/fault.h"

#include <windows.h>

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

StackFaultClassifier g_stack_classifier = nullptr;

struct Fault {
    u64 address = 0;  // the host address that faulted
    u64 rip = 0;      // the host instruction that faulted
    bool write = false;
    bool stack_overflow = false;
    u64 stack_bytes = 0;
};

int claim_fault(EXCEPTION_POINTERS* info, Fault* fault) {
    const EXCEPTION_RECORD& record = *info->ExceptionRecord;
    const bool access = record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION;
    const bool guard = record.ExceptionCode == EXCEPTION_GUARD_PAGE || record.ExceptionCode == EXCEPTION_STACK_OVERFLOW;
    if (!access && !guard) return EXCEPTION_CONTINUE_SEARCH;
    const bool has_address = record.NumberParameters >= 2;
    if (!has_address && record.ExceptionCode != EXCEPTION_STACK_OVERFLOW) return EXCEPTION_CONTINUE_SEARCH;
    // Guest loads and stores cannot produce an execute access violation.
    if (access && record.ExceptionInformation[0] > 1) return EXCEPTION_CONTINUE_SEARCH;
    const u64 address = has_address ? record.ExceptionInformation[1] : info->ContextRecord->Rsp;
    fault->address = address;
    fault->rip = reinterpret_cast<u64>(record.ExceptionAddress);
    fault->write = has_address && record.ExceptionInformation[0] == 1;
    u64 bytes = 0;
    if (g_stack_classifier && g_stack_classifier(address, &bytes)) {
        fault->stack_overflow = true;
        fault->stack_bytes = bytes;
        return EXCEPTION_EXECUTE_HANDLER;
    }
    if (!access || address < layout::kWindowBase || address - layout::kWindowBase >= layout::kWindowSize)
        return EXCEPTION_CONTINUE_SEARCH;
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

}  // namespace

void set_stack_fault_classifier(StackFaultClassifier classifier) { g_stack_classifier = classifier; }

void run_guest(Context& c, GuestFn entry) {
    Fault fault;
    if (call_guarded(entry, &c, &fault)) return;
    // A native binding may also touch the window. Only attribute a PC when unwind metadata
    // identifies a registered function, or when the PC equals its entry (including leaf functions).
    DWORD64 image_base = 0;
    const auto* unwind = RtlLookupFunctionEntry(fault.rip, &image_base, nullptr);
    const u64 start = unwind ? image_base + unwind->BeginAddress : fault.rip;
    u32 guest_function = 0;
    size_t count = 0;
    const auto* table = function_table(count);
    for (size_t i = 0; i < count; ++i) {
        if (reinterpret_cast<u64>(table[i].function) != start) continue;
        // Identical code folding can give multiple guest addresses the same host entry.
        if (guest_function) {
            guest_function = 0;
            break;
        }
        guest_function = table[i].address;
    }
    if (fault.stack_overflow) {
        GuestStop s(StopReason::StackOverflow, guest_function, fault.address, fault.stack_bytes, {});
        s.function = guest_function;
        s.caller = static_cast<u32>(c.gpr[31].lo);
        throw s;
    }
    const u32 address = static_cast<u32>(fault.address - layout::kWindowBase);
    const u32 access = (fault.write ? 0x100u : 0u);
    if (const auto reg = ps2::hardware_register(address)) {
        const std::string name = (reg->name.empty() ? reg->unit : reg->name);
        GuestStop s(StopReason::HardwareReached, guest_function, address, access, name);
        s.function = guest_function;
        s.caller = static_cast<u32>(c.gpr[31].lo);
        throw s;
    }
    const std::string where =
        guest_function ? std::format("in the function at 0x{:08x}", guest_function) : std::string();
    GuestStop s(StopReason::MemoryFault, guest_function, address, access, where);
    s.function = guest_function;
    s.caller = static_cast<u32>(c.gpr[31].lo);
    throw s;
}

std::optional<GuestStop> run_guest_catching(Context& c, GuestFn entry) noexcept {
    try {
        run_guest(c, entry);
        return std::nullopt;
    } catch (const GuestStop& s) {
        return s;
    } catch (const std::exception& e) {
        return GuestStop(StopReason::HostError, 0, 0, 0, e.what());
    } catch (...) {
        return GuestStop(StopReason::HostError, 0, 0, 0, "unknown host exception");
    }
}

}  // namespace p3fes::cpu
