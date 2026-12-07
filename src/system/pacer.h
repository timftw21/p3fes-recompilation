#pragma once
// Frame pacing in play (DESIGN.txt section 3, "Frame pacing"): the virtual NTSC display's vertical blanks follow the
// host clock. The kernel calls vblank() on the EE thread each time the virtual clock reaches a VBLANK start (before
// the interrupt is raised). When the host is ahead of that blank's time the EE thread sleeps until it; when it is
// behind it runs on without sleeping, and when it is more than a whole blank behind a hitch is recorded and the
// schedule restarts from now: the guest never sees a burst of blanks to catch up. Opening the overlay parks the EE
// thread at the next blank, and the schedule restarts when it resumes, so the guest's clock does not see the
// time that passed. Headless and benchmark runs have no pacer: their clock is exactly the virtual one.
//
// Nothing here allocates, logs or takes a lock on the EE thread's normal path.

#include <atomic>
#include <condition_variable>
#include <mutex>

#include "common/bytes.h"

namespace p3fes::system {

// A host clock for the pacer: nanoseconds from any fixed point, and a sleep until one. The test double in
// `run --selftest play` stands in for it.
class PacerClock {
public:
    virtual ~PacerClock() = default;
    virtual u64 now_ns() = 0;
    virtual void sleep_until_ns(u64 deadline) = 0; // returns at or after the deadline
};

// steady_clock and a high-resolution waitable timer (a spin for the last stretch).
PacerClock& host_pacer_clock();

// The kernel's hook (KernelOptions::vblank_hook).
class VblankHook {
public:
    virtual ~VblankHook() = default;
    virtual void vblank(u64 field) = 0;
};

struct PacerSample {
    float ee_ms = 0;   // host time the guest ran since the previous blank (the sleep and the pause excluded)
    float late_ms = 0; // how far behind its time the blank was delivered (0: on time)
    bool hitch = false;
};

class FramePacer final : public VblankHook {
public:
    explicit FramePacer(PacerClock& clock = host_pacer_clock());

    void vblank(u64 field) override; // EE thread

    // From any thread.
    void set_paused(bool paused);
    bool parked() const { return parked_.load(); } // the EE thread waits in a pause
    void shutdown();                               // wake the EE thread for good: later blanks are not paced

    // Counters and the last blank's numbers, readable from any thread.
    u64 vblanks() const { return vblanks_.load(); }
    u64 hitches() const { return hitches_.load(); }
    PacerSample last() const { return {last_ee_ms_.load(), last_late_ms_.load(), last_hitch_.load()}; }
    // The blank count and host times (ns) of the first and the latest paced blank, for the measured rate.
    struct Span {
        u64 first_field = 0, last_field = 0, first_ns = 0, last_ns = 0;
    };
    Span span() const;
    double max_late_ms() const { return max_late_ms_.load(); }
    u64 paused_ns() const { return paused_ns_.load(); }

private:
    u64 deadline_for(u64 field) const;
    PacerClock& clock_;
    // The schedule: blank `anchor_field_` is due at `anchor_ns_`.
    u64 anchor_field_ = 0, anchor_ns_ = 0, resumed_ns_ = 0;
    bool started_ = false;
    std::atomic<bool> pause_{false}, parked_{false}, stop_{false};
    std::mutex mutex_;
    std::condition_variable wake_;
    std::atomic<u64> vblanks_{0}, hitches_{0}, paused_ns_{0};
    std::atomic<float> last_ee_ms_{0}, last_late_ms_{0};
    std::atomic<bool> last_hitch_{false};
    std::atomic<double> max_late_ms_{0};
    std::atomic<u64> first_field_{0}, last_field_{0}, first_ns_{0}, last_ns_{0};
    std::atomic<bool> have_first_{false};
};

} // namespace p3fes::system
