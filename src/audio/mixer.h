#pragma once
// The one native mixer (DESIGN.txt section 5): 48 kHz, stereo, float. Three kinds of input reach it:
//   - PCM streams (CRI ADX through PS2RNA and the movies' audio): 16-bit samples at the stream's own rate, with a
//   volume
//     and a pan for each channel, converted to 48 kHz as CRI's IOP driver does;
//   - the sound kit's synthesizer voices (audio/spu.h), started and released by timed commands;
//   - the reverb the kit's effect mode turns on.
// The control side (the EE thread) only posts commands stamped with the mixer sample they apply at and pushes stream
// samples into lock-free rings. The render side takes them from there: in play on the audio thread (`render`, called
// by the audio device's callback or by `MixerThread`), in headless runs from the virtual clock (`advance_to`), so
// two runs produce the same samples. Neither render path allocates, blocks or logs. The output interface is
// `AudioSink`: the p3fes executable connects it to an SDL3 audio stream; the tool's capture is another.

#include <array>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>

#include "audio/spu.h"
#include "common/file.h"
#include "common/json.h"
#include "common/sha256.h"

namespace p3fes::audio {

inline constexpr u32 kSampleRate = 48'000;
// The EE runs at 294,912,000 Hz: exactly 6,144 cycles for each output sample.
inline constexpr u64 kEeClockHz = 294'912'000;
inline constexpr u64 kEeCyclesPerSample = kEeClockHz / kSampleRate;
static_assert(kEeCyclesPerSample * kSampleRate == kEeClockHz);

inline constexpr u32 kStreamSlots = 20; // 16 PS2RNA handles, then the movie player's audio
inline constexpr u32 kMovieSlot = 16;
inline constexpr u32 kStreamRingBits = 16; // 65,536 samples a channel (1.4 s at 48 kHz)
inline constexpr u32 kStreamRing = 1u << kStreamRingBits;
inline constexpr u32 kCommandRing = 8192;

// Where the finished samples go (interleaved stereo, `frames` of them). May block (an audio device's queue is full):
// the mixer's render functions never call it, `MixerThread` and the capture do.
class AudioSink {
public:
    virtual ~AudioSink() = default;
    virtual void submit(const float* interleaved, u32 frames) = 0;
};

enum class CommandKind : u8 {
    StreamConfig, // slot, channels (a), rate (rate), per-channel gain and pan (f)
    StreamFlush,  // slot: drop what is queued
    StreamClose,  // slot
    StreamPlay,   // slot, a: 1 plays what is queued, 0 holds it (PS2RNA's play switch)
    StreamEnd,    // slot: everything is queued, so running dry is the stream's end and not an underrun
    VoiceOn,
    VoiceOff,  // owner and tone
    StopOwner, // owner
    PitchSlide,
    MidiControl,
    KillRange, // owner, tone: from and to in sound memory
    KillVoices,
    Master, // f[0] left, f[1] right
    Reverb, // a: enabled, f[0]: volume
};

struct Command {
    u64 at = 0, order = 0, slide_frames = 0;
    s32 cents = 0;
    std::array<u64, 2> boundary{}; // producer positions at flush or close
    CommandKind kind = CommandKind::KillVoices;
    u8 slot = 0;
    u16 a = 0;
    u32 rate = 0;
    u32 owner = 0, tone = 0;
    float f[4] = {};
    VoiceStart voice;
};

// A single-producer, single-consumer ring of commands.
class CommandRing {
public:
    bool push(const Command& c) {
        const u32 head = head_.load(std::memory_order_relaxed);
        if (head - tail_.load(std::memory_order_acquire) >= kCommandRing) return false;
        slots_[head % kCommandRing] = c;
        head_.store(head + 1, std::memory_order_release);
        return true;
    }
    const Command* peek() const {
        const u32 tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) return nullptr;
        return &slots_[tail % kCommandRing];
    }
    void pop() { tail_.store(tail_.load(std::memory_order_relaxed) + 1, std::memory_order_release); }
    u32 size() const { return head_.load(std::memory_order_acquire) - tail_.load(std::memory_order_acquire); }

private:
    std::vector<Command> slots_ = std::vector<Command>(kCommandRing);
    std::atomic<u32> head_{0}, tail_{0};
};

// One channel of a PCM stream: a ring the control side writes and the mixer reads, with the resampler's position.
struct StreamChannel {
    // Each sample carries its position so an overwrite cannot mix different generations of filter history.
    std::vector<std::atomic<u64>> ring = std::vector<std::atomic<u64>>(kStreamRing);
    std::atomic<u64> written{0};
    u64 pos = 0, history_start = 0;
    u32 fraction = 0; // numerator with denominator kSampleRate
    float gain_l = 0, gain_r = 0;
};

// Play: how far the device has fallen behind PS2RNA's consumption counter (positive) or run ahead of it, against what
// it was when the stream started. A difference is made up a sample at a time.
struct StreamDrift {
    s64 sum = 0, reference = 0;
    u32 pulls = 0, frames = 0; // of the window being averaged
    bool measured = false;
    s64 owed = 0;                // samples still to skip (positive) or to stretch (negative)
    u32 steps = 0, pause = 0;    // frames left of the current sample, and before the next
};

inline constexpr u64 kUntracked = UINT64_MAX;

struct StreamSlot {
    std::array<StreamChannel, 2> channel;
    std::atomic<u64> consumed{kUntracked}; // PS2RNA's counter, as a position in the ring (the control side)
    StreamDrift drift;
    std::array<bool, 2> starved{};
    u32 channels = 0;
    u32 rate = kSampleRate;
    bool open = false;
    bool playing = true; // a held stream keeps its position and is not starved
    bool ended = false;  // the producer has finished (StreamEnd): running dry is not counted
    u64 underruns = 0; // how often a channel ran out of samples after it had some (not the frames it played nothing)
};

struct MixerStats {
    u64 frames = 0;
    double peak = 0, sum_squares = 0;
    s64 first_sound_frame = -1; // the first frame whose level passes the silence threshold
    u64 loud_frames = 0;        // frames above the threshold
    double loud_sum_squares = 0;
    u64 stream_underruns = 0, stream_overruns = 0, commands_late = 0, commands_dropped = 0, samples_pushed = 0;
    u32 peak_voices = 0;
    u64 voices_started = 0, voices_stolen = 0;
};

class Mixer {
public:
    Mixer();
    ~Mixer();
    Mixer(const Mixer&) = delete;
    Mixer& operator=(const Mixer&) = delete;

    // ---- the control side (one thread: the EE thread) ----
    // Binds the sound memory the synthesizer reads (2 MiB, never reallocated).
    void bind_sound_memory(const u8* memory, u32 size) { synth_->bind_memory(memory, size); }
    // Posts a command. In virtual mode a full ring renders up to the command's time first; in play a command that does
    // not fit is dropped and counted.
    void post(const Command& command);
    // Pushes `count` samples of one channel of a stream (never blocks: the oldest samples are overwritten).
    void stream_push(u32 slot, u32 channel, const s16* samples, u32 count);
    // Converts an EE cycle count to the mixer's sample count.
    static u64 samples_at(u64 ee_cycles) { return ee_cycles / kEeCyclesPerSample; }
    u64 position() const { return position_.load(std::memory_order_acquire); }
    // Play, from `now` (a sample count) on: the audio thread renders and the commands' time line follows the EE's
    // (knowledge/audio_rules.md A-LIVE). Call it before the audio thread starts.
    void go_live(u64 now);
    // Play: every command stamped before `now` has been posted. The time line never passes this point.
    void publish(u64 now) { ee_time_.store(now, std::memory_order_release); }
    // Play: how far the time line is behind the last publish.
    u64 behind() const {
        const u64 at = position(), now = ee_time_.load(std::memory_order_relaxed);
        return now > at ? now - at : 0;
    }
    // Play: PS2RNA's counter holds `queued` samples of what was pushed to the slot.
    void stream_queued(u32 slot, u32 queued);

    // The two calls the rest of the program needs:
    //  - pull(out, frames): the next frames stereo frames, interleaved 32-bit float at 48 kHz, as an audio device or a
    //  capture asks for
    //    them (real-time safe; the same as render).
    //  - queue_pcm(slot, channels, rate, samples, frames): appends interleaved 16-bit PCM of 1 or 2 channels at rate Hz
    //  to a stream
    //    slot (the movie player's is kMovieSlot, the four slots from it are free for players). The first call, or a
    //    change of rate or channels, sets the slot up at the mixer's current position: unity gain, a mono stream in the
    //    centre, a stereo one with channel 0 on the left and channel 1 on the right. Resampling to 48 kHz is the
    //    mixer's. close_pcm ends the stream.
    void pull(float* out, u32 frames) { render(out, frames); }
    void queue_pcm(u32 slot, u32 channels, u32 rate, const s16* interleaved, u32 frames);
    void close_pcm(u32 slot);
    // The producer has queued everything: running dry from here is the stream's end, not an underrun.
    void end_pcm(u32 slot);

    // Stream configuration and the synthesizer's commands, as posted commands at `at` (a sample count).
    void stream_config(u64 at, u32 slot, u32 channels, u32 rate, const float gain[2], const float pan[2]);
    void stream_flush(u64 at, u32 slot);
    void stream_close(u64 at, u32 slot);
    // At `at`, starts (true) or holds (false) a stream: what was pushed waits until it plays. A slot plays unless told.
    void stream_play(u64 at, u32 slot, bool playing);
    void voice_on(u64 at, const VoiceStart& start);
    void voice_off(u64 at, u32 owner, u32 tone);
    void stop_owner(u64 at, u32 owner);
    void pitch_slide(u64 at, u32 owner, u32 tone, s32 cents, u64 frames);
    void midi_control(u64 at, u32 owner, u32 channel, MidiControls controls);
    void kill_range(u64 at, u32 from, u32 to);
    void kill_voices(u64 at);
    void master(u64 at, float left, float right);
    void reverb(u64 at, bool enabled, float left, float right, bool clear);

    // ---- the render side ----
    // Virtual mode (headless runs): renders until the position reaches `target`, keeping the output in the capture and
    // sending it to the sink, if there is one. The control side calls it; there is no audio thread.
    void advance_to(u64 target);
    // Play: renders `frames` frames (interleaved stereo) at the current position. Real-time safe.
    void render(float* out, u32 frames);

    // Virtual mode: the control side owns both the command queue and the renderer.
    void set_virtual(bool on) { virtual_ = on; }
    bool virtual_mode() const { return virtual_; }
    // The capture (headless): everything advance_to produced, as 16-bit samples.
    void enable_capture(bool on) {
        capture_on_ = on;
        if (on && capture_.capacity() == 0) capture_.reserve(size_t{kSampleRate} * 2 * 120);
    }
    const std::vector<s16>& capture() const { return capture_; }
    // The benchmark's audio fingerprint: a SHA-256 of the 16-bit samples (the capture's conversion) at positions
    // [from, to) as advance_to renders them. `to` may be set later (UINT64_MAX until then).
    void set_hash_window(u64 from, u64 to) {
        hash_on_ = true, hash_from_ = from, hash_to_ = to;
        hash_ = Sha256();
    }
    void set_hash_end(u64 to) { hash_to_ = to; }
    u64 hash_from() const { return hash_from_; }
    u64 hash_to() const { return hash_to_; }
    std::string hash_hex() const; // of what was hashed so far (empty without a window)
    void write_capture(const fs::path& wav) const;
    void set_sink(AudioSink* sink) { sink_ = sink; }

    // Query after the render callback has stopped, or on the virtual render thread.
    MixerStats stats() const;
    void write_report(JsonWriter& out) const;
    const StreamSlot& stream(u32 slot) const { return streams_[slot]; }
    Synth& synth() { return *synth_; }

private:
    void apply(const Command& c);
    void collect_commands(u64 now);
    void keep_time(u32 frames);
    void keep_streams(u32 frames, u64 gap);
    void mix_streams(float* l, float* r, u32 frames);
    void measure(const float* l, const float* r, u32 frames);

    std::array<StreamSlot, kStreamSlots> streams_;
    std::array<u32, kStreamSlots> pcm_channels_{},
        pcm_rate_{}; // what queue_pcm last set a slot up with (the control side's view)
    CommandRing commands_;
    std::vector<Command> pending_;
    u64 next_order_ = 0;
    std::atomic<u64> applied_{0};
    std::unique_ptr<Synth> synth_;
    std::atomic<u64> position_{0};
    // Play's clock (go_live); all but ee_time_ belong to the audio thread.
    bool live_ = false;
    std::atomic<u64> ee_time_{0};
    u64 played_ = 0;                         // frames given to the device
    s64 lead_ = 0, lead_peak_ = 0;           // the EE's time less the frames played: the last window's peak, this one's
    s64 slack_ = INT64_MAX;                  // the least room between a pull's end and the EE's time in this window
    u32 window_ = 0, hurry_ = 0;             // frames into the window, and frames the time line still has to gain
    float master_l_ = 1, master_r_ = 1;
    bool virtual_ = false;
    bool capture_on_ = false;
    std::vector<s16> capture_;
    bool hash_on_ = false;
    u64 hash_from_ = 0, hash_to_ = UINT64_MAX;
    Sha256 hash_;
    void hash_block(u64 first, u32 frames);
    std::vector<float> scratch_l_, scratch_r_;
    AudioSink* sink_ = nullptr;
    MixerStats stats_;
    std::atomic<u64> overruns_{0};
    std::vector<float> interleaved_;
};

// Runs a mixer on its own thread for the real device: each block is rendered and handed to the sink, which blocks until
// the device wants more. Never used by headless runs.
class MixerThread {
public:
    MixerThread(Mixer& mixer, AudioSink& sink, u32 block_frames = 512);
    ~MixerThread();

private:
    Mixer& mixer_;
    AudioSink& sink_;
    u32 block_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

// A 16-bit PCM WAV file of interleaved stereo.
void write_wav16(const fs::path& path, const std::vector<s16>& interleaved, u32 rate);

} // namespace p3fes::audio
