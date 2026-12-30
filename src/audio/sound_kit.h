#pragma once
// The Sony sound kit's meaning, native (DESIGN.txt section 5; knowledge/audio_rules.md has each rule with its source):
// the bank data (HD: tone headers; BD: VAG ADPCM bodies, already in sound memory), the sequence data (SQ), and the
// sequencer that turns a started sequence into timed voice commands for the mixer. The game's calls reach it through
// the bindings in src/system/sound.cpp; the sequencer runs on the EE thread on the virtual clock and the mixer renders
// the voices, so the status the game queries is the sequencer's and a run is reproducible.

#include <array>
#include <memory>
#include <vector>

#include "audio/mixer.h"

namespace p3fes::audio {

// ---- the bank (HD) ----
struct VagEntry {
    u32 offset = 0; // byte offset of the VAG in the BD
    u32 rate = 0;   // sample rate, Hz
    u8 attr = 0;
};

// A tone of a sound-effect bank (the HD's Setb chunk: 128 tones in each set).
struct SeTone {
    bool present = false;
    u16 vag = 0;
    u8 volume = 0, pan = 0x40;
    s8 transpose = 0; // semitones
    s8 fine = 0;      // 1/128 semitone
    u8 priority = 0;
    Modulation vibrato, tremolo;
    u16 adsr1 = 0, adsr2 = 0;
    u8 mix = 0; // the routing bits: 2 and 3 send to the reverb
};

// A MIDI bank's program, sample set and sample (the HD's Prog, Sset and Smpl chunks).
struct MidiSplit {
    u16 sample_set = 0, bend_down = 256, bend_up = 256;
    u8 low = 0, high = 127, volume = 127, pan = 64;
    s8 transpose = 0, detune = 0;
};
struct MidiProgram {
    bool present = false;
    u8 volume = 127, pan = 64;
    s8 transpose = 0, detune = 0;
    Modulation vibrato, tremolo;
    std::vector<MidiSplit> splits;
};
struct MidiSample {
    u16 vag = 0xFFFF;
    u8 low = 0, high = 127, priority = 0;
    u8 volume = 127, pan = 64, root = 60;
    s8 fine = 0;
    u16 adsr1 = 0, adsr2 = 0;
    u16 vibrato_delay = 0, vibrato_fade = 0, tremolo_delay = 0, tremolo_fade = 0;
    u8 lfo = 0, mix = 0;
};

struct ToneBank {
    std::vector<VagEntry> vags;
    std::vector<std::vector<SeTone>> se_sets;
    std::vector<MidiProgram> programs;
    struct SampleSet {
        u8 low = 0, high = 127;
        std::vector<u16> layers;
    };
    std::vector<SampleSet> sample_sets;
    std::vector<MidiSample> samples;
    u32 bd_size = 0;
    bool parse(std::span<const u8> hd, std::string& error);
};

// ---- the sequence data (SQ) ----
struct SeSequence {
    bool present = false;
    u8 volume = 0x7F, pan = 0x40;
    u16 resolution = 1000;    // ticks a second
    u32 header = 0, offset = 0, size = 0; // record and events, in SequenceData::bytes
};
struct MidiSequence {
    bool present = false;
    u16 division = 480;
    u32 offset = 0, size = 0;
};
struct SequenceData {
    std::vector<u8> bytes;
    std::vector<std::vector<SeSequence>> se_sets;
    std::vector<MidiSequence> midi;
    bool parse(std::span<const u8> sq, std::string& error);
};

// One decoded effect event. The loose banks and the packed skill banks use the same grammar.
struct SeEvent {
    enum Kind : u8 { Trigger, Release, Ramp, Mode, End } kind = End;
    u32 tone = 0;   // set * 128 + index
    u32 duration = 0;
    u16 amount = 0;
    u8 value = 0;   // velocity, pitch direction or loop operation
    u8 loop_id = 0, repeats = 0;
    u32 length = 0; // bytes of the event, the delta not included
};
// Decodes the event at `p` (just after its delta). `end` bounds the data.
bool decode_se_event(const u8* p, const u8* end, SeEvent& out);
// A variable-length quantity (7 bits a byte, high bit continues).
u32 read_vlq(const u8*& p, const u8* end);

// ---- the sequencer ----
struct SequenceInstance {
    bool active = false, retained = false;
    u32 handle = 0, track = 0, serial = 0;
    bool midi = false;
    u8 running = 0;          // MIDI running status
    u32 data = 0, bank = 0;  // sequence data and bank ids
    u32 header = 0, offset = 0, end = 0; // record and events, in the data's bytes
    u32 position = 0;        // the next byte
    u64 start = 0;           // MIDI origin or kit timer origin
    u64 service = 0;         // last kit service before the start
    u64 tick = 0;            // the tick of the next event
    u32 ticks_per_second = 1000;
    struct Loop { u8 id = 0xFF, remaining = 0; u64 tick = 0; };
    std::array<Loop, 8> loops;
    u8 sequence_volume = 127, sequence_pan = 64;
    // MIDI
    u32 tempo_us = 500000, tempo_remainder = 0;
    u64 tempo_tick = 0, tempo_sample = 0; // the tick and sample the current tempo took effect at
    std::array<u8, 16> program{}, channel_volume{}, channel_pan{};
    std::array<s32, 16> bend{};
    u64 events = 0;
};

class SoundKit {
public:
    explicit SoundKit(Mixer& mixer);
    void start_timer(u64 now) { timer_origin_ = now; }

    // Banks and sequence data, by the kit's ids (the bindings allocate them).
    // The HD (the tone headers) and the BD (where the VAG bodies are in sound memory) arrive separately or together.
    bool bank_hd(u32 id, std::span<const u8> hd, std::string& error);
    void bank_bd(u32 id, u32 address, u32 size);
    void bank_deleted(u32 id, u32 parts = 3);
    bool data_created(u32 id, std::span<const u8> sq, std::string& error);
    void data_deleted(u32 id);

    // The track's first handle (0..31) from `from` on, round once, that no sequence plays under; -1 when all are taken.
    s32 free_handle(u32 track, u32 from) const;
    // Starts a sequence of the data on a track whose entry plays the bank, under a free handle of the track. False when
    // the data does not hold it.
    bool start(u32 handle, u32 track, u32 bank, u32 data, u32 set, u32 index, u64 now, bool retain = false);
    s32 status(u32 handle, u32 track) const;
    // Stop an active sequence and free its handle, or free a previously retained handle.
    bool stop(u32 handle, u32 track, u64 now);
    void detach(u32 track); // the track's player is gone: its sequences end, their voices play on
    bool active(u32 handle, u32 track) const {
        return track < kTracks && handle < kHandles && (playing_[track] >> handle & 1);
    }
    // Runs every sequence to the mixer sample `now`.
    void advance(u64 now);

    const ToneBank* bank(u32 id) const { return id < banks_.size() && banks_[id] ? banks_[id].get() : nullptr; }
    const SequenceData* data(u32 id) const { return id < data_.size() && data_[id] ? data_[id].get() : nullptr; }

    u64 triggers = 0, releases = 0, missing_tones = 0, sequences_started = 0, sequences_ended = 0,
        stopped_before_first_event = 0, unknown_events = 0, midi_notes = 0;

private:
    static constexpr u32 kTracks = 8, kHandles = 32;
    void end(SequenceInstance& s);
    template<class F> void end_where(F matches);
    void run_se(SequenceInstance& s, u64 now);
    void run_midi(SequenceInstance& s, u64 now);
    void trigger_se(SequenceInstance& s, u64 at, u32 tone, u8 velocity);
    void note_on(SequenceInstance& s, u64 at, u32 channel, u32 note, u32 velocity);
    void finish(SequenceInstance& s, u64 at);

    Mixer& mixer_;
    std::array<std::unique_ptr<ToneBank>, 8> banks_;
    std::array<std::unique_ptr<SequenceData>, 16> data_;
    std::array<u32, 8> bank_address_{}, bank_size_{};
    std::vector<SequenceInstance> instances_ = std::vector<SequenceInstance>(kTracks * kHandles); // by track
    std::array<u32, kTracks> allocated_{}, playing_{}; // retained handles can remain allocated after playback
    u32 next_serial_ = 1;
    u64 timer_origin_ = 0;
};

} // namespace p3fes::audio
