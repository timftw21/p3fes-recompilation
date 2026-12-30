#pragma once
// The sound kit's synthesizer voices (DESIGN.txt section 5; knowledge/audio_rules.md has every rule with its source).
// This is not an SPU2: there is no sound RAM, voice register, DMA or IRQ. A voice is what the kit's meaning needs: a
// PS-ADPCM sample (VAG) in the memory the banks were loaded into, played at a pitch with an ADSR envelope, a volume for
// each output and a send to the reverb. Everything here runs where the mixer renders (the audio thread in play, the
// virtual clock in headless runs): nothing allocates, blocks or logs.

#include <array>

#include "common/bytes.h"

namespace p3fes::audio {

// ---- PS-ADPCM (VAG) ----
struct AdpcmState {
    s32 older = 0, old = 0; // the two previous decoded samples
};

inline constexpr u32 kVagBlockBytes = 16, kVagBlockSamples = 28;
// Block flags (the second byte): bit 0 end of the sample, bit 1 repeat (with bit 0: jump to the loop start, else stop),
// bit 2 loop start.
inline constexpr u8 kVagEnd = 1, kVagRepeat = 2, kVagLoopStart = 4;

// Decodes one 16-byte block into 28 samples and returns the block's flags.
u8 vag_decode_block(const u8* block, AdpcmState& state, s16* out);

// ---- the ADSR envelope ----
// The envelope of a voice: a level 0..0x7FFF stepped at the output rate by the counter the PS1 and PS2 sound chips use
// (rate = shift * 4 + step; a step every 1 << max(0, shift - 11) samples; exponential decreases scale the step by the
// level; exponential increases slow down above 0x6000). `adsr1` and `adsr2` are the two 16-bit words the tone data
// holds.
class Adsr {
public:
    enum class Phase : u8 { Off, Attack, Decay, Sustain, Release };
    void key_on(u16 adsr1, u16 adsr2);
    void key_off();
    void tick();
    s32 level() const { return level_; }
    Phase phase() const { return phase_; }
    bool finished() const { return phase_ == Phase::Off; }

private:
    void start_phase(Phase p);
    void set_rate(bool increase, bool exponential, u32 shift, u32 step);
    Phase phase_ = Phase::Off;
    s32 level_ = 0;
    u16 adsr1_ = 0, adsr2_ = 0;
    bool increase_ = false, exponential_ = false;
    s32 step_ = 0;
    s32 increment_ = 0, counter_ = 0;
    u32 shift_ = 0;
    bool hold_ = false;
    s32 sustain_level_ = 0;
};

// ---- modulation ----
// A tone's vibrato or tremolo (MODHSYN 0xa068, 0x9a4c): a waveform stepped by the kit's 240 Hz timer from the key on.
struct Modulation {
    u8 wave = 0;                    // 0 none, 1 rising saw, 2 falling saw, 3 triangle, 4 square, 6 sine
    u16 period_ms = 0, fade_ms = 0; // the fade brings the depth in from 0
    s16 up = 0, down = 0;           // the depth of each half: 1/128 semitones, or 1/128 of the volume
    u16 delay_ms = 0;
};
class Lfo {
public:
    void start(const Modulation& m);
    bool running() const { return step_ != 0; }
    // The next step: the wave (-0x4000..0x4000) times the depth of its half.
    s32 tick();

private:
    Modulation shape_;
    u32 delay_ = 0;
    u32 phase_ = 0, step_ = 0, level_ = 0, fade_ = 0; // all of 0x10000
};
// SKSOUND requests 4,167 us at 36.864 MHz. The resulting 153,612 ticks are 200 + 1/64
// output frames. Keep the fractional part across services, including when there are no voices.
inline constexpr u32 kKitPeriodUs = 4167;
inline constexpr u32 kModulationSamples = 200;
constexpr u64 service_frame(u64 tick) { return tick * kModulationSamples + tick / 64; }
constexpr u32 service_duration(u64 tick) {
    return static_cast<u32>(service_frame(tick + 1) - service_frame(tick));
}
constexpr u64 service_at(u64 frame) {
    const u64 cycles = frame / service_frame(64);
    return cycles * 64 + std::min<u64>(63, frame % service_frame(64) / kModulationSamples);
}

// ---- voices ----
// LIBSD note conversion followed by the sound kit's sample-rate scale. Tuning is in 1/128 semitones.
u16 kit_pitch(u32 rate, s32 tuning);
struct MidiControls {
    u8 volume = 100, pan = 64;
    int bend = 0;
};
struct MidiVoice {
    u8 channel = 0xFF;
    int pan_offset = 0;
    u16 bend_down = 256, bend_up = 256; // 1/128 semitones
    s32 tuning = 0;
    u32 volume = 0;
    MidiControls controls;
};

struct VoiceStart {
    MidiVoice midi;
    Modulation vibrato, tremolo;
    u32 owner = 0; // who started it (a sequence instance); the owner and the tone find it again for a key off
    u32 tone = 0;
    u32 address = 0;    // byte offset of the first ADPCM block in sound memory
    u32 end = UINT32_MAX; // exclusive extent of this sample in sound memory
    u32 rate = 48000;
    s32 tuning = 0;
    u16 adsr1 = 0, adsr2 = 0;
    u16 volume = 0;
    u32 service = 0;
    u8 pan = 64, mix = 3; // dry L/R, Hall L/R, core 0/1 restriction
    u8 priority = 0;
};

struct Voice {
    MidiVoice midi;
    Lfo vibrato, tremolo;
    u32 next_service = 0, modulation_wait = 0;
    s32 vibrato_offset = 0, tremolo_level = 0x4000;
    s32 slide_start = 0, slide_end = 0, slide_step = 0;
    u32 slide_tick = 0, slide_ticks = 0;
    bool active = false, released = false, last_sample = false;
    u32 start_wait = 0, off_wait = 0;
    u64 order = 0, protected_until = 0;
    u32 owner = 0, tone = 0;
    u8 priority = 0;
    u32 next_block = 0; // sound memory offset of the block to decode next
    u32 loop_block = 0, end = 0;
    bool ended_flag = false; // the block being played carries the end flag; stop after it (or loop)
    bool loop_after = false;
    AdpcmState adpcm;
    s16 buf[3 + kVagBlockSamples] = {};
    u32 index = 0; // position inside the block, 0..27
    u32 frac = 0;  // 12-bit fraction
    u16 pitch = 0x1000;
    u32 rate = 0;
    s32 tuning = 0, volume = 0, gain_l = 0, gain_r = 0;
    u8 pan = 64, mix = 0;
    Adsr adsr;
};

struct Stereo {
    s32 l = 0, r = 0;
};

// Delay offsets in half-rate samples. The kit uses Hall. The physical probes use shorter delays.
struct ReverbPreset {
    u32 same[2], same_tap[2], diff[2], diff_tap[2];
    u32 comb[4][2], ap[2][2], ap_delay[2];
    s32 input[2], wall, reflection, gain[4], ap_gain[2];
};

class Reverb {
public:
    void clear();
    Stereo process(Stereo in, bool write, const ReverbPreset& preset);

private:
    static constexpr u32 kSamples = 0xADE * 8;
    std::array<s16, kSamples> delay_{};
    // Two copies of each 64-sample history keep the filter window contiguous across the wrap.
    using History = std::array<s16, 128>;
    std::array<History, 2> input_{}, output_{};
    u32 cursor_ = 0, phase_ = 0;
    bool empty_ = true;
};

class Synth {
public:
    static constexpr u32 kVoices = 48;
    Synth();

    // Sound memory: the 2 MiB the banks were copied into (never reallocated after this call).
    void bind_memory(const u8* memory, u32 size) {
        memory_ = memory;
        memory_size_ = size;
    }
    void voice_on(const VoiceStart& start);
    void voice_off(u32 owner, u32 tone); // key off the voices an owner started for a tone
    void stop_owner(u32 owner);          // key off every voice of an owner
    void pitch_slide(u32 owner, u32 tone, s32 cents, u32 ms);
    void midi_control(u32 owner, u32 channel, MidiControls controls);
    bool playing(u32 owner) const;
    void kill_all();
    void set_reverb(u32 core, bool hall, bool enabled, Stereo gain, bool clear);
    void set_master(u32 core, Stereo gain) { cores_[core].master = gain; }
    void mute(bool muted) { muted_ = muted; }

    // Streams enter the second mixer. A stalled game can keep feeding streams with the kit clock held.
    void render(Stereo* mix, u32 frames, bool advance = true);

    u32 active_voices() const;
    u64 started = 0, stolen = 0, ended = 0;
    u32 peak_voices = 0;
    s32 peak_dry = 0, peak_wet = 0, peak_sum = 0;
    u64 dry_limited = 0, limited_frames = 0;

private:
    void begin_block(Voice& v);
    struct Bus {
        Stereo dry, wet;
    };
    void render_voice(Voice& v, Bus* bus, u32 frames);
    const u8* memory_ = nullptr;
    u32 memory_size_ = 0;
    std::array<Voice, kVoices> voices_;
    struct Core {
        Reverb reverb;
        Stereo master{0x4000, 0x4000}, depth;
        bool hall = false, write = false;
    };
    Core cores_[2];
    bool muted_ = false;
    u64 clock_ = 0;
};

} // namespace p3fes::audio
