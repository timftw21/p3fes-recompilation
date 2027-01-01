#include "cpu/runtime.h"

#include <algorithm>

#include "recompiler/ps2_tables.h"

namespace p3fes::cpu {

namespace {

const FunctionEntry* g_table = nullptr;
size_t g_table_size = 0;
// The EE repeatedly calls the same few callbacks through pointers. Cache only verified table entries.
std::array<const FunctionEntry*, 512> g_recent{};
SyscallHandler g_syscall_handler = nullptr;
SafePointHandler g_safe_point_handler = nullptr;
CountHandler g_count_handler = nullptr;
TimerLoadHandler g_timer_load = nullptr;
TimerStoreHandler g_timer_store = nullptr;
HardwareLoadHandler g_hardware_load = nullptr;
HardwareStoreHandler g_hardware_store = nullptr;
Cop0ConditionHandler g_cop0_condition = nullptr;

}  // namespace

[[noreturn]] void full_tick_required(u32 pc) { throw FullTickRequired{pc}; }
[[noreturn]] void unknown_target(u32 pc, u32 target) { stop(StopReason::UnknownIndirectTarget, pc, target); }

bool g_stop_requested = false;
CallTraceHandler g_call_trace = nullptr;
GuestFn g_frame_hook = nullptr;
StoreHook g_store_hook = nullptr;
const u32* g_saved_blocks = nullptr;
float g_frame_fraction = 0;
void set_call_trace(CallTraceHandler handler) { g_call_trace = handler; }

void set_function_table(const FunctionEntry* entries, size_t count) {
    g_recent.fill(nullptr);
    g_table = entries;
    g_table_size = count;
}

const FunctionEntry* function_table(size_t& count) {
    count = g_table_size;
    return g_table;
}

GuestFn lookup_function(u32 address) {
    if (!g_table_size) return nullptr;
    auto& recent = g_recent[((address >> 3) ^ (address >> 12)) & (g_recent.size() - 1)];
    if (recent && recent->address == address) return recent->function;
    const FunctionEntry* end = g_table + g_table_size;
    const FunctionEntry* it = std::lower_bound(g_table, end, address,
                                               [](const FunctionEntry& e, u32 a) { return e.address < a; });
    if (it == end || it->address != address) return nullptr;
    recent = it;
    return it->function;
}

u32 function_containing(u32 pc) {
    if (!g_table_size) return 0;
    const FunctionEntry* end = g_table + g_table_size;
    const FunctionEntry* it = std::upper_bound(g_table, end, pc,
                                               [](u32 a, const FunctionEntry& e) { return a < e.address; });
    while (it != g_table) {
        --it;
        if (it->end) return pc < it->end ? it->address : 0;
    }
    return 0;
}

void stop_return_mismatch(u32 pc, u32 expected, u32 actual) {
    stop(StopReason::ReturnMismatch, pc, expected, actual);
}

void set_safe_point_handler(SafePointHandler handler) { g_safe_point_handler = handler; }

void safe_point(Context& c, u32 pc) {
    require_full_tick(pc);
    if (g_safe_point_handler) {
        g_safe_point_handler(c, pc);
        return;
    }
    // No kernel: only a requested stop matters, and nothing else needs the budget.
    c.budget = kUnlimitedBudget;
    if (stop_requested()) stop(StopReason::TimeLimit, pc);
}

void request_stop() { __atomic_store_n(&g_stop_requested, true, __ATOMIC_RELAXED); }

void clear_stop_request() { __atomic_store_n(&g_stop_requested, false, __ATOMIC_RELAXED); }

void set_syscall_handler(SyscallHandler handler) { g_syscall_handler = handler; }

void syscall(Context& c, u32 pc) {
    const s32 number = static_cast<s32>(c.gpr[3].lo);
    if (g_syscall_handler && g_syscall_handler(c, number, pc)) return;
    GuestStop s(StopReason::UnboundKernelCall, pc, static_cast<u64>(static_cast<s64>(number)), 0,
                ps2::syscall_name(number));
    s.function = function_containing(pc);
    s.caller = static_cast<u32>(c.gpr[31].lo);
    throw s;
}

void hardware_access(u32 pc, u32 address, u32 size, bool store) {
    const auto reg = ps2::hardware_register(address);
    const std::string name = reg ? (reg->name.empty() ? reg->unit : reg->name) : std::string();
    GuestStop s(StopReason::HardwareReached, pc, address, size | (store ? 0x100u : 0u), name);
    s.function = function_containing(pc);
    throw s;
}

void set_timer_handlers(TimerLoadHandler load, TimerStoreHandler store) {
    g_timer_load = load;
    g_timer_store = store;
}

u32 timer_load(Context& c, u32 pc, u32 address) {
    if (g_timer_load) return g_timer_load(c, pc, address);
    hardware_access(pc, address, 4, false);
}

void timer_store(Context& c, u32 pc, u32 address, u32 value) {
    require_full_tick(pc);
    if (g_timer_store) return g_timer_store(c, pc, address, value);
    hardware_access(pc, address, 4, true);
}

void set_hardware_handlers(HardwareLoadHandler load, HardwareStoreHandler store) {
    g_hardware_load = load;
    g_hardware_store = store;
}

u32 hw_load32(Context& c, u32 pc, u32 address) {
    if (g_hardware_load) return static_cast<u32>(g_hardware_load(c, pc, address, 4));
    hardware_access(pc, address, 4, false);
}

u64 hw_load64(Context& c, u32 pc, u32 address) {
    if (g_hardware_load) return g_hardware_load(c, pc, address, 8);
    hardware_access(pc, address, 8, false);
}

void hw_store32(Context& c, u32 pc, u32 address, u32 value) {
    if (g_hardware_store) return g_hardware_store(c, pc, address, 4, value);
    hardware_access(pc, address, 4, true);
}

void hw_store64(Context& c, u32 pc, u32 address, u64 value) {
    require_full_tick(pc);
    if (g_hardware_store) return g_hardware_store(c, pc, address, 8, value);
    hardware_access(pc, address, 8, true);
}

void unbound_function(Context& c, u32 address, const char* name) {
    GuestStop s(StopReason::UnboundFunction, 0, address, 0, name);
    s.function = address;
    s.caller = static_cast<u32>(c.gpr[31].lo);
    throw s;
}

void set_count_handler(CountHandler handler) { g_count_handler = handler; }

u32 mfc0(Context& c, unsigned reg, u32 pc, u32 word) {
    if (reg == cop0reg::Count) {
        if (g_count_handler) return g_count_handler(c);
        // No guest clock: count up on every read so that code waiting for it to advance finishes.
        c.cop0[reg] += 0x100;
    } else if (reg != cop0reg::Status && reg != cop0reg::TagLo && reg != cop0reg::Wired) {
        stop(StopReason::UnsupportedInstruction, pc, word, reg, std::format("mfc0 register {} outside the kernel binding", reg));
    }
    return c.cop0[reg];
}

void mtc0_write(Context& c, u32 pc, unsigned reg, u32 value, u32 word) {
    constexpr u32 kCoprocessorUsable = 0xF000'0000u;
    // EE Core User's Manual, Wired. The SDK rebuilds the TLB on exit. The native
    // map is fixed, but the six-bit boundary and Random reset still take effect.
    if (reg == cop0reg::Wired && (value & 63) < 48) {
        c.cop0[cop0reg::Wired] = value & 63;
        c.cop0[cop0reg::Random] = 47;
        return;
    }
    if (reg == cop0reg::Status) {
        const u32 old = c.cop0[cop0reg::Status];
        if (((old ^ value) & ~kCoprocessorUsable) == 0) {
            c.cop0[cop0reg::Status] = value;
            return;
        }
        stop(StopReason::UnsupportedInstruction, pc, word, reg,
             std::format("mtc0 Status from 0x{:08x} to 0x{:08x} changes more than CU0-CU3", old, value));
    }
    stop(StopReason::UnsupportedInstruction, pc, word, reg, std::format("mtc0 register {} outside the kernel binding", reg));
}

void set_cop0_condition_handler(Cop0ConditionHandler handler) { g_cop0_condition = handler; }

bool cop0_condition(Context& c, u32 pc) {
    if (g_cop0_condition) return g_cop0_condition(c, pc);
    stop(StopReason::UnsupportedInstruction, pc, 0, 0, "bc0 (CPCOND0)");
}

void stop_unsupported(u32 pc, u32 word, const char* name) {
    stop(StopReason::UnsupportedInstruction, pc, word, 0, name);
}

}  // namespace p3fes::cpu
