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
// (j - 7) - f from the interpolation point; the cutoff is 0.97 of the input's Nyquist frequency and the window is a
// Kaiser window with beta 8 (about -80 dB of image and alias rejection). Each phase sums to 1.
struct KernelTable {
    float h[kPhases + 1][kTaps];
    KernelTable() {
        constexpr double fc = 0.97, beta = 8.0, half = 8.0;
        const double i0b = bessel_i0(beta);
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
};
const KernelTable& kernel() {
    static const KernelTable table;
    return table;
}

} // namespace

float resampler_tap(u32 tap, float phase) {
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
    (void)kernel(); // build the table now, not on the audio thread
    scratch_l_.assign(kChunk, 0.0f);
    scratch_r_.assign(kChunk, 0.0f);
    interleaved_.assign(size_t{2} * 4096, 0.0f);
}

Mixer::~Mixer() = default;

void Mixer::post(const Command& c) {
    if (commands_.push(c)) return;
    if (virtual_) {
        advance_to(std::max(c.at, position_.load()));
        if (commands_.push(c)) return;
    }
    ++stats_.commands_dropped;
}

void Mixer::stream_push(u32 slot, u32 channel, const s16* samples, u32 count) {
    StreamChannel& sc = streams_[slot].channel[channel];
    u64 w = sc.written.load(std::memory_order_relaxed);
    for (u32 i = 0; i < count; ++i) sc.ring[(w + i) & (kStreamRing - 1)] = samples[i];
    sc.written.store(w + count, std::memory_order_release);
    stats_.samples_pushed += count;
}

void Mixer::stream_config(u64 at, u32 slot, u32 channels, u32 rate, const float gain[2], const float pan[2]) {
    // The pans are -15 (left) to +15 (right), 0 the centre; a constant-power law (knowledge/audio_rules.md A-PAN).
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
    if (slot >= kStreamSlots || channels < 1 || channels > 2 || rate == 0) return;
    if (pcm_channels_[slot] != channels || pcm_rate_[slot] != rate) {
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

void Mixer::stream_flush(u64 at, u32 slot) {
    Command c;
    c.at = at;
    c.kind = CommandKind::StreamFlush;
    c.slot = static_cast<u8>(slot);
    post(c);
}

void Mixer::stream_close(u64 at, u32 slot) {
    Command c;
    c.at = at;
    c.kind = CommandKind::StreamClose;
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

void Mixer::reverb(u64 at, bool enabled, float volume) {
    Command c;
    c.at = at;
    c.kind = CommandKind::Reverb;
    c.a = enabled;
    c.f[0] = volume;
    post(c);
}

void Mixer::apply(const Command& c) {
    switch (c.kind) {
    case CommandKind::StreamConfig: {
        StreamSlot& s = streams_[c.slot];
        s.open = true;
        s.channels = std::clamp<u32>(c.a, 1, 2);
        s.rate = c.rate ? c.rate : kSampleRate;
        for (u32 ch = 0; ch < 2; ++ch) {
            s.channel[ch].gain_l = c.f[ch * 2];
            s.channel[ch].gain_r = c.f[ch * 2 + 1];
        }
        break;
    }
    case CommandKind::StreamFlush:
        for (StreamChannel& sc : streams_[c.slot].channel) sc.pos = sc.written.load(std::memory_order_acquire) << 32;
        break;
    case CommandKind::StreamClose:
        streams_[c.slot].open = false;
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
    case CommandKind::KillVoices:
        synth_->kill_all();
        break;
    case CommandKind::Master:
        master_l_ = c.f[0];
        master_r_ = c.f[1];
        break;
    case CommandKind::Reverb:
        synth_->set_reverb(c.a != 0, c.f[0]);
        break;
    }
}

void Mixer::mix_streams(float* l, float* r, u32 frames) {
    const KernelTable& k = kernel();
    for (StreamSlot& s : streams_) {
        if (!s.open) continue;
        const u64 step = (static_cast<u64>(s.rate) << 32) / kSampleRate;
        for (u32 ch = 0; ch < s.channels; ++ch) {
            StreamChannel& sc = s.channel[ch];
            const u64 written = sc.written.load(std::memory_order_acquire);
            if (sc.gain_l == 0 && sc.gain_r == 0) {
                // Muted: the position still advances with the samples that exist.
            }
            for (u32 i = 0; i < frames; ++i) {
                u64 ipos = sc.pos >> 32;
                if (written > kStreamRing - 64 && ipos + (kStreamRing - 64) < written) {
                    // The writer has lapped the reader: skip to the oldest sample that is still intact.
                    ipos = written - (kStreamRing - 64);
                    sc.pos = ipos << 32;
                    overruns_.fetch_add(1, std::memory_order_relaxed);
                }
                if (ipos >=
                    written) { // nothing to play (yet): counted once each time a stream that had samples runs dry
                    if (!s.starved[ch] && written != 0) ++s.underruns;
                    s.starved[ch] = true;
                    continue;
                }
                s.starved[ch] = false;
                float v;
                if (s.rate == kSampleRate) {
                    v = static_cast<float>(sc.ring[ipos & (kStreamRing - 1)]);
                } else {
                    const float frac = static_cast<float>(static_cast<u32>(sc.pos)) * (1.0f / 4294967296.0f);
                    const float scaled = frac * kPhases;
                    const u32 p0 = static_cast<u32>(scaled);
                    const float w = scaled - static_cast<float>(p0);
                    const float* h0 = k.h[p0];
                    const float* h1 = k.h[p0 + 1];
                    const s64 first =
                        static_cast<s64>(ipos) - 8 - 7; // the delay of 8 samples keeps every tap in the past
                    float acc = 0;
                    for (u32 j = 0; j < kTaps; ++j) {
                        const s64 idx = first + j;
                        if (idx < 0) continue;
                        acc += static_cast<float>(sc.ring[static_cast<u64>(idx) & (kStreamRing - 1)]) *
                               (h0[j] * (1.0f - w) + h1[j] * w);
                    }
                    v = acc;
                }
                v *= 1.0f / 32768.0f;
                l[i] += v * sc.gain_l;
                r[i] += v * sc.gain_r;
                sc.pos += step;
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

void Mixer::render(float* out, u32 frames) {
    u32 done = 0;
    while (done < frames) {
        u32 n = std::min(frames - done, kChunk);
        const u64 pos = position_.load(std::memory_order_relaxed);
        while (const Command* c = commands_.peek()) {
            if (c->at > pos) {
                n = static_cast<u32>(std::min<u64>(n, c->at - pos));
                break;
            }
            if (c->at < pos) ++stats_.commands_late;
            apply(*c);
            commands_.pop();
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
            out[2 * (done + i)] = l[i];
            out[2 * (done + i) + 1] = r[i];
        }
        position_.store(pos + n, std::memory_order_release);
        done += n;
    }
}

void Mixer::advance_to(u64 target) {
    virtual_ = true;
    const u32 capacity = static_cast<u32>(interleaved_.size() / 2);
    while (position_.load(std::memory_order_relaxed) < target) {
        const u32 n = static_cast<u32>(std::min<u64>(capacity, target - position_.load(std::memory_order_relaxed)));
        render(interleaved_.data(), n);
        if (capture_on_) {
            const size_t at = capture_.size();
            capture_.resize(at + size_t{n} * 2);
            for (u32 i = 0; i < n * 2; ++i) {
                const float v = std::clamp(interleaved_[i], -1.0f, 1.0f);
                capture_[at + i] = static_cast<s16>(std::lrintf(v * 32767.0f));
            }
        }
        if (sink_) sink_->submit(interleaved_.data(), n);
    }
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
    thread_ = std::thread([this] {
        std::vector<float> buffer(size_t{block_} * 2); // allocated before the loop, never again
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
    const u32 data_bytes = static_cast<u32>(interleaved.size() * 2);
    std::vector<u8> file(44 + data_bytes);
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
    if (data_bytes) std::memcpy(&file[44], interleaved.data(), data_bytes);
    write_file(path, file);
}

} // namespace p3fes::audio
