#pragma once
// Where the audio device gets its samples (DESIGN.txt section 5): one native 48 kHz stereo float mixer behind a pull
// function. The device (src/ui/audio_device.cpp, SDL's audio thread) pulls through pull_audio(); the mixer connects
// with set_audio_source() when it is made and disconnects (a null function) before it is destroyed. With nothing
// connected, pull_audio() fills silence. Headless runs have no device, so nothing ever pulls.
//
// The pull function: `void (*)(void* user, float* interleaved, int frames)` fills `frames` stereo frames (2 * frames
// floats, left first) with the mix at volume 1.0 (the device applies the player's volume).
// It runs on the audio thread: no allocation, no blocking, no logging.

#include "common/bytes.h"

namespace p3fes::system {

using AudioPullFn = void (*)(void* user, float* interleaved, int frames);

inline constexpr int kAudioSampleRate = 48000, kAudioChannels = 2;

// Any thread. Returns once no pull of the previous source is still running, so the caller may free its state.
void set_audio_source(AudioPullFn pull, void* user);

// The audio thread. Fills silence when no source is connected or while set_audio_source() is replacing one (a
// buffer's worth of silence at most).
void pull_audio(float* interleaved, int frames);

// The EE thread, once a blank, with how many frames the mix is behind: once no device has pulled for half a second
// (none is open, or it stopped), this mixes what nobody hears until one pulls again. So commands never pile up, and a
// device opened later finds the sound where the game is.
void pull_unheard(u64 behind);

// True when a source is connected.
bool audio_source_connected();

} // namespace p3fes::system
