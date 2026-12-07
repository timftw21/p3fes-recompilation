#pragma once
// A watchdog on the host clock (DESIGN.txt section 8: on a hang it dumps every guest thread). The virtual clock
// cannot end a run that never gets back to the kernel, or one that idles for ever; the host clock can. When the
// time is up the watchdog asks the running context to stop (the request is looked at by every function entry
// that was flagged, every safe point's slow path, which each loop reaches within one budget, and the scheduler
// each time round), and the run ends with a TimeLimit stop whose report lists the threads.

#include <atomic>
#include <chrono>
#include <thread>

#include "system/kernel.h"

namespace p3fes::system {

class Watchdog {
public:
    Watchdog(Kernel& kernel, double seconds) {
        if (seconds <= 0) return;
        thread_ = std::thread([this, &kernel, seconds] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
            while (!finished_ && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            if (finished_) return;
            fired_ = true;
            cpu::request_stop();
            if (cpu::Context* running = kernel.running_context()) cpu::request_stop(*running);
        });
    }
    ~Watchdog() { finish(); }
    Watchdog(const Watchdog&) = delete;
    Watchdog& operator=(const Watchdog&) = delete;

    void finish() {
        finished_ = true;
        if (thread_.joinable()) thread_.join();
    }
    bool fired() const { return fired_; }

private:
    std::atomic<bool> finished_{false}, fired_{false};
    std::thread thread_;
};

} // namespace p3fes::system
