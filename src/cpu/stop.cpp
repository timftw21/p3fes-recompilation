#include "cpu/stop.h"

#include "common/json.h"
#include "cpu/ps2float.h"
#include "cpu/runtime.h"
#include "recompiler/r5900.h"

namespace p3fes::cpu {

const char* stop_reason_name(StopReason reason) {
    switch (reason) {
        case StopReason::AddressError: return "address_error";
        case StopReason::IntegerOverflow: return "integer_overflow";
        case StopReason::Trap: return "trap";
        case StopReason::Break: return "break";
        case StopReason::UnboundKernelCall: return "unbound_kernel_call";
        case StopReason::UnboundFunction: return "unbound_function";
        case StopReason::UnsupportedInstruction: return "unsupported_instruction";
        case StopReason::UnknownIndirectTarget: return "unknown_indirect_target";
        case StopReason::HardwareReached: return "hardware_reached";
        case StopReason::IopReached: return "iop_reached";
        case StopReason::ReturnMismatch: return "return_mismatch";
        case StopReason::MemoryFault: return "memory_fault";
        case StopReason::StackOverflow: return "stack_overflow";
        case StopReason::TimeLimit: return "time_limit";
        case StopReason::Exit: return "exit";
        case StopReason::LoadExecPS2: return "load_exec_ps2";
        case StopReason::Deadlock: return "deadlock";
        case StopReason::KernelError: return "kernel_error";
        case StopReason::HostError: return "host_error";
        case StopReason::Frames: return "frames";
        case StopReason::OpaqueTransfer: return "opaque_transfer";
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
        case StopReason::UnboundKernelCall:
            return "the guest made a kernel call that no native kernel call is bound to";
        case StopReason::UnboundFunction:
            return "the guest called a library function that reaches the hardware or the IOP and has no binding yet";
        case StopReason::UnsupportedInstruction:
            return "the guest used an instruction or register the runtime does not implement";
        case StopReason::UnknownIndirectTarget:
            return "an indirect jump or call went to an address that is not a verified target";
        case StopReason::HardwareReached:
            return "the guest accessed a hardware register outside every bound function";
        case StopReason::IopReached:
            return "the guest reached the IOP (a SIF RPC or SIF kernel call) with nothing bound above it";
        case StopReason::ReturnMismatch:
            return "a function returned to an address other than the one its caller expects";
        case StopReason::MemoryFault: return "the guest accessed an address that is not mapped";
        case StopReason::StackOverflow: return "a guest thread used up its host stack";
        case StopReason::TimeLimit: return "the run reached its time limit";
        case StopReason::Exit: return "the program exited";
        case StopReason::LoadExecPS2: return "the program asked the kernel to load and run another executable";
        case StopReason::Deadlock: return "every thread waits and nothing is left that could wake one";
        case StopReason::KernelError: return "the guest made a kernel call the real kernel would not survive";
        case StopReason::HostError: return "native code raised an exception while the guest was running";
        case StopReason::Frames: return "the run presented the number of frames it was asked for";
        case StopReason::OpaqueTransfer: return "a transfer of GS packets whose builder is not bound";
    }
    return "";
}

namespace {
ExecutionPoint g_point;
}  // namespace

void set_execution_point(const ExecutionPoint& point) { g_point = point; }
const ExecutionPoint& execution_point() { return g_point; }

GuestStop::GuestStop(StopReason r, u32 p, u64 a0, u64 a1, std::string_view t)
    : reason(r), pc(p), arg0(a0), arg1(a1), text{}, thread(g_point.thread), where(g_point.where),
      detail(g_point.detail) {
    const size_t n = std::min(t.size(), sizeof(text) - 1);
    if (n) std::memcpy(text, t.data(), n);
}

void stop(StopReason reason, u32 pc, u64 arg0, u64 arg1, std::string_view text) {
    GuestStop s(reason, pc, arg0, arg1, text);
    s.function = function_containing(pc);
    throw s;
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
    j.field("address", hex32(s.arg0));
    if (s.arg1 & 0xFF) j.field("size", static_cast<u32>(s.arg1 & 0xFF));
    else j.key("size").null();
    j.field("access", (s.arg1 & 0x100) ? "store" : "load");
}

const char* where_name(StopWhere w) {
    switch (w) {
        case StopWhere::None: return "none";
        case StopWhere::Thread: return "thread";
        case StopWhere::InterruptHandler: return "interrupt_handler";
        case StopWhere::Scheduler: return "scheduler";
    }
    return "none";
}

}  // namespace

std::string stop_report_json(const GuestStop& s, const Context* context) {
    JsonWriter j;
    j.begin_object();
    j.field("reason", stop_reason_name(s.reason)).field("message", stop_reason_text(s.reason));
    if (s.pc) j.field("pc", hex32(s.pc));
    else j.key("pc").null();
    j.field("location", s.pc ? "instruction" : s.function ? "function_only" : "unknown");
    switch (s.reason) {
        case StopReason::AddressError:
        case StopReason::MemoryFault: access_fields(j, s); break;
        case StopReason::IntegerOverflow:
        case StopReason::Trap: j.field("first_operand", hex64(s.arg0)).field("second_operand", hex64(s.arg1)); break;
        case StopReason::Break: j.field("code", static_cast<u32>(s.arg0)); break;
        case StopReason::UnboundKernelCall: j.field("number", static_cast<s32>(s.arg0)); break;
        case StopReason::UnboundFunction: j.field("function_address", hex32(s.arg0)); break;
        case StopReason::UnsupportedInstruction:
            if (s.arg0) j.field("word", hex32(s.arg0));
            if (s.arg1) j.field("detail", s.arg1);
            break;
        case StopReason::UnknownIndirectTarget:
            j.field("target", hex32(s.arg0));
            if (s.target_bytes) j.field("target_bytes", hex(*s.target_bytes));
            else j.field("target_bytes_status", s.target_unreadable ? "unreadable" : "not_captured");
            break;
        case StopReason::HardwareReached: access_fields(j, s); break;
        case StopReason::IopReached:
            j.field("server_id", hex32(s.arg0));
            if (static_cast<u32>(s.arg1) == 0xFFFF'FFFFu) j.field("function_number", "none (a bind or a kernel call)");
            else j.field("function_number", static_cast<u32>(s.arg1));
            break;
        case StopReason::ReturnMismatch: j.field("expected", hex32(s.arg0)).field("actual", hex32(s.arg1)); break;
        case StopReason::StackOverflow:
            j.field("host_address", hex64(s.arg0)).field("host_stack_bytes", s.arg1);
            break;
        case StopReason::Exit: j.field("status", static_cast<s32>(s.arg0)); break;
        case StopReason::LoadExecPS2: j.field("argument_count", s.arg0); break;
        case StopReason::TimeLimit:
        case StopReason::Deadlock:
        case StopReason::KernelError:
        case StopReason::HostError: break;
        case StopReason::Frames: j.field("presents", s.arg0).field("frame_limit", s.arg1); break;
        case StopReason::OpaqueTransfer:
            j.field("packets_address", hex32(static_cast<u32>(s.arg0))).field("quadwords", static_cast<u32>(s.arg1));
            j.field("path", (s.arg1 >> 32) & 1 ? "GIF" : "VIF1");
            j.field("stopped_at", (s.arg1 >> 33) & 1 ? "a packet builder (nothing is sent yet)" : "a transfer");
            break;
    }
    if (s.text[0]) {
        const bool names_register = s.reason == StopReason::HardwareReached;
        j.field(names_register ? "register" : "name", std::string_view(s.text));
    }
    if (s.function) j.field("function", hex32(s.function));
    if (s.caller) {
        j.field("caller", hex32(s.caller));
        if (s.caller >= 8 && !(s.caller & 3)) j.field("possible_call_site", hex32(s.caller - 8));
    }
    if (s.where != StopWhere::None) {
        j.field("thread", s.thread).field("running_in", where_name(s.where));
        if (s.where == StopWhere::InterruptHandler) j.field("handler_cause", s.detail);
    }
    if (context) {
        j.key("registers").begin_object();
        j.field("note", "Last saved context. Local values may be newer and unused flags may be omitted.");
        j.key("gpr").begin_object();
        for (unsigned i = 0; i < 32; ++i) j.field(ee::gpr_name(i), hex64(context->gpr[i].lo));
        j.end_object();
        j.key("gpr_upper").begin_object();
        for (unsigned i = 0; i < 32; ++i) j.field(ee::gpr_name(i), hex64(context->gpr[i].hi));
        j.end_object();
        j.field("hi", hex64(context->hi.lo)).field("lo", hex64(context->lo.lo));
        j.field("hi1", hex64(context->hi.hi)).field("lo1", hex64(context->lo.hi));
        j.field("sa", context->sa).field("fcr31", hex32(context->fcr31));
        j.field("cfc1_31_from_saved_flags", hex32(fpu::cfc1(31, context->fcr31)));
        const auto words = [&](const auto& values) {
            j.begin_array();
            for (const auto v : values) j.value(hex32(v));
            j.end_array();
        };
        j.key("cop0"); words(context->cop0);
        j.key("fpr"); words(context->fpr);
        j.field("fpu_acc", hex32(context->fpu_acc)).field("fpu_acc_overflow", context->fpu_acc_overflow != 0);
        j.key("vf").begin_array();
        for (const auto& lanes : context->vf) words(lanes);
        j.end_array();
        j.key("vi"); words(context->vi);
        j.key("vu_acc"); words(context->vu_acc);
        j.field("vu_acc_overflow_mask", hex32(context->vu_acc_overflow));
        j.field("vu_q", hex32(context->vu_q)).field("vu_i", hex32(context->vu_i)).field("vu_r", hex32(context->vu_r));
        j.field("vu_mac", hex32(context->vu_mac)).field("vu_status", hex32(context->vu_status));
        j.field("vu_clip", hex32(context->vu_clip)).field("vu_cmsar0", hex32(context->vu_cmsar0));
        j.end_object();
    } else j.key("registers").null();
    j.end_object();
    return j.text();
}

}  // namespace p3fes::cpu
