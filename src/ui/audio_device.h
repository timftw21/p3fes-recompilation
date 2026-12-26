#pragma once
// The audio output (DESIGN.txt section 5 and 10): one SDL3 audio stream at 48 kHz, stereo, 32-bit float, fed by the
// pull function the native mixer connects with system::set_audio_source() (src/system/audio_source.h).
// The audio thread adds the UI chime to the same output in blocks of at most 1,024 frames.

#include <atomic>
#include <string>
#include <vector>

#include "common/bytes.h"

struct SDL_AudioStream;

namespace p3fes::ui {

class AudioOutput {
public:
    AudioOutput() = default;
    ~AudioOutput();
    AudioOutput(const AudioOutput&) = delete;
    AudioOutput& operator=(const AudioOutput&) = delete;

    // Opens the device named `device` (empty, or a name that is not connected: the system default) paused. False with a
    // message when it cannot; the game then runs without sound.
    bool open(const std::string& device, std::string& error);
    void close();
    bool is_open() const { return stream_ != nullptr; }
    const std::string& device_name() const { return name_; }
    // Whether open(device) would now choose another device than the one in use: another name is asked for, the named
    // device was unplugged (SDL leaves its stream running in silence) or it is back. A default stream needs no help:
    // SDL moves it to the new default itself.
    bool outdated(const std::string& device) const;

    void set_volume(float volume) { volume_.store(volume); }
    void set_paused(bool paused);
    void play_unlock_sound() { unlock_requested_.store(true, std::memory_order_relaxed); }
    static std::vector<std::string> devices();
    u64 frames_pulled() const { return pulled_.load(); }
    u64 frames_silent() const { return silent_.load(); }

private:
    static void on_need(void* self, SDL_AudioStream* stream, int additional, int total);
    void fill(SDL_AudioStream* stream, int frames);
    SDL_AudioStream* stream_ = nullptr;
    std::string name_, requested_;
    unsigned device_ = 0; // the SDL_AudioDeviceID opened
    std::atomic<float> volume_{1.0f};
    std::atomic<bool> unlock_requested_{false};
    u8* unlock_sound_ = nullptr; // converted to the stream format before playback starts
    int unlock_bytes_ = 0, unlock_offset_ = 0;
    float buffer_[1024 * 2];
    std::atomic<u64> pulled_{0}, silent_{0};
};

} // namespace p3fes::ui
