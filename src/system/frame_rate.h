#pragma once

#include <array>
#include <memory>

#include "common/json.h"
#include "cpu/runtime.h"

namespace p3fes::system {

class Services;

// The simulation commits on NTSC ticks. Additional frames integrate motion for the elapsed part of
// a tick, run the game's draw tasks and leave the next tick's starting state intact.
class FrameRate {
public:
    void install(const Services& s);
    void remove();
    void report(JsonWriter& out) const;
    // Aligned word as it was at the beginning of the active display step.
    static u32 previous_word(u32 address);
    static void write_lock(u32 raster, u32 mode);
    static u32 write_unlock(u32 raster);
    u32 millihz = 0;
    u64 outputs = 0;
    bool show_tick = true; // original cadence or no separate display step was possible
    u32 sample_page = UINT32_MAX; // display camera's draw page during this tick
    // The game submits these clocks after the portrait draw, for the following tick.
    struct Portrait {
        u64 tick = 0;
        u16 flags = 0, age = 0;
        bool entering = false;

        void sample(u32 slot, float fraction) const;
    };
    std::array<Portrait, 3> portraits{};

    // These layers draw before their controllers. Remember just the inputs
    // used by the last committed draw, never geometry or a rendered image.
    struct MenuSprite {
        u32 caller, address, bank, index;
        float x, y;
        u8 fade;
    };
    std::array<MenuSprite, 512> sprites;
    u32 sprite_count = 0;
    u64 sprite_tick = 0;
    struct StatusFade {
        u64 tick;
        u32 task;
        float start;
    };
    std::array<StatusFade, 2> status_fades{};

private:
    static void begin(cpu::Context& c);
    bool draw_step(const cpu::Context& c, float fraction);
    u32 remainder_ = 0;
    u64 last_ = 0, movies_ = 0, deferred_ = 0;
    u32 deferred_pc_ = 0, deferred_task_ = 0;
    struct Journal;
    std::shared_ptr<Journal> journal_;
};

} // namespace p3fes::system
