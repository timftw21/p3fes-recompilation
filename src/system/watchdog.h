#pragma once
// A watchdog on the host clock (DESIGN.txt section 8: on a hang it dumps every guest thread). The virtual clock
// cannot end a run that never gets back to the kernel, or one that idles for ever; the host clock can. When the
// time is up the watchdog asks the EE to stop. Function entries, loop back-edges and the scheduler check
// the request. The run ends with a TimeLimit stop whose report lists the threads.

#include <atomic>
#include <chrono>
#include <thread>

#include "cpu/runtime.h"

namespace p3fes::system {

class Watchdog {
public:
    explicit Watchdog(double seconds) {
        if (!(seconds > 0)) return;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        thread_ = std::thread([this, deadline] {
            while (!finished_ && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            if (finished_.exchange(true)) return;
            fired_ = true;
            cpu::request_stop();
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
