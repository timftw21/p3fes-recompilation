#pragma once
// The sound kit's synthesizer voices (DESIGN.txt section 5; knowledge/audio_rules.md has every rule with its source).
// This is not an SPU2: there is no sound RAM, voice register, DMA or IRQ. A voice is what the kit's meaning needs: a
// PS-ADPCM sample (VAG) in the memory the banks were loaded into, played at a pitch with an ADSR envelope, a volume for
// each output and a send to the reverb. Everything here runs where the mixer renders (the audio thread in play, the
// virtual clock in headless runs): nothing allocates, blocks or logs.

#include <array>
#include <atomic>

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

// ---- voices ----
struct VoiceStart {
    u32 owner = 0; // who started it (a sequence instance); the owner and the tone find it again for a key off
    u32 tone = 0;
    u32 address = 0;    // byte offset of the first ADPCM block in sound memory
    u16 pitch = 0x1000; // 4.12 fixed point: 0x1000 plays 48,000 samples a second
    u16 adsr1 = 0, adsr2 = 0;
    float gain_l = 0, gain_r = 0; // dry mix
    float send_l = 0, send_r = 0; // reverb send
    u8 priority = 0;
};

struct Voice {
    bool active = false, released = false;
    u32 owner = 0, tone = 0;
    u8 priority = 0;
    u64 started = 0;    // start order, for stealing
    u32 next_block = 0; // sound memory offset of the block to decode next
    u32 loop_block = 0;
    bool ended_flag = false; // the block being played carries the end flag; stop after it (or loop)
    bool loop_after = false;
    AdpcmState adpcm;
    s16 buf[3 + kVagBlockSamples] = {};
    u32 index = 0; // position inside the block, 0..27
    u32 frac = 0;  // 12-bit fraction
    u16 pitch = 0x1000;
    float gain_l = 0, gain_r = 0, send_l = 0, send_r = 0;
    Adsr adsr;
};

// A small stereo reverb (the sound kit's "hall" effect, approximated: DESIGN.txt section 5; the SPU2's preset tables
// are not reproduced, knowledge/audio_rules.md A-REVERB).
class Reverb {
public:
    Reverb();
    void clear();
    void process(float in_l, float in_r, float& out_l, float& out_r);

private:
    static constexpr size_t kCombs = 4, kAllpasses = 2, kMaxDelay = 2048;
    struct Delay {
        std::array<float, kMaxDelay> buf{};
        u32 size = 1, pos = 0;
        float state = 0;
    };
    std::array<Delay, kCombs> comb_l_, comb_r_;
    std::array<Delay, kAllpasses> ap_l_, ap_r_;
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
    void kill_all();
    void set_reverb(bool enabled, float volume);

    // Adds `frames` of output to `l` and `r`.
    void render(float* l, float* r, u32 frames);

    u32 active_voices() const;
    u64 started = 0, stolen = 0, ended = 0;
    u32 peak_voices = 0;

private:
    void begin_block(Voice& v);
    const u8* memory_ = nullptr;
    u32 memory_size_ = 0;
    std::array<Voice, kVoices> voices_;
    bool reverb_enabled_ = false;
    float reverb_volume_ = 0;
    Reverb reverb_;
    u64 order_ = 0;
};

} // namespace p3fes::audio
