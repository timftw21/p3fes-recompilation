#include "audio/mixer.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace p3fes::audio {

namespace {

constexpr u32 kChunk = 128; // the longest run rendered without looking at the command ring
// Play's clock (A-LIVE), in frames of 48 kHz.
constexpr u32 kBlank = 801;            // the EE publishes its time once a blank
constexpr s64 kGap = 4800;             // a device that lost this much was closed or stalled, not slow
constexpr u32 kWindow = 480'000;       // the time line gives up lead it did not need for this long
constexpr s64 kSpare = 480;            // more than this
constexpr u32 kDriftWindow = 192'000;  // a stream's position is averaged over this
constexpr u32 kGlide = 64;             // a stream gains or loses one sample over this many frames
constexpr u32 kGlidePause = 960;
constexpr float kSilence = 0.001f; // -60 dBFS: the level below which a frame does not count as sound

} // namespace

// ---------------------------------------------------------------------------------------------------------
// The mixer
// ---------------------------------------------------------------------------------------------------------

Mixer::Mixer() : synth_(std::make_unique<Synth>()) {
    pending_.reserve(kCommandRing);
    scratch_l_.assign(kChunk, 0.0f);
    scratch_r_.assign(kChunk, 0.0f);
    interleaved_.assign(size_t{2} * 4096, 0.0f);
}

Mixer::~Mixer() = default;

void Mixer::post(const Command& c) {
    if ((c.kind == CommandKind::StreamConfig || c.kind == CommandKind::StreamFlush ||
         c.kind == CommandKind::StreamClose) && c.slot >= kStreamSlots) return;
    // On the device every accepted event must fit in the render-side heap, even if it arrives out of time order.
    if (!virtual_ && next_order_ - applied_.load(std::memory_order_acquire) >= kCommandRing) {
        ++stats_.commands_dropped;
        return;
    }
    Command command = c;
    command.order = next_order_;
    // In play the voices follow the time line; a stream and an overwritten sample change as soon as the audio thread
    // sees the command, so the lead of the time line never delays a stream against its picture.
    if (live_ && (c.kind <= CommandKind::StreamEnd || c.kind == CommandKind::KillRange)) command.at = 0;
    if (!commands_.push(command)) {
        if (!virtual_) {
            ++stats_.commands_dropped;
            return;
        }
        // Headless mode owns both sides. Preserve future events without advancing the clock during submission.
        if (pending_.capacity() - pending_.size() < kCommandRing)
            pending_.reserve(std::max(pending_.capacity() * 2, pending_.size() + kCommandRing));
        collect_commands(position());
        if (!commands_.push(command)) fail("could not drain the virtual audio command ring");
    }
    ++next_order_;
}

void Mixer::stream_push(u32 slot, u32 channel, const s16* samples, u32 count) {
    if (slot >= kStreamSlots || channel >= 2 || !samples || !count) return;
    StreamChannel& sc = streams_[slot].channel[channel];
    u64 w = sc.written.load(std::memory_order_relaxed);
    const u32 first = count > kStreamRing ? count - kStreamRing : 0;
    for (u32 i = first; i < count; ++i) {
        const u64 index = w + i;
        sc.ring[index & (kStreamRing - 1)].store((index << 16) | static_cast<u16>(samples[i]), std::memory_order_relaxed);
    }
    sc.written.store(w + count, std::memory_order_release);
    stats_.samples_pushed += count;
}

void Mixer::stream_config(u64 at, u32 slot, u32 channels, u32 rate, const float gain[2], const float pan[2]) {
    // The pans are -15 (left) to +15 (right), 0 the centre; a constant-power law (knowledge/audio_rules.md A-PAN).
    if (slot >= kStreamSlots) return;
    Command c;
    c.at = at;
    c.kind = CommandKind::StreamConfig;
    c.slot = static_cast<u8>(slot);
    c.a = static_cast<u16>(channels);
    c.rate = rate;
    for (u32 ch = 0; ch < 2; ++ch) {
        const float angle = (std::clamp(pan[ch], -15.0f, 15.0f) + 15.0f) / 30.0f * (std::numbers::pi_v<float> / 2);
        c.f[ch * 2] = gain[ch] * std::cos(angle);
        c.f[ch * 2 + 1] = gain[ch] * std::sin(angle);
    }
    post(c);
}

void Mixer::queue_pcm(u32 slot, u32 channels, u32 rate, const s16* interleaved, u32 frames) {
    if (slot >= kStreamSlots || channels < 1 || channels > 2 || !rate || !interleaved || !frames) return;
    if (pcm_channels_[slot] != channels || pcm_rate_[slot] != rate) {
        if (pcm_channels_[slot]) stream_flush(position(), slot);
        const float gain[2] = {1.0f, 1.0f};
        const float pan[2] = {channels == 1 ? 0.0f : -15.0f, channels == 1 ? 0.0f : 15.0f};
        stream_config(position(), slot, channels, rate, gain, pan);
        pcm_channels_[slot] = channels;
        pcm_rate_[slot] = rate;
    }
    s16 lane[2][1024];
    for (u32 done = 0; done < frames;) {
        const u32 n = std::min<u32>(frames - done, 1024);
        for (u32 i = 0; i < n; ++i) {
            lane[0][i] = interleaved[size_t{done + i} * channels];
            if (channels == 2) lane[1][i] = interleaved[size_t{done + i} * 2 + 1];
        }
        for (u32 ch = 0; ch < channels; ++ch) stream_push(slot, ch, lane[ch], n);
        done += n;
    }
}

void Mixer::close_pcm(u32 slot) {
    if (slot >= kStreamSlots) return;
    stream_close(position(), slot);
    pcm_channels_[slot] = pcm_rate_[slot] = 0;
}

void Mixer::end_pcm(u32 slot) {
    if (slot >= kStreamSlots) return;
    Command c;
    c.at = position();
    c.kind = CommandKind::StreamEnd;
    c.slot = static_cast<u8>(slot);
    post(c);
}

void Mixer::stream_flush(u64 at, u32 slot) {
    if (slot >= kStreamSlots) return;
    Command c;
    c.at = at;
    c.kind = CommandKind::StreamFlush;
    for (unsigned ch = 0; ch < 2; ++ch) c.boundary[ch] = streams_[slot].channel[ch].written.load();
    c.slot = static_cast<u8>(slot);
    post(c);
}

void Mixer::stream_play(u64 at, u32 slot, bool playing) {
    if (slot >= kStreamSlots) return;
    Command c;
    c.at = at;
    c.kind = CommandKind::StreamPlay;
    c.slot = static_cast<u8>(slot);
    c.a = playing ? 1 : 0;
    post(c);
}

void Mixer::stream_close(u64 at, u32 slot) {
    if (slot >= kStreamSlots) return;
    Command c;
    c.at = at;
    c.kind = CommandKind::StreamClose;
    for (unsigned ch = 0; ch < 2; ++ch) c.boundary[ch] = streams_[slot].channel[ch].written.load();
    c.slot = static_cast<u8>(slot);
    streams_[slot].consumed.store(kUntracked, std::memory_order_relaxed);
    post(c);
}

void Mixer::stream_queued(u32 slot, u32 queued) {
    if (!live_ || slot >= kStreamSlots) return;
    StreamSlot& s = streams_[slot];
    s.consumed.store(s.channel[0].written.load(std::memory_order_relaxed) - queued, std::memory_order_relaxed);
}

void Mixer::voice_on(u64 at, const VoiceStart& start) {
    Command c;
    c.at = at;
    c.kind = CommandKind::VoiceOn;
    c.voice = start;
    post(c);
}

void Mixer::voice_off(u64 at, u32 owner, u32 tone) {
    Command c;
    c.at = at;
    c.kind = CommandKind::VoiceOff;
    c.owner = owner;
    c.tone = tone;
    post(c);
}

void Mixer::stop_owner(u64 at, u32 owner) {
    Command c;
    c.at = at;
    c.kind = CommandKind::StopOwner;
    c.owner = owner;
    post(c);
}

void Mixer::pitch_slide(u64 at, u32 owner, u32 tone, s32 cents, u64 frames) {
    Command c;
    c.at = at;
    c.kind = CommandKind::PitchSlide;
    c.owner = owner;
    c.tone = tone;
    c.cents = cents;
    c.slide_frames = frames;
    post(c);
}

void Mixer::midi_control(u64 at, u32 owner, u32 channel, MidiControls controls) {
    Command c;
    c.at = at;
    c.kind = CommandKind::MidiControl;
    c.owner = owner;
    c.tone = channel;
    c.voice.midi.controls = controls;
    post(c);
}

void Mixer::kill_range(u64 at, u32 from, u32 to) {
    Command c;
    c.at = at;
    c.kind = CommandKind::KillRange;
    c.owner = from;
    c.tone = to;
    post(c);
}

void Mixer::kill_voices(u64 at) {
    Command c;
    c.at = at;
    c.kind = CommandKind::KillVoices;
    post(c);
}

void Mixer::master(u64 at, float left, float right) {
    Command c;
    c.at = at;
    c.kind = CommandKind::Master;
    c.f[0] = left;
    c.f[1] = right;
    post(c);
}

void Mixer::reverb(u64 at, bool enabled, float left, float right, bool clear) {
    Command c;
    c.at = at;
    c.kind = CommandKind::Reverb;
    c.a = enabled;
    c.f[0] = left;
    c.f[1] = right;
    c.tone = clear;
    post(c);
}

void Mixer::apply(const Command& c) {
    switch (c.kind) {
    case CommandKind::StreamConfig: {
        StreamSlot& s = streams_[c.slot];
        s.open = true;
        s.ended = false;
        s.channels = std::clamp<u32>(c.a, 1, 2);
        s.rate = c.rate ? c.rate : kSampleRate;
        for (u32 ch = 0; ch < 2; ++ch) {
            s.channel[ch].gain_l = c.f[ch * 2];
            s.channel[ch].gain_r = c.f[ch * 2 + 1];
        }
        break;
    }
    case CommandKind::StreamPlay:
        streams_[c.slot].playing = c.a != 0;
        streams_[c.slot].drift = {};
        break;
    case CommandKind::StreamEnd:
        streams_[c.slot].ended = true;
        break;
    case CommandKind::StreamClose:
        streams_[c.slot].open = false;
        streams_[c.slot].playing = true;
        [[fallthrough]];
    case CommandKind::StreamFlush:
        streams_[c.slot].ended = false;
        streams_[c.slot].drift = {};
        for (unsigned ch = 0; ch < 2; ++ch) {
            auto& sc = streams_[c.slot].channel[ch];
            sc.pos = sc.history_start = c.boundary[ch];
            sc.fraction = 0;
            streams_[c.slot].starved[ch] = false;
        }
        break;
    case CommandKind::VoiceOn:
        synth_->voice_on(c.voice);
        break;
    case CommandKind::VoiceOff:
        synth_->voice_off(c.owner, c.tone);
        break;
    case CommandKind::StopOwner:
        synth_->stop_owner(c.owner);
        break;
    case CommandKind::PitchSlide:
        synth_->pitch_slide(c.owner, c.tone, c.cents, c.slide_frames);
        break;
    case CommandKind::MidiControl:
        synth_->midi_control(c.owner, c.tone, c.voice.midi.controls);
        break;
    case CommandKind::KillRange:
        synth_->kill_range(c.owner, c.tone);
        break;
    case CommandKind::KillVoices:
        synth_->kill_all();
        break;
    case CommandKind::Master:
        master_l_ = c.f[0];
        master_r_ = c.f[1];
        break;
    case CommandKind::Reverb:
        synth_->set_reverb(c.a != 0, c.f[0], c.f[1], c.tone != 0);
        break;
    }
}

void Mixer::mix_streams(float* l, float* r, u32 frames) {
    for (StreamSlot& s : streams_) {
        if (!s.open || !s.playing) continue;
        StreamDrift& drift = s.drift;
        u64 written[2]{}, skip = 0;
        for (u32 ch = 0; ch < s.channels; ++ch) {
            StreamChannel& sc = s.channel[ch];
            written[ch] = sc.written.load(std::memory_order_acquire);
            const u64 oldest = written[ch] > kStreamRing ? written[ch] - kStreamRing : 0;
            if (oldest > sc.pos) skip = std::max(skip, oldest - sc.pos);
            sc.history_start = std::max(sc.history_start, oldest);
        }
        if (skip) {
            for (u32 ch = 0; ch < s.channels; ++ch) s.channel[ch].pos += skip;
            overruns_.fetch_add(1, std::memory_order_relaxed);
        }
        for (u32 i = 0; i < frames; ++i) {
            u32 step = s.rate;
            if (drift.steps) step += drift.owed > 0 ? kSampleRate / kGlide : 0u - kSampleRate / kGlide;
            float sample[2]{};
            bool available = true;
            for (u32 ch = 0; ch < s.channels; ++ch) {
                StreamChannel& sc = s.channel[ch];
                if (sc.pos >= written[ch]) {
                    if (!s.starved[ch] && !s.ended && written[ch] > sc.history_start) ++s.underruns;
                    s.starved[ch] = true;
                    available = false;
                    continue;
                }
                const auto read = [&](u64 index) -> s32 {
                    const u64 cell = sc.ring[index & (kStreamRing - 1)].load(std::memory_order_relaxed);
                    if ((cell ^ (index << 16)) >> 16) available = false;
                    return static_cast<s16>(cell);
                };
                // 48 kHz is copied. Another rate goes from the sample before to this one in a straight line, in whole
                // numbers as the driver does (A-RESAMPLE).
                s32 from = read(sc.pos), to = from;
                if (s.rate != kSampleRate) from = sc.pos > sc.history_start ? read(sc.pos - 1) : 0;
                else if (sc.fraction && sc.pos + 1 < written[ch]) to = read(sc.pos + 1);
                sample[ch] = static_cast<float>(from + ((to - from) * static_cast<s32>(sc.fraction * 256 / 375) >> 15));
            }
            if (!available) continue; // starved stereo channels resume on the same sample
            for (u32 ch = 0; ch < s.channels; ++ch) {
                StreamChannel& sc = s.channel[ch];
                s.starved[ch] = false;
                l[i] += sample[ch] * (sc.gain_l / 32768.0f);
                r[i] += sample[ch] * (sc.gain_r / 32768.0f);
                const u64 next = u64{sc.fraction} + step;
                sc.pos += next / kSampleRate;
                sc.fraction = static_cast<u32>(next % kSampleRate);
            }
            if (drift.steps) {
                if (--drift.steps == 0) drift.owed -= drift.owed > 0 ? 1 : -1;
            } else if (drift.owed && ++drift.pause >= kGlidePause) {
                drift.steps = kGlide;
                drift.pause = 0;
            }
        }
    }
}

void Mixer::measure(const float* l, const float* r, u32 frames) {
    for (u32 i = 0; i < frames; ++i) {
        const double a = std::max(std::abs(l[i]), std::abs(r[i]));
        stats_.peak = std::max(stats_.peak, a);
        const double e = static_cast<double>(l[i]) * l[i] + static_cast<double>(r[i]) * r[i];
        stats_.sum_squares += e;
        if (a > kSilence) {
            if (stats_.first_sound_frame < 0) stats_.first_sound_frame = static_cast<s64>(stats_.frames + i);
            ++stats_.loud_frames;
            stats_.loud_sum_squares += e;
        }
    }
    stats_.frames += frames;
}

void Mixer::collect_commands(u64 now) {
    const auto later = [](const Command& a, const Command& b) {
        return a.at != b.at ? a.at > b.at : a.order > b.order;
    };
    for (;;) {
        while (pending_.size() < pending_.capacity()) {
            const Command* next = commands_.peek();
            if (!next) break;
            pending_.push_back(*next);
            std::push_heap(pending_.begin(), pending_.end(), later);
            commands_.pop();
        }
        if (pending_.empty() || pending_.front().at > now) return;
        std::pop_heap(pending_.begin(), pending_.end(), later);
        const Command& due = pending_.back();
        if (due.at && due.at < now) ++stats_.commands_late;
        apply(due);
        pending_.pop_back();
        applied_.fetch_add(1, std::memory_order_release);
    }
}

// ---------------------------------------------------------------------------------------------------------
// Play's clock (A-LIVE)
// ---------------------------------------------------------------------------------------------------------

void Mixer::go_live(u64 now) {
    virtual_ = false;
    live_ = true;
    position_.store(now, std::memory_order_release);
    publish(now);
    played_ = 0;
    lead_ = lead_peak_ = static_cast<s64>(now);
    slack_ = INT64_MAX;
    window_ = hurry_ = 0;
}

// At each pull. The time line waits for the EE by itself (render), so what is left is to give up lead it no longer
// needs and to notice a device that stopped pulling.
void Mixer::keep_time(u32 frames) {
    const u64 now = ee_time_.load(std::memory_order_acquire), at = position_.load(std::memory_order_relaxed);
    const s64 room = static_cast<s64>(now - at) - frames, lead = static_cast<s64>(now - played_);
    const s64 lost = lead - std::max(lead_, lead_peak_);
    played_ += frames;
    keep_streams(frames, lost > kGap ? static_cast<u64>(lost) : 0);
    lead_peak_ = std::max(lead_peak_, lead);
    slack_ = std::min(slack_, room);
    if (room > kBlank + kGap) {
        position_.store(now - frames - kBlank, std::memory_order_release);
        slack_ = INT64_MAX;
        window_ = hurry_ = 0;
        lead_ = lead_peak_ = lead;
    } else if ((window_ += frames) >= kWindow) {
        hurry_ = slack_ > kSpare ? static_cast<u32>(slack_ - kSpare / 2) : 0;
        slack_ = INT64_MAX;
        window_ = 0;
        lead_ = std::exchange(lead_peak_, lead);
    }
}

// The streams play on by themselves. `gap` is what the device just lost; a clock that is only slow or fast against the
// EE's is made up a sample at a time.
void Mixer::keep_streams(u32 frames, u64 gap) {
    for (StreamSlot& s : streams_) {
        if (!s.open || !s.playing) continue;
        StreamDrift& drift = s.drift;
        if (gap) {
            u64 skip = gap * s.rate / kSampleRate;
            for (u32 ch = 0; ch < s.channels; ++ch) {
                const StreamChannel& sc = s.channel[ch];
                const u64 written = sc.written.load(std::memory_order_acquire);
                skip = std::min(skip, written > sc.pos ? written - sc.pos : 0);
            }
            for (u32 ch = 0; ch < s.channels; ++ch) s.channel[ch].pos += skip;
            drift.sum = 0;
            drift.pulls = drift.frames = 0;
        }
        const u64 consumed = s.consumed.load(std::memory_order_relaxed);
        if (consumed == kUntracked) continue;
        drift.sum += static_cast<s64>(consumed - s.channel[0].pos);
        ++drift.pulls;
        if ((drift.frames += frames) < kDriftWindow) continue;
        const s64 average = drift.sum / drift.pulls;
        if (!drift.measured) drift.reference = average;
        drift.measured = true;
        // A difference under 2 ms is the pulls falling differently between the blanks.
        const s64 off = average - drift.reference;
        if (!drift.steps) drift.owed = std::abs(off) > s.rate / 500 ? off : 0;
        drift.sum = 0;
        drift.pulls = drift.frames = 0;
    }
}

void Mixer::render(float* out, u32 frames) {
    if (live_) keep_time(frames);
    u32 done = 0;
    while (done < frames) {
        u32 n = std::min(frames - done, kChunk);
        const u64 pos = position_.load(std::memory_order_relaxed);
        collect_commands(pos);
        u64 ahead = UINT64_MAX, next = pos;
        if (!pending_.empty()) ahead = pending_.front().at - pos;
        if (live_) {
            // The time line stops where the EE has got to: what happens after that has not been posted yet.
            const u64 now = ee_time_.load(std::memory_order_acquire), room = now > pos ? now - pos : 0;
            if (ahead <= room) n = static_cast<u32>(std::min<u64>(n, ahead));
            const u32 extra = hurry_ ? 1 : 0;
            const u64 advance = std::min({u64{n} + extra, room, ahead});
            if (advance > n) --hurry_;
            next += advance;
        } else {
            n = static_cast<u32>(std::min<u64>(n, ahead));
            next += n;
        }
        float* l = scratch_l_.data();
        float* r = scratch_r_.data();
        std::fill_n(l, n, 0.0f);
        std::fill_n(r, n, 0.0f);
        mix_streams(l, r, n);
        synth_->render(l, r, n);
        for (u32 i = 0; i < n; ++i) {
            l[i] *= master_l_;
            r[i] *= master_r_;
        }
        measure(l, r, n);
        for (u32 i = 0; i < n; ++i) {
            out[size_t{2} * (done + i)] = l[i];
            out[size_t{2} * (done + i) + 1] = r[i];
        }
        position_.store(next, std::memory_order_release);
        done += n;
    }
}

void Mixer::advance_to(u64 target) {
    virtual_ = true;
    const u32 capacity = static_cast<u32>(interleaved_.size() / 2);
    while (position_.load(std::memory_order_relaxed) < target) {
        const u64 first = position_.load(std::memory_order_relaxed);
        const u32 n = static_cast<u32>(std::min<u64>(capacity, target - first));
        render(interleaved_.data(), n);
        if (hash_on_) hash_block(first, n);
        if (capture_on_) {
            const size_t at = capture_.size();
            capture_.resize(at + size_t{n} * 2);
            for (u32 i = 0; i < n * 2; ++i) {
                const float v = std::clamp(interleaved_[i], -1.0f, 1.0f);
                capture_[at + i] = static_cast<s16>(std::clamp(std::lround(v * 32768.0f), -32768L, 32767L));
            }
        }
        if (sink_) sink_->submit(interleaved_.data(), n);
    }
}

void Mixer::hash_block(u64 first, u32 frames) {
    const u64 lo = std::max(first, hash_from_), hi = std::min(first + frames, hash_to_);
    if (lo >= hi) return;
    s16 buffer[1024];
    size_t used = 0;
    for (u64 i = lo; i < hi; ++i) {
        for (int ch = 0; ch < 2; ++ch) {
            const float v = std::clamp(interleaved_[(i - first) * 2 + static_cast<u64>(ch)], -1.0f, 1.0f);
            buffer[used++] = static_cast<s16>(std::clamp(std::lround(v * 32768.0f), -32768L, 32767L));
        }
        if (used == std::size(buffer)) {
            hash_.update({reinterpret_cast<const u8*>(buffer), used * sizeof(s16)});
            used = 0;
        }
    }
    if (used) hash_.update({reinterpret_cast<const u8*>(buffer), used * sizeof(s16)});
}

std::string Mixer::hash_hex() const {
    if (!hash_on_) return {};
    Sha256 copy = hash_;
    return hex(copy.finish());
}

MixerStats Mixer::stats() const {
    MixerStats s = stats_;
    for (const StreamSlot& slot : streams_) s.stream_underruns += slot.underruns;
    s.stream_overruns = overruns_.load();
    s.peak_voices = synth_->peak_voices;
    s.voices_started = synth_->started;
    s.voices_stolen = synth_->stolen;
    return s;
}

void Mixer::write_report(JsonWriter& out) const {
    const MixerStats s = stats();
    const double seconds = static_cast<double>(s.frames) / kSampleRate;
    out.begin_object();
    out.field("frames", s.frames).field("seconds", seconds);
    out.field("peak", s.peak);
    out.field("rms", s.frames ? std::sqrt(s.sum_squares / (2.0 * static_cast<double>(s.frames))) : 0.0);
    out.field("first_sound_seconds",
              s.first_sound_frame < 0 ? -1.0 : static_cast<double>(s.first_sound_frame) / kSampleRate);
    out.field("sound_frames", s.loud_frames);
    out.field("rms_while_sounding",
              s.loud_frames ? std::sqrt(s.loud_sum_squares / (2.0 * static_cast<double>(s.loud_frames))) : 0.0);
    out.field("stream_samples_pushed", s.samples_pushed);
    out.field("stream_underruns", s.stream_underruns).field("stream_overruns", s.stream_overruns);
    // Per slot (0-15 PS2RNA's handles, 16 the movie's audio): which streams starved.
    out.key("stream_underruns_by_slot").begin_array();
    for (const StreamSlot& slot : streams_) out.value(slot.underruns);
    out.end_array();
    out.field("commands_late", s.commands_late).field("commands_dropped", s.commands_dropped);
    out.field("voices_started", s.voices_started).field("voices_stolen", s.voices_stolen);
    out.field("peak_voices", s.peak_voices);
    out.end_object();
}

void Mixer::write_capture(const fs::path& wav) const { write_wav16(wav, capture_, kSampleRate); }

// ---------------------------------------------------------------------------------------------------------
// The audio thread
// ---------------------------------------------------------------------------------------------------------

MixerThread::MixerThread(Mixer& mixer, AudioSink& sink, u32 block_frames)
    : mixer_(mixer), sink_(sink), block_(std::clamp<u32>(block_frames, 64, 2048)) {
    mixer_.set_virtual(false);
    thread_ = std::thread([this, buffer = std::vector<float>(size_t{block_} * 2)]() mutable {
        while (!stop_.load(std::memory_order_acquire)) {
            mixer_.render(buffer.data(), block_);
            sink_.submit(buffer.data(), block_); // the sink waits for the device
        }
    });
}

MixerThread::~MixerThread() {
    stop_.store(true, std::memory_order_release);
    if (thread_.joinable()) thread_.join();
}

// ---------------------------------------------------------------------------------------------------------
// WAV
// ---------------------------------------------------------------------------------------------------------

void write_wav16(const fs::path& path, const std::vector<s16>& interleaved, u32 rate) {
    if (!rate || rate > UINT32_MAX / 4 || interleaved.size() % 2 || interleaved.size() > (UINT32_MAX - 36u) / 2)
        fail("invalid stereo PCM dimensions for a RIFF/WAVE file");
    const u32 data_bytes = static_cast<u32>(interleaved.size() * 2);
    std::array<u8, 44> file{};
    const auto put32 = [&](size_t at, u32 v) { std::memcpy(&file[at], &v, 4); };
    const auto put16 = [&](size_t at, u16 v) { std::memcpy(&file[at], &v, 2); };
    std::memcpy(&file[0], "RIFF", 4);
    put32(4, 36 + data_bytes);
    std::memcpy(&file[8], "WAVEfmt ", 8);
    put32(16, 16);
    put16(20, 1); // PCM
    put16(22, 2); // channels
    put32(24, rate);
    put32(28, rate * 4);
    put16(32, 4);  // block align
    put16(34, 16); // bits
    std::memcpy(&file[36], "data", 4);
    put32(40, data_bytes);
    OutputFile output(path);
    output.write(file);
    if (data_bytes) output.write({reinterpret_cast<const u8*>(interleaved.data()), data_bytes});
    output.close();
}

} // namespace p3fes::audio
