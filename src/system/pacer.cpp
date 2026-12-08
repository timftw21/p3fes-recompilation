#include "system/pacer.h"

#include <algorithm>
#include <chrono>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif

namespace p3fes::system {

namespace {

class HostClock final : public PacerClock {
public:
    HostClock() {
#ifdef _WIN32
        timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer_) timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
#endif
    }
    ~HostClock() override {
#ifdef _WIN32
        if (timer_) CloseHandle(timer_);
#endif
    }
    u64 now_ns() override {
        return static_cast<u64>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count());
    }
    void sleep_until_ns(u64 deadline) override {
        constexpr u64 kSpin = 300'000; // the timer's accuracy is about half a millisecond: spin the last stretch
        for (;;) {
            const u64 now = now_ns();
            if (now >= deadline) return;
            const u64 left = deadline - now;
#ifdef _WIN32
            if (timer_ && left > kSpin + 200'000) {
                LARGE_INTEGER due;
                due.QuadPart = -static_cast<LONGLONG>((left - kSpin) / 100); // relative, in 100 ns units
                if (SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) {
                    WaitForSingleObject(timer_, INFINITE);
                    continue;
                }
            }
#endif
            if (left > kSpin)
                std::this_thread::sleep_for(std::chrono::nanoseconds(left - kSpin));
            else
                std::this_thread::yield();
        }
    }

private:
#ifdef _WIN32
    HANDLE timer_ = nullptr;
#endif
};

} // namespace

PacerClock& host_pacer_clock() {
    static HostClock clock; // used by the EE thread only
    return clock;
}

FramePacer::FramePacer(PacerClock& clock) : clock_(clock) {}

u64 FramePacer::deadline_for(u64 field) const {
    const u64 n = field - anchor_field_;
    // n * 1001/60000 s in nanoseconds, without overflow for any run that fits in 63 bits
    const unsigned __int128 ns = static_cast<unsigned __int128>(n) * 1001u * 1'000'000'000u / 60'000u;
    return anchor_ns_ + static_cast<u64>(ns);
}

void FramePacer::vblank(u64 field) {
    if (stop_.load(std::memory_order_relaxed)) return;
    u64 now = clock_.now_ns();
    if (!started_) {
        started_ = true;
        anchor_field_ = field;
        anchor_ns_ = now;
        resumed_ns_ = now;
    }
    // The time the guest ran since the last blank returned (the sleep and any pause are before resumed_ns_).
    const float ee_ms = static_cast<float>(static_cast<double>(now - std::min(now, resumed_ns_)) / 1e6);

    if (pause_.load(std::memory_order_acquire)) {
        std::unique_lock lock(mutex_);
        parked_.store(true);
        const u64 began = clock_.now_ns();
        wake_.wait(lock, [&] { return !pause_.load() || stop_.load(); });
        parked_.store(false);
        now = clock_.now_ns();
        paused_ns_.fetch_add(now - began);
        // The guest's clock did not run: this blank is due now and the schedule goes on from it.
        anchor_field_ = field;
        anchor_ns_ = now;
    }

    const u64 due = deadline_for(field);
    if (now < due) {
        clock_.sleep_until_ns(due);
        now = clock_.now_ns();
    }
    const u64 late = now - due;
    const float late_ms = static_cast<float>(static_cast<double>(late) / 1e6);
    const bool hitch = late > deadline_for(field + 1) - due;
    if (hitch) {
        hitches_.fetch_add(1);
        anchor_field_ = field;
        anchor_ns_ = now;
    }
    resumed_ns_ = now;
    // Publish the sample and its field/time pair together to the display thread.
    ++sample_sequence_;
    last_ee_ms_.store(ee_ms);
    last_late_ms_.store(late_ms);
    last_hitch_.store(hitch);
    if (late_ms > max_late_ms_.load(std::memory_order_relaxed)) max_late_ms_.store(late_ms);
    if (vblanks_.load() == 0) {
        first_field_.store(field), first_ns_.store(now);
    }
    last_field_.store(field);
    last_ns_.store(now);
    ++vblanks_;
    ++sample_sequence_;
}

void FramePacer::set_paused(bool paused) {
    {
        std::lock_guard lock(mutex_);
        pause_.store(paused, std::memory_order_release);
    }
    wake_.notify_all();
}

void FramePacer::shutdown() {
    {
        std::lock_guard lock(mutex_);
        stop_.store(true);
    }
    wake_.notify_all();
}

PacerSample FramePacer::last() const {
    for (;;) {
        const u64 seq = sample_sequence_.load();
        const PacerSample value{last_ee_ms_.load(), last_late_ms_.load(), last_hitch_.load()};
        if (!(seq & 1) && seq == sample_sequence_.load()) return value;
    }
}

FramePacer::Span FramePacer::span() const {
    for (;;) {
        const u64 seq = sample_sequence_.load();
        const Span value{first_field_.load(), last_field_.load(), first_ns_.load(), last_ns_.load()};
        if (!(seq & 1) && seq == sample_sequence_.load()) return value;
    }
}

} // namespace p3fes::system
