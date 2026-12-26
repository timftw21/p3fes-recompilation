#include "ui/audio_device.h"

#include <algorithm>
#include <cstring>

#include <windows.h>

#include <SDL3/SDL.h>

#include "system/audio_source.h"

namespace p3fes::ui {

namespace {

// The playback device of this name, or the system default.
SDL_AudioDeviceID find_device(const std::string& name) {
    SDL_AudioDeviceID id = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    if (name.empty()) return id;
    int count = 0;
    SDL_AudioDeviceID* list = SDL_GetAudioPlaybackDevices(&count);
    for (int i = 0; list && i < count; ++i)
        if (const char* n = SDL_GetAudioDeviceName(list[i]); n && name == n) id = list[i];
    SDL_free(list);
    return id;
}

// Decode the embedded WAV on the main thread. A missing chime must not prevent game audio.
u8* load_unlock_sound(const SDL_AudioSpec& output, int& bytes) {
    const auto resource = FindResourceW(nullptr, L"ACHIEVEMENT_UNLOCK", MAKEINTRESOURCEW(10)); // RT_RCDATA
    const auto handle = resource ? LoadResource(nullptr, resource) : nullptr;
    if (!handle) return nullptr;
    auto* input = SDL_IOFromConstMem(LockResource(handle), SizeofResource(nullptr, resource));
    SDL_AudioSpec spec{};
    u8* samples = nullptr;
    u32 size = 0;
    if (!input || !SDL_LoadWAV_IO(input, true, &spec, &samples, &size)) return nullptr;
    u8* converted = nullptr;
    SDL_ConvertAudioSamples(&spec, samples, static_cast<int>(size), &output, &converted, &bytes);
    SDL_free(samples);
    return converted;
}

} // namespace

AudioOutput::~AudioOutput() { close(); }

bool AudioOutput::open(const std::string& device, std::string& error) {
    close();
    requested_ = device;
    device_ = find_device(device);
    name_ = device_ == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK ? "system default" : device;
    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_F32;
    spec.channels = system::kAudioChannels;
    spec.freq = system::kAudioSampleRate;
    stream_ = SDL_OpenAudioDeviceStream(device_, &spec, &AudioOutput::on_need, this);
    if (!stream_) {
        error = SDL_GetError();
        name_.clear();
        return false;
    }
    SDL_PauseAudioStreamDevice(stream_); // started paused: the first resume starts the game's sound
    unlock_sound_ = load_unlock_sound(spec, unlock_bytes_);
    unlock_offset_ = unlock_bytes_;
    unlock_requested_.store(false, std::memory_order_relaxed);
    return true;
}

bool AudioOutput::outdated(const std::string& device) const {
    return !stream_ || requested_ != device || device_ != find_device(device);
}

void AudioOutput::close() {
    if (stream_) {
        SDL_DestroyAudioStream(stream_); // also closes the device it opened
        stream_ = nullptr;
        SDL_free(unlock_sound_);
        unlock_sound_ = nullptr;
    }
}

void AudioOutput::set_paused(bool paused) {
    if (!stream_) return;
    if (paused)
        SDL_PauseAudioStreamDevice(stream_);
    else
        SDL_ResumeAudioStreamDevice(stream_);
}

std::vector<std::string> AudioOutput::devices() {
    std::vector<std::string> names;
    int count = 0;
    SDL_AudioDeviceID* list = SDL_GetAudioPlaybackDevices(&count);
    for (int i = 0; list && i < count; ++i)
        if (const char* n = SDL_GetAudioDeviceName(list[i])) names.emplace_back(n);
    SDL_free(list);
    return names;
}

void AudioOutput::on_need(void* self, SDL_AudioStream* stream, int additional, int) {
    auto* a = static_cast<AudioOutput*>(self);
    int frames = additional / static_cast<int>(sizeof(float) * 2);
    while (frames > 0) {
        const int n = std::min(frames, 1024);
        a->fill(stream, n);
        frames -= n;
    }
}

void AudioOutput::fill(SDL_AudioStream* stream, int frames) {
    constexpr int channels = 2;
    const int bytes = frames * static_cast<int>(sizeof(float)) * channels;
    const bool connected = system::audio_source_connected();
    system::pull_audio(buffer_, frames);
    const float gain = volume_.load(std::memory_order_relaxed);
    if (connected) {
        for (int i = 0; i < frames * channels; ++i) buffer_[i] *= gain;
        pulled_.fetch_add(static_cast<u64>(frames), std::memory_order_relaxed);
    } else {
        silent_.fetch_add(static_cast<u64>(frames), std::memory_order_relaxed);
    }
    if (unlock_requested_.exchange(false, std::memory_order_relaxed)) unlock_offset_ = 0;
    if (unlock_sound_ && unlock_offset_ < unlock_bytes_) {
        const int n = std::min(bytes, unlock_bytes_ - unlock_offset_);
        SDL_MixAudio(reinterpret_cast<u8*>(buffer_), unlock_sound_ + unlock_offset_, SDL_AUDIO_F32, n, gain);
        unlock_offset_ += n;
    }
    SDL_PutAudioStreamData(stream, buffer_, bytes);
}

} // namespace p3fes::ui
