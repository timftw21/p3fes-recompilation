#pragma once
// Port 1's DualShock 2 as the host drives it (DESIGN.txt section 3, "pad"): the SDL thread stores the frame the
// keyboard and gamepad make, the EE thread's scePadRead answers from it, and the game's rumble requests go the other
// way. Two atomics, no lock: nothing here allocates or blocks.

#include <atomic>

#include "ui/input_map.h"

namespace p3fes::system {

struct LivePad {
    std::atomic<u64> frame{input::kIdleFrame}; // input::pack_frame
    std::atomic<u32> rumble{0};                // small motor strength 0-0xFFFF in bits 0-15, large motor in bits 16-31
    std::atomic<u32> mode{0x41};               // the pad id the game selected: 0x41 digital, 0x73 analog
    std::atomic<u64> reads{0};
    std::atomic<u32> cards_changed{0}; // the overlay changed a memory card: libmc2 sees "media changed"

    void store_frame(const input::PadFrame& f) { frame.store(input::pack_frame(f), std::memory_order_relaxed); }
    void store_rumble(input::Rumble r) {
        rumble.store(static_cast<u32>(r.small_motor) | static_cast<u32>(r.large_motor) << 16,
                     std::memory_order_relaxed);
    }
    input::Rumble load_rumble() const {
        const u32 v = rumble.load(std::memory_order_relaxed);
        return {static_cast<u16>(v & 0xFFFF), static_cast<u16>(v >> 16)};
    }
};

} // namespace p3fes::system
