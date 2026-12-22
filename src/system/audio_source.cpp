#include "system/audio_source.h"

#include <atomic>
#include <cstring>
#include <thread>

namespace p3fes::system {

namespace {

struct Source {
    AudioPullFn pull = nullptr;
    void* user = nullptr;
};

// A spin flag: the audio thread never waits for it (it plays silence for one buffer instead), and set_audio_source()
// takes it, so when that returns no pull of the old source is running.
std::atomic_flag g_busy;
Source g_source;
std::atomic<bool> g_connected{false};
std::atomic<u32> g_device_pulls{0};

} // namespace

void set_audio_source(AudioPullFn pull, void* user) {
    while (g_busy.test_and_set(std::memory_order_acquire)) std::this_thread::yield();
    g_source = {pull, user};
    g_connected.store(pull != nullptr, std::memory_order_relaxed);
    g_busy.clear(std::memory_order_release);
}

static void mix(float* interleaved, int frames) {
    if (!g_busy.test_and_set(std::memory_order_acquire)) {
        const Source source = g_source;
        if (source.pull) {
            try {
                source.pull(source.user, interleaved, frames);
                g_busy.clear(std::memory_order_release);
                return;
            } catch (...) {
                // A failed device pull produces one silent buffer.
            }
        }
        g_busy.clear(std::memory_order_release);
    }
    std::memset(interleaved, 0, sizeof(float) * kAudioChannels * static_cast<size_t>(frames));
}

void pull_audio(float* interleaved, int frames) {
    if (frames <= 0) return;
    g_device_pulls.fetch_add(1, std::memory_order_relaxed);
    mix(interleaved, frames);
}

void pull_unheard(u64 behind) {
    constexpr int kFrames = 1024;
    static float buffer[kFrames * kAudioChannels];
    static u32 seen = 0;
    static bool alone = false;
    const u32 pulls = g_device_pulls.load(std::memory_order_relaxed);
    alone = pulls == seen && (alone || behind > kAudioSampleRate / 2);
    seen = pulls;
    if (alone && behind >= kFrames) mix(buffer, kFrames); // more than a blank's 801 frames, so it keeps up
}

bool audio_source_connected() { return g_connected.load(std::memory_order_relaxed); }

} // namespace p3fes::system
