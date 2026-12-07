#include "cpu/runtime.h"

#include <algorithm>
#include <atomic>

#include "recompiler/ps2_tables.h"

namespace p3fes::cpu {

namespace {

const FunctionEntry* g_table = nullptr;
size_t g_table_size = 0;
std::atomic<bool> g_stop_requested{false};
SyscallHandler g_syscall_handler = nullptr;

}  // namespace

void set_function_table(const FunctionEntry* entries, size_t count) {
    g_table = entries;
    g_table_size = count;
}

const FunctionEntry* function_table(size_t& count) {
    count = g_table_size;
    return g_table;
}

GuestFn lookup_function(u32 address) {
    const FunctionEntry* end = g_table + g_table_size;
    const FunctionEntry* it = std::lower_bound(g_table, end, address,
                                               [](const FunctionEntry& e, u32 a) { return e.address < a; });
    return it != end && it->address == address ? it->function : nullptr;
}

void stop_return_mismatch(u32 pc, u32 expected, u32 actual) {
    stop(StopReason::ReturnMismatch, pc, expected, actual);
}

void safe_point(Context& c, u32 pc) {
    if (g_stop_requested.load(std::memory_order_relaxed)) {
        c.pending_event = 0;
        stop(StopReason::TimeLimit, pc);
    }
    c.pending_event = 0;
}

void request_stop(Context& c) {
    g_stop_requested.store(true, std::memory_order_relaxed);
    __atomic_store_n(&c.pending_event, u8{1}, __ATOMIC_RELAXED);
}

void set_syscall_handler(SyscallHandler handler) { g_syscall_handler = handler; }

void syscall(Context& c, u32 pc) {
    const s32 number = static_cast<s32>(c.gpr[3].lo);
    if (g_syscall_handler && g_syscall_handler(c, number, pc)) return;
    stop(StopReason::UnboundSyscall, pc, static_cast<u64>(static_cast<s64>(number)), 0, ps2::syscall_name(number));
}

void hardware_access(u32 pc, u32 address, u32 size, bool store) {
    const auto reg = ps2::hardware_register(address);
    const std::string name = reg ? (reg->name.empty() ? reg->unit : reg->name) : std::string();
    stop(StopReason::HardwareAccess, pc, address, size | (store ? 0x100u : 0u), name);
}

u32 mfc0(Context& c, unsigned reg) {
    // Count runs from the guest clock, which does not exist yet: it counts up on every read so that code
    // waiting for it to advance finishes.
    if (reg == cop0reg::Count) c.cop0[reg] += 0x100;
    return c.cop0[reg & 31];
}

bool cop0_condition(Context&, u32 pc) { stop(StopReason::UnsupportedInstruction, pc, 0, 0, "bc0 (CPCOND0)"); }
bool vu0_condition(Context&, u32 pc) { stop(StopReason::UnsupportedInstruction, pc, 0, 0, "bc2 (VU0 busy)"); }

void stop_unsupported(u32 pc, u32 word, const char* name) {
    stop(StopReason::UnsupportedInstruction, pc, word, 0, name);
}

}  // namespace p3fes::cpu
