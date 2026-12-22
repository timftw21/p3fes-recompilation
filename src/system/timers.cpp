// The EE timers T0-T3 as a view of the guest clock (DESIGN.txt section 2, "system registers"; rules K-TIMER in
// knowledge/kernel_semantics.md). Nothing here counts: a counter read is arithmetic on the virtual clock, in the
// units the timer's MODE selects, and MODE, COUNT, COMP and HOLD stores are recorded. A mode that asks for more
// than that (a compare interrupt, zero return, gating, or an overflow interrupt on a timer the game does not use
// that way) stops the run with HardwareReached, naming the register.

#include <utility>

#include "recompiler/ps2_tables.h"
#include "system/kernel.h"

namespace p3fes::system {

namespace {

// MODE bits (ps2tek, EE timers; recalled, UNVERIFIED as a table): CLKS 0-1, GATE 2, GATS 3, GATM 4-5, ZRET 6,
// CUE 7, CMPE 8, OVFE 9, EQUF 10, OVFF 11.
constexpr u32 kClks = 3, kGate = 1u << 2, kZret = 1u << 6, kCue = 1u << 7, kCmpe = 1u << 8, kOvfe = 1u << 9,
              kOvff = 1u << 11, kModeMask = 0x3FF;

// One HBLANK is one of the 262.5 lines of the virtual NTSC field (kernel.cpp: a field lasts 24,600,576 / 5 EE cycles).
constexpr u64 kHblankNumerator = 525 * 5, kHblankDenominator = 2 * 24'600'576;

// Timer ticks elapsed after `t` EE cycles of virtual time, for a CLKS value.
s64 ticks_at(u32 clks, u64 t) {
    switch (clks & kClks) {
    case 0: return static_cast<s64>(t / 2);  // the bus clock is half the EE clock
    case 1: return static_cast<s64>(t / 32);
    case 2: return static_cast<s64>(t / 512);
    default: return static_cast<s64>(static_cast<unsigned __int128>(t) * kHblankNumerator / kHblankDenominator);
    }
}

// The first EE cycle at which ticks_at(clks, t) reaches `tick`.
u64 time_of_tick(u32 clks, s64 tick) {
    if (tick <= 0) return 0;
    const u64 n = static_cast<u64>(tick);
    switch (clks & kClks) {
    case 0: return n * 2;
    case 1: return n * 32;
    case 2: return n * 512;
    default: {
        const unsigned __int128 numerator = static_cast<unsigned __int128>(n) * kHblankDenominator;
        return static_cast<u64>((numerator + kHblankNumerator - 1) / kHblankNumerator);
    }
    }
}

s64 total_ticks(const TimerState& t, u64 now) {
    return (t.mode & kCue) ? ticks_at(t.mode, now) + t.offset : t.frozen;
}

// The timer a register address belongs to and the register's offset in its block, or false.
bool decode(u32 address, size_t& index, u32& reg) {
    address &= 0x1FFF'FFFF; // kseg0 and kseg1 mirrors
    if (address < 0x1000'0000 || address >= 0x1000'2000) return false;
    const u32 relative = address - 0x1000'0000;
    index = relative >> 11;
    reg = relative & 0x7FF;
    return reg == 0x00 || reg == 0x10 || reg == 0x20 || (reg == 0x30 && index < 2);
}

} // namespace

// Looks at the counter: an overflow since the last look sets the overflow flag (MODE bit 11).
void Kernel::timer_sync(TimerState& t, u64 at) {
    const s64 epoch = total_ticks(t, at) >> 16;
    if (epoch > t.seen_epoch) t.overflow_flag = true;
    t.seen_epoch = epoch;
}

// Schedules the next overflow interrupt when the timer counts with OVFE set; any pending one is made stale.
void Kernel::timer_reschedule(size_t index) {
    TimerState& t = timers[index];
    cancel_native(&Kernel::timer_overflow_event, index);
    ++t.generation;
    if (!(t.mode & kCue) || !(t.mode & kOvfe)) return;
    const u64 at = now();
    const s64 next = ((total_ticks(t, at) >> 16) + 1) << 16; // the total at which the counter wraps
    const u64 when = std::max(time_of_tick(t.mode, next - t.offset), at + 1);
    schedule_native(when, &Kernel::timer_overflow_event, index, t.generation);
}

void Kernel::timer_overflow_event(u64 index, u64 generation) {
    Kernel& k = *running_kernel();
    TimerState& t = k.timers[index];
    if (t.generation != generation) return;
    k.timer_sync(t, k.now());
    ++t.overflow_interrupts;
    k.raise_intc(intc::Timer0 + static_cast<u32>(index));
    k.timer_reschedule(index);
}

u32 Kernel::timer_read(u32 address, u32 pc) {
    size_t index = 0;
    u32 reg = 0;
    if (!decode(address, index, reg)) cpu::hardware_access(pc, address, 4, false);
    TimerState& t = timers[index];
    ++t.loads;
    const u64 at = now();
    timer_sync(t, at);
    switch (reg) {
    case 0x00: return static_cast<u32>(total_ticks(t, at)) & 0xFFFF; // K-TIMER-COUNT
    case 0x10: return (t.mode & kModeMask) | (t.overflow_flag ? kOvff : 0); // EQUF is never set (K-TIMER-MODE)
    case 0x20: return t.comp & 0xFFFF;
    default:
        if (index >= 2) cpu::hardware_access(pc, address, 4, false); // only T0 and T1 have HOLD
        return t.hold & 0xFFFF;
    }
}

void Kernel::timer_write(u32 address, u32 value, u32 pc) {
    size_t index = 0;
    u32 reg = 0;
    if (!decode(address, index, reg)) cpu::hardware_access(pc, address, 4, true);
    TimerState& t = timers[index];
    ++t.stores;
    const u64 at = now();
    timer_sync(t, at);
    switch (reg) {
    case 0x00: { // COUNT: later reads continue from the stored value
        // The first store to timer 0 also adds the time the console's IOP takes to boot (K-TIMER-SEED).
        const u32 boot = index == 0 ? std::exchange(options_.timer_boot_ticks, 0) : 0;
        const s64 v = (value + boot) & 0xFFFF;
        if (t.mode & kCue)
            t.offset = v - ticks_at(t.mode, at);
        else
            t.frozen = v;
        t.seen_epoch = 0;
        timer_reschedule(index);
        return;
    }
    case 0x10: {
        // What the timer would have to do and is not modelled stops the run: gating, zero return, a compare
        // interrupt, and an overflow interrupt on a timer the game does not use that way.
        const bool overflow_allowed = (options_.timer_overflow_interrupts >> index) & 1u;
        if ((value & (kGate | kZret | kCmpe)) || ((value & kOvfe) && !overflow_allowed))
            cpu::hardware_access(pc, address, 4, true);
        // The flags clear when 1 is written (OVFF; EQUF is never set); the other bits are stored.
        if (value & kOvff) t.overflow_flag = false;
        const s64 total = total_ticks(t, at);
        const u32 mode = value & kModeMask;
        t.mode = mode;
        if (mode & kCue)
            t.offset = total - ticks_at(mode, at); // continues from the same count in the new units
        else
            t.frozen = total;
        timer_reschedule(index);
        return;
    }
    case 0x20: // COMP: recorded (the boot path stores zero; it matters only with CMPE or ZRET, which stop)
        t.comp = value & 0xFFFF;
        return;
    default:
        if (index >= 2) cpu::hardware_access(pc, address, 4, true);
        t.hold = value & 0xFFFF; // HOLD: recorded (nothing ever latches it: gating stops)
        return;
    }
}

u32 Kernel::on_timer_load(cpu::Context&, u32 pc, u32 address) { return running_kernel()->timer_read(address, pc); }
void Kernel::on_timer_store(cpu::Context&, u32 pc, u32 address, u32 value) {
    running_kernel()->timer_write(address, value, pc);
}

} // namespace p3fes::system
