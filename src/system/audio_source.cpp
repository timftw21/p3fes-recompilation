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

} // namespace

void set_audio_source(AudioPullFn pull, void* user) {
    while (g_busy.test_and_set(std::memory_order_acquire)) std::this_thread::yield();
    g_source = {pull, user};
    g_connected.store(pull != nullptr, std::memory_order_relaxed);
    g_busy.clear(std::memory_order_release);
}

void pull_audio(float* interleaved, int frames) {
    if (frames <= 0) return;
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

bool audio_source_connected() { return g_connected.load(std::memory_order_relaxed); }

} // namespace p3fes::system
