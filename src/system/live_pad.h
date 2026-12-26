#pragma once
// Port 1's DualShock 2 as the host drives it (DESIGN.txt section 3, "pad"): the SDL thread stores the frame the
// keyboard and gamepad make, the EE thread's scePadRead answers from it, and the game's rumble requests go the other
// way, through atomics. The memory cards' lock is the one lock: the overlay's card jobs hold it while they change or
// read a card's folder, and the EE thread only tries it (libmc2's poll), so nothing here blocks the guest.

#include <atomic>
#include <mutex>

#include "ui/input_map.h"

namespace p3fes::system {

struct LivePad {
    std::atomic<u64> frame{input::kIdleFrame}; // input::pack_frame
    std::atomic<u32> rumble{0};                // small motor strength 0-0xFFFF in bits 0-15, large motor in bits 16-31
    std::atomic<u32> mode{0x41};               // the pad id the game selected: 0x41 digital, 0x73 analog
    std::atomic<u64> reads{0};
    std::atomic<u32> cards_changed{0}; // bit per changed slot, consumed by libmc2
    std::atomic<bool> offer_transfer{false}; // FES looked for original Persona 3 saves and found none
    std::mutex cards;                  // a card's folder is the overlay's or a libmc2 command's, never both at once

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
