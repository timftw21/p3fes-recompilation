#pragma once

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
    static void write_lock(u32 raster, u32 mode);
    static u32 write_unlock(u32 raster);
    u32 millihz = 0;
    u64 outputs = 0;
    bool show_tick = true; // original cadence or no separate display step was possible
    u32 sample_page = UINT32_MAX; // display camera's draw page during this tick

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
