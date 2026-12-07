#include "cpu/stop.h"

#include "common/json.h"
#include "recompiler/r5900.h"

namespace p3fes::cpu {

const char* stop_reason_name(StopReason reason) {
    switch (reason) {
        case StopReason::AddressError: return "address_error";
        case StopReason::IntegerOverflow: return "integer_overflow";
        case StopReason::Trap: return "trap";
        case StopReason::Break: return "break";
        case StopReason::UnboundSyscall: return "unbound_syscall";
        case StopReason::UnsupportedInstruction: return "unsupported_instruction";
        case StopReason::UnknownIndirectTarget: return "unknown_indirect_target";
        case StopReason::HardwareAccess: return "hardware_access";
        case StopReason::ReturnMismatch: return "return_mismatch";
        case StopReason::MemoryFault: return "memory_fault";
        case StopReason::TimeLimit: return "time_limit";
    }
    return "unknown";
}

const char* stop_reason_text(StopReason reason) {
    switch (reason) {
        case StopReason::AddressError: return "a load or store used an address that is not aligned for its size";
        case StopReason::IntegerOverflow:
            return "a signed add or subtract overflowed, which raises an exception on the EE";
        case StopReason::Trap: return "a conditional trap instruction fired";
        case StopReason::Break: return "the guest executed BREAK";
        case StopReason::UnboundSyscall: return "the guest made a system call that no native kernel call is bound to";
        case StopReason::UnsupportedInstruction:
            return "the guest used an instruction or register the runtime does not implement";
        case StopReason::UnknownIndirectTarget:
            return "an indirect jump or call went to an address that is not a verified target";
        case StopReason::HardwareAccess: return "the guest accessed a hardware register that no binding covers";
        case StopReason::ReturnMismatch:
            return "a function returned to an address other than the one its caller expects";
        case StopReason::MemoryFault: return "the guest accessed an address that is not mapped";
        case StopReason::TimeLimit: return "the run reached its time limit";
    }
    return "";
}

GuestStop::GuestStop(StopReason r, u32 p, u64 a0, u64 a1, std::string_view t)
    : reason(r), pc(p), arg0(a0), arg1(a1), text{} {
    const size_t n = std::min(t.size(), sizeof(text) - 1);
    std::memcpy(text, t.data(), n);
}

void stop(StopReason reason, u32 pc, u64 arg0, u64 arg1, std::string_view text) {
    throw GuestStop(reason, pc, arg0, arg1, text);
}

void stop_address_error(u32 pc, u32 address, u32 size, bool store) {
    stop(StopReason::AddressError, pc, address, size | (store ? 0x100u : 0u));
}
void stop_integer_overflow(u32 pc, u64 a, u64 b) { stop(StopReason::IntegerOverflow, pc, a, b); }
void stop_trap(u32 pc, u64 a, u64 b) { stop(StopReason::Trap, pc, a, b); }
void stop_break(u32 pc, u32 code) { stop(StopReason::Break, pc, code); }

namespace {

std::string hex32(u64 v) { return std::format("0x{:08x}", static_cast<u32>(v)); }
std::string hex64(u64 v) { return std::format("0x{:016x}", v); }

void access_fields(JsonWriter& j, const GuestStop& s) {
    j.field("address", hex32(s.arg0)).field("size", static_cast<u32>(s.arg1 & 0xFF));
    j.field("access", (s.arg1 & 0x100) ? "store" : "load");
}

}  // namespace

std::string stop_report_json(const GuestStop& s, const Context* context) {
    JsonWriter j;
    j.begin_object();
    j.field("reason", stop_reason_name(s.reason)).field("message", stop_reason_text(s.reason));
    j.field("pc", hex32(s.pc));
    switch (s.reason) {
        case StopReason::AddressError:
        case StopReason::MemoryFault: access_fields(j, s); break;
        case StopReason::IntegerOverflow:
        case StopReason::Trap: j.field("first_operand", hex64(s.arg0)).field("second_operand", hex64(s.arg1)); break;
        case StopReason::Break: j.field("code", static_cast<u32>(s.arg0)); break;
        case StopReason::UnboundSyscall: j.field("number", static_cast<s32>(s.arg0)); break;
        case StopReason::UnsupportedInstruction:
            if (s.arg0) j.field("word", hex32(s.arg0));
            if (s.arg1) j.field("detail", s.arg1);
            break;
        case StopReason::UnknownIndirectTarget: j.field("target", hex32(s.arg0)); break;
        case StopReason::HardwareAccess: access_fields(j, s); break;
        case StopReason::ReturnMismatch: j.field("expected", hex32(s.arg0)).field("actual", hex32(s.arg1)); break;
        case StopReason::TimeLimit: break;
    }
    if (s.text[0]) j.field("name", std::string_view(s.text));
    if (context) {
        j.key("registers").begin_object();
        j.field("note", "as of the last point where the stopping function wrote its registers back");
        j.key("gpr").begin_object();
        for (unsigned i = 0; i < 32; ++i) j.field(ee::gpr_name(i), hex64(context->gpr[i].lo));
        j.end_object();
        j.field("hi", hex64(context->hi.lo)).field("lo", hex64(context->lo.lo));
        j.field("hi1", hex64(context->hi.hi)).field("lo1", hex64(context->lo.hi));
        j.field("sa", context->sa).field("fcr31", hex32(context->fcr31));
        j.end_object();
    }
    j.end_object();
    return j.text();
}

}  // namespace p3fes::cpu
