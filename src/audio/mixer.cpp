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
    interleaved_.assign(size_t{2} * 4096, 0.0f);
}

Mixer::~Mixer() = default;

void Mixer::post(const Command& c) {
    if (c.kind <= CommandKind::StreamEnd && c.slot >= kStreamSlots) fail("invalid audio stream slot");
    // An accepted live command must fit in the preallocated heap. Never silently lose a stop or a transfer.
    if (!virtual_ && next_order_ - applied_.load(std::memory_order_acquire) >= kCommandRing)
        fail("audio command capacity exhausted");
    Command command = c;
    command.order = next_order_;
    if (!commands_.push(command)) {
        if (!virtual_) fail("audio command ring full");
        collect_commands(position());
        if (!commands_.push(command)) fail("could not drain the virtual audio command ring");
    }
    ++next_order_;
}

void Mixer::upload_sound(u64 at, u32 offset, std::span<const u8> bytes) {
    if (offset > sound_.size() || bytes.size() > sound_.size() - offset) fail("sound upload outside bank memory");
    if (bytes.empty()) return;
    if (!live_) {
        advance_to(at);
        std::memcpy(sound_.data() + offset, bytes.data(), bytes.size());
        return;
    }
    // The game can reuse its source immediately. Keep the bytes until this transfer's place in the time line.
    if (uploaded_ - copied_.load(std::memory_order_acquire) + bytes.size() > uploads_.size())
        fail("live sound transfer capacity exhausted");
    const size_t start = uploaded_ % uploads_.size();
    const size_t first = std::min(bytes.size(), uploads_.size() - start);
    std::memcpy(uploads_.data() + start, bytes.data(), first);
    std::memcpy(uploads_.data(), bytes.data() + first, bytes.size() - first);
    Command command;
    command.kind = CommandKind::Upload;
    command.at = at;
    command.owner = offset;
    command.boundary = {uploaded_, uploaded_ + bytes.size()};
    post(command);
    uploaded_ += bytes.size();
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

s32 Mixer::cri_volume(s32 tenths_db) {
    return static_cast<s32>(256 * std::pow(10.0, std::clamp(tenths_db, -999, 0) / 200.0));
}

void Mixer::stream_config(u64 at, u32 slot, u32 channels, u32 rate, const s32 gain[2], const s32 pan[2]) {
    // CRI_ADXI 0x27e4: truncate the pan table, round the combined gain and cap it at the unity code.
    static const auto balance = [] {
        std::array<s32, 31> table{};
        for (u32 i = 0; i <= 30; ++i)
            table[i] = static_cast<s32>(255 * std::cos(i * (std::numbers::pi / 60)));
        return table;
    }();
    if (slot >= kStreamSlots) return;
    Command c;
    c.at = at;
    c.kind = CommandKind::StreamConfig;
    c.slot = static_cast<u8>(slot);
    c.a = static_cast<u16>(channels);
    c.rate = rate;
    for (u32 ch = 0; ch < 2; ++ch) {
        const s32 p = std::clamp(pan[ch], -15, 15);
        const auto side = [&](int angle) {
            return std::min(255, (std::clamp(gain[ch], 0, 256) * balance[angle] + 127) / 255);
        };
        c.gain[ch] = {side(15 + p), side(15 - p)};
    }
    post(c);
}

void Mixer::queue_pcm(u32 slot, u32 channels, u32 rate, const s16* interleaved, u32 frames, u64 at) {
    if (slot >= kStreamSlots || channels < 1 || channels > 2 || !rate || !interleaved || !frames) return;
    if (pcm_channels_[slot] != channels || pcm_rate_[slot] != rate) {
        if (at == UINT64_MAX) at = position();
        if (pcm_channels_[slot]) stream_flush(at, slot);
        const s32 gain[2] = {256, 256};
        const s32 pan[2] = {channels == 1 ? 0 : -15, channels == 1 ? 0 : 15};
        stream_config(at, slot, channels, rate, gain, pan);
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

void Mixer::close_pcm(u32 slot, u64 at) {
    if (slot >= kStreamSlots) return;
    stream_close(at == UINT64_MAX ? position() : at, slot);
    pcm_channels_[slot] = pcm_rate_[slot] = 0;
}

void Mixer::end_pcm(u32 slot, u64 at) {
    if (slot >= kStreamSlots) return;
    Command c;
    c.at = at == UINT64_MAX ? position() : at;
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

void Mixer::pitch_slide(u64 at, u32 owner, u32 tone, s32 cents, u32 ms) {
    Command c;
    c.at = at;
    c.kind = CommandKind::PitchSlide;
    c.owner = owner;
    c.tone = tone;
    c.cents = cents;
    c.slide_ms = ms;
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

void Mixer::kill_voices(u64 at) {
    Command c;
    c.at = at;
    c.kind = CommandKind::KillVoices;
    post(c);
}

void Mixer::master(u64 at, u32 core, Stereo gain) {
    Command c;
    c.at = at;
    c.kind = CommandKind::Master;
    c.slot = static_cast<u8>(core);
    c.gain[0] = gain;
    post(c);
}

void Mixer::mute(u64 at, bool muted) {
    Command c;
    c.at = at;
    c.kind = CommandKind::Mute;
    c.a = muted;
    post(c);
}

void Mixer::reverb(u64 at, u32 core, bool hall, bool enabled, Stereo depth, bool clear) {
    Command c;
    c.at = at;
    c.kind = CommandKind::Reverb;
    c.slot = static_cast<u8>(core);
    c.hall = hall;
    c.a = enabled;
    c.gain[0] = depth;
    c.clear = clear;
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
        for (u32 ch = 0; ch < 2; ++ch) s.channel[ch].gain = c.gain[ch];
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
        synth_->pitch_slide(c.owner, c.tone, c.cents, c.slide_ms);
        break;
    case CommandKind::MidiControl:
        synth_->midi_control(c.owner, c.tone, c.voice.midi.controls);
        break;
    case CommandKind::KillVoices:
        synth_->kill_all();
        break;
    case CommandKind::Upload: {
        const size_t start = c.boundary[0] % uploads_.size();
        const size_t count = c.boundary[1] - c.boundary[0];
        const size_t first = std::min(count, uploads_.size() - start);
        std::memcpy(sound_.data() + c.owner, uploads_.data() + start, first);
        std::memcpy(sound_.data() + c.owner + first, uploads_.data(), count - first);
        copied_.store(c.boundary[1], std::memory_order_release);
        break;
    }
    case CommandKind::Master:
        synth_->set_master(c.slot, c.gain[0]);
        break;
    case CommandKind::Mute:
        synth_->mute(c.a != 0);
        break;
    case CommandKind::Reverb:
        synth_->set_reverb(c.slot, c.hall, c.a != 0, c.gain[0], c.clear);
        break;
    }
}

void Mixer::mix_streams(Stereo* mix, u32 frames) {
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
            stats_.skipped_samples += skip;
            overruns_.fetch_add(1, std::memory_order_relaxed);
        }
        for (u32 i = 0; i < frames; ++i) {
            u32 step = s.rate;
            if (drift.steps) step += drift.owed > 0 ? kSampleRate / kGlide : 0u - kSampleRate / kGlide;
            s32 sample[2]{};
            bool stale = false;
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
                    if ((cell ^ (index << 16)) >> 16) stale = true;
                    return static_cast<s16>(cell);
                };
                // 48 kHz is copied. Another rate goes from the sample before to this one in a straight line, in whole
                // numbers as the driver does (A-RESAMPLE).
                s32 from = read(sc.pos), to = from;
                if (s.rate != kSampleRate) from = sc.pos > sc.history_start ? read(sc.pos - 1) : 0;
                else if (sc.fraction && sc.pos + 1 < written[ch]) to = read(sc.pos + 1);
                sample[ch] = from + ((to - from) * static_cast<s32>(sc.fraction * 256 / 375) >> 15);
            }
            if (!available || stale) {
                stats_.stale_frames += stale;
                if (!s.ended) ++stats_.unavailable_frames;
                continue; // both stereo channels resume on the same sample
            }
            for (u32 ch = 0; ch < s.channels; ++ch) {
                StreamChannel& sc = s.channel[ch];
                s.starved[ch] = false;
                const auto scaled = [&](s32 volume) { return volume == 255 ? sample[ch] : (sample[ch] * volume) >> 8; };
                mix[i].l += scaled(sc.gain.l);
                mix[i].r += scaled(sc.gain.r);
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
    // CRI_ADXI 0x4a5c limits the combined stream before it meets the kit's voices.
    for (u32 i = 0; i < frames; ++i) {
        const s32 peak = std::max(std::abs(mix[i].l), std::abs(mix[i].r));
        stats_.stream_peak = std::max(stats_.stream_peak, peak);
        stats_.stream_limited += peak > 32767;
        mix[i].l = std::clamp(mix[i].l, -32767, 32767);
        mix[i].r = std::clamp(mix[i].r, -32767, 32767);
    }
}

void Mixer::output(const Stereo* mix, float* out, u32 frames) {
    for (u32 i = 0; i < frames; ++i) {
        const float l = mix[i].l / 32768.0f, r = mix[i].r / 32768.0f;
        out[2 * i] = l;
        out[2 * i + 1] = r;
        const double a = std::max(std::abs(l), std::abs(r));
        stats_.peak = std::max(stats_.peak, a);
        const double e = static_cast<double>(l) * l + static_cast<double>(r) * r;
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
        while (virtual_ || pending_.size() < pending_.capacity()) {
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
    uploads_.resize(sound_.size());
    live_ = true;
    position_.store(now, std::memory_order_release);
    publish(now);
    slack_ = INT64_MAX;
    window_ = hurry_ = 0;
}

// At each pull. The time line waits for the EE by itself (render), so what is left is to give up lead it no longer
// needs and to notice a device that stopped pulling.
void Mixer::keep_time(u32 frames) {
    const u64 now = ee_time_.load(std::memory_order_acquire), at = position_.load(std::memory_order_relaxed);
    const s64 room = static_cast<s64>(now - at) - frames;
    keep_streams(frames);
    slack_ = std::min(slack_, room);
    if (room > kBlank + kGap) {
        catch_up(now - frames - kBlank);
        slack_ = INT64_MAX;
        window_ = hurry_ = 0;
    } else if ((window_ += frames) >= kWindow) {
        hurry_ = slack_ > kSpare ? static_cast<u32>(slack_ - kSpare / 2) : 0;
        slack_ = INT64_MAX;
        window_ = 0;
    }
}

// Small clock differences are made up a sample at a time.
void Mixer::keep_streams(u32 frames) {
    for (StreamSlot& s : streams_) {
        if (!s.open || !s.playing) continue;
        StreamDrift& drift = s.drift;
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

// Account for a missed device interval in timestamp order. This also advances a stream that started
// during the gap, and respects a pause, flush or close partway through it.
void Mixer::catch_up(u64 target) {
    u64 pos = position_.load(std::memory_order_relaxed);
    for (auto& stream : streams_) stream.drift = {};
    while (pos < target) {
        collect_commands(pos);
        const u64 end = pending_.empty() ? target : std::min(target, pending_.front().at);
        const u32 n = static_cast<u32>(std::min<u64>(end - pos, kChunk));
        Stereo discard[kChunk]{};
        mix_streams(discard, n);
        synth_->render(discard, n);
        pos += n;
    }
    position_.store(pos, std::memory_order_release);
}

void Mixer::render(float* out, u32 frames) {
    if (live_) keep_time(frames);
    for (u32 done = 0; done < frames;) {
        const u64 pos = position_.load(std::memory_order_relaxed);
        // Acquire the producer's time before collecting the events it guarantees are visible.
        const u64 now = live_ ? ee_time_.load(std::memory_order_acquire) : UINT64_MAX;
        collect_commands(pos);
        const u64 end = pending_.empty() ? now : std::min(now, pending_.front().at);
        const u64 room = end > pos ? end - pos : 0;
        u32 n = std::min(frames - done, kChunk);
        if (room) n = static_cast<u32>(std::min<u64>(room, n));

        Stereo mix[kChunk]{};
        mix_streams(mix, n);
        synth_->render(mix, n, room != 0);
        output(mix, out + 2 * done, n);
        u64 next = pos + (room ? n : 0);
        if (hurry_ && room > n) {
            Stereo discard;
            synth_->render(&discard, 1);
            ++next;
            --hurry_;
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
    out.field("stream_peak_before_limit", s.stream_peak).field("stream_frames_limited", s.stream_limited);
    out.field("dry_peak", synth_->peak_dry).field("dry_frames_limited", synth_->dry_limited);
    out.field("hall_peak", synth_->peak_wet);
    out.field("core_peak_before_limit", synth_->peak_sum).field("core_frames_limited", synth_->limited_frames);
    out.field("unavailable_stream_frames", s.unavailable_frames).field("stale_stream_frames", s.stale_frames);
    out.field("skipped_stream_samples", s.skipped_samples);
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
