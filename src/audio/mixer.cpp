#include "audio/mixer.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace p3fes::audio {

namespace {

constexpr u32 kChunk = 128; // the longest run rendered without looking at the command ring
constexpr u32 kTaps = 16;   // 8 either side of the interpolation point
constexpr u32 kPhases = 512;
constexpr float kSilence = 0.001f; // -60 dBFS: the level below which a frame does not count as sound

double bessel_i0(double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 40; ++k) {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
    }
    return sum;
}

// The windowed-sinc kernel table: `kPhases + 1` phases of `kTaps` taps. A phase `f` has its taps at the distances
// (j - 7) - f from the interpolation point; the cutoff is 0.97 of the input's Nyquist frequency for upsampling and the window is a
// Kaiser window with beta 8. Downsampling scales the cutoff to the output Nyquist frequency. Each phase sums to 1.
struct KernelTable {
    float h[kPhases + 1][kTaps];
    static constexpr u32 kDistances = 4096;
    float sinc[kDistances + 1], window[kDistances + 1];
    KernelTable() {
        constexpr double fc = 0.97, beta = 8.0, half = 8.0;
        const double i0b = bessel_i0(beta);
        for (u32 i = 0; i <= kDistances; ++i) {
            const double t = static_cast<double>(i) / kDistances;
            const double a = std::numbers::pi * half * t;
            sinc[i] = i ? static_cast<float>(std::sin(a) / a) : 1.0f;
            window[i] = static_cast<float>(bessel_i0(beta * std::sqrt(1.0 - t * t)) / i0b);
        }
        for (u32 p = 0; p <= kPhases; ++p) {
            const double f = static_cast<double>(p) / kPhases;
            double sum = 0, tmp[kTaps];
            for (u32 j = 0; j < kTaps; ++j) {
                const double x = (static_cast<double>(j) - 7.0) - f;
                const double a = std::numbers::pi * fc * x;
                const double sinc = std::abs(a) < 1e-12 ? fc : std::sin(a) / (std::numbers::pi * x);
                const double r = x / half;
                const double w = std::abs(r) >= 1.0 ? 0.0 : bessel_i0(beta * std::sqrt(1.0 - r * r)) / i0b;
                tmp[j] = sinc * w;
                sum += tmp[j];
            }
            for (u32 j = 0; j < kTaps; ++j) h[p][j] = static_cast<float>(tmp[j] / sum);
        }
    }
    float downsample(float distance, float cutoff) const {
        const auto lookup = [](const float* table, float at) {
            const u32 i = std::min(static_cast<u32>(at), kDistances - 1);
            return std::lerp(table[i], table[i + 1], at - static_cast<float>(i));
        };
        const float x = std::abs(distance) * (kDistances / 8);
        return x >= kDistances ? 0.0f : lookup(window, x) * lookup(sinc, x * cutoff);
    }
};
const KernelTable& kernel() {
    static const KernelTable table;
    return table;
}

} // namespace

float resampler_tap(u32 tap, float phase) {
    if (tap >= kTaps || !std::isfinite(phase)) return 0;
    const float scaled = std::clamp(phase, 0.0f, 1.0f) * kPhases;
    const u32 p0 = std::min<u32>(static_cast<u32>(scaled), kPhases - 1);
    const float w = scaled - static_cast<float>(p0);
    const KernelTable& k = kernel();
    return k.h[p0][tap] * (1.0f - w) + k.h[p0 + 1][tap] * w;
}

// ---------------------------------------------------------------------------------------------------------
// The mixer
// ---------------------------------------------------------------------------------------------------------

Mixer::Mixer() : synth_(std::make_unique<Synth>()) {
    pending_.reserve(kCommandRing);
    (void)kernel(); // build the table now, not on the audio thread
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
    post(c);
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

void Mixer::kill_bank(u64 at, u32 bank) {
    Command c;
    c.at = at;
    c.kind = CommandKind::KillBank;
    c.voice.bank = bank;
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
    case CommandKind::KillBank:
        synth_->kill_bank(c.voice.bank);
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
    const KernelTable& k = kernel();
    for (StreamSlot& s : streams_) {
        if (!s.open || !s.playing) continue;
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
                const auto read = [&](u64 index) {
                    const u64 cell = sc.ring[index & (kStreamRing - 1)].load(std::memory_order_relaxed);
                    if ((cell ^ (index << 16)) >> 16) available = false;
                    return static_cast<float>(static_cast<s16>(cell));
                };
                if (s.rate == kSampleRate) {
                    sample[ch] = read(sc.pos);
                } else {
                    const u32 phase = sc.fraction * kPhases;
                    const u32 p = phase / kSampleRate;
                    const float blend = static_cast<float>(phase % kSampleRate) / kSampleRate;
                    const bool down = s.rate > kSampleRate;
                    const float cutoff = down ? (0.97f * kSampleRate) / s.rate : 0.0f;
                    const float fraction = static_cast<float>(sc.fraction) / kSampleRate;
                    float weights = 0;
                    for (u32 j = 0; j < kTaps; ++j) {
                        const u32 back = kTaps - 1 - j;
                        const float h = down ? k.downsample(static_cast<float>(j) - 7.0f - fraction, cutoff)
                                             : k.h[p][j] + blend * (k.h[p + 1][j] - k.h[p][j]);
                        weights += h;
                        if (sc.pos - sc.history_start >= back) sample[ch] += read(sc.pos - back) * h;
                    }
                    if (down) sample[ch] /= weights;
                }
            }
            if (!available) continue; // starved stereo channels resume on the same sample
            for (u32 ch = 0; ch < s.channels; ++ch) {
                StreamChannel& sc = s.channel[ch];
                s.starved[ch] = false;
                l[i] += sample[ch] * (sc.gain_l / 32768.0f);
                r[i] += sample[ch] * (sc.gain_r / 32768.0f);
                const u64 next = u64{sc.fraction} + s.rate;
                sc.pos += next / kSampleRate;
                sc.fraction = static_cast<u32>(next % kSampleRate);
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
        if (due.at < now) ++stats_.commands_late;
        apply(due);
        pending_.pop_back();
        applied_.fetch_add(1, std::memory_order_release);
    }
}

void Mixer::render(float* out, u32 frames) {
    u32 done = 0;
    while (done < frames) {
        u32 n = std::min(frames - done, kChunk);
        const u64 pos = position_.load(std::memory_order_relaxed);
        collect_commands(pos);
        if (!pending_.empty()) n = static_cast<u32>(std::min<u64>(n, pending_.front().at - pos));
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
        position_.store(pos + n, std::memory_order_release);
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
