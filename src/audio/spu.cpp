#include "audio/spu.h"

#include <algorithm>
#include <cmath>

namespace p3fes::audio {

// ---------------------------------------------------------------------------------------------------------
// PS-ADPCM
// ---------------------------------------------------------------------------------------------------------

u8 vag_decode_block(const u8* block, AdpcmState& state, s16* out) {
    // The two predictor coefficients of each filter, in 64ths (the same table CD-XA ADPCM uses).
    static constexpr s32 kF0[5] = {0, 60, 115, 98, 122};
    static constexpr s32 kF1[5] = {0, 0, -52, -55, -60};
    u32 shift = block[0] & 0xF;
    u32 filter = (block[0] >> 4) & 0xF;
    if (shift > 12) shift = 9; // the hardware treats an out-of-range shift as 9
    if (filter > 4) filter = 4;
    const u8 flags = block[1];
    s32 old = state.old, older = state.older;
    for (u32 i = 0; i < kVagBlockSamples; ++i) {
        const u32 byte = block[2 + i / 2];
        const u32 nibble = (i & 1) ? (byte >> 4) : (byte & 0xF);
        s32 sample = static_cast<s16>(static_cast<u16>(nibble << 12)) >> shift;
        sample += (old * kF0[filter] + older * kF1[filter] + 32) >> 6;
        sample = std::clamp(sample, -32768, 32767);
        older = old;
        old = sample;
        out[i] = static_cast<s16>(sample);
    }
    state.old = old;
    state.older = older;
    return flags;
}

// ---------------------------------------------------------------------------------------------------------
// ADSR
// ---------------------------------------------------------------------------------------------------------

void Adsr::set_rate(bool increase, bool exponential, u32 shift, u32 step) {
    const s32 s = increase ? 7 - static_cast<s32>(step) : -8 + static_cast<s32>(step);
    const s32 sh = static_cast<s32>(shift);
    cycles_ = 1 << std::max(0, sh - 11);
    step_ = s * (1 << std::max(0, 11 - sh));
    increase_ = increase;
    exponential_ = exponential;
    counter_ = cycles_;
}

void Adsr::start_phase(Phase p) {
    phase_ = p;
    switch (p) {
    case Phase::Attack:
        set_rate(true, (adsr1_ & 0x8000) != 0, (adsr1_ >> 10) & 0x1F, (adsr1_ >> 8) & 3);
        break;
    case Phase::Decay:
        set_rate(false, true, (adsr1_ >> 4) & 0xF, 0);
        break;
    case Phase::Sustain:
        set_rate((adsr2_ & 0x4000) == 0, (adsr2_ & 0x8000) != 0, (adsr2_ >> 8) & 0x1F, (adsr2_ >> 6) & 3);
        break;
    case Phase::Release:
        set_rate(false, (adsr2_ & 0x20) != 0, adsr2_ & 0x1F, 0);
        break;
    case Phase::Off:
        break;
    }
}

void Adsr::key_on(u16 adsr1, u16 adsr2) {
    adsr1_ = adsr1;
    adsr2_ = adsr2;
    sustain_level_ = (static_cast<s32>(adsr1 & 0xF) + 1) * 0x800;
    level_ = 0;
    start_phase(Phase::Attack);
}

void Adsr::key_off() {
    if (phase_ == Phase::Off || phase_ == Phase::Release) return;
    start_phase(Phase::Release);
}

void Adsr::tick() {
    if (phase_ == Phase::Off) return;
    if (--counter_ > 0) return;
    s32 step = step_, cycles = cycles_;
    if (!increase_ && exponential_) step = (step * level_) >> 15; // rounds down: a decay always makes progress
    if (increase_ && exponential_ && level_ > 0x6000) cycles *= 4;
    counter_ = cycles;
    level_ = std::clamp(level_ + step, 0, 0x7FFF);
    switch (phase_) {
    case Phase::Attack:
        if (level_ >= 0x7FFF) start_phase(Phase::Decay);
        break;
    case Phase::Decay:
        if (level_ <= sustain_level_) start_phase(Phase::Sustain);
        break;
    case Phase::Sustain:
        if (level_ == 0) phase_ = Phase::Off; // a sustain that has fallen to silence never comes back
        break;
    case Phase::Release:
        if (level_ == 0) phase_ = Phase::Off;
        break;
    case Phase::Off:
        break;
    }
}

// ---------------------------------------------------------------------------------------------------------
// Reverb
// ---------------------------------------------------------------------------------------------------------

Reverb::Reverb() {
    // Freeverb's tunings (comb delays 1116, 1188, 1277, 1356 and all-pass delays 556, 441 at 44.1 kHz, the right side
    // 23 samples longer) scaled to 48 kHz.
    static constexpr u32 kCombs44[kCombs] = {1116, 1188, 1277, 1356};
    static constexpr u32 kAps44[kAllpasses] = {556, 441};
    for (size_t i = 0; i < kCombs; ++i) {
        comb_l_[i].size = kCombs44[i] * 48000 / 44100;
        comb_r_[i].size = (kCombs44[i] + 23) * 48000 / 44100;
    }
    for (size_t i = 0; i < kAllpasses; ++i) {
        ap_l_[i].size = kAps44[i] * 48000 / 44100;
        ap_r_[i].size = (kAps44[i] + 23) * 48000 / 44100;
    }
}

void Reverb::clear() {
    for (auto* group : {&comb_l_, &comb_r_})
        for (Delay& d : *group) d = Delay{.size = d.size};
    for (auto* group : {&ap_l_, &ap_r_})
        for (Delay& d : *group) d = Delay{.size = d.size};
}

void Reverb::process(float in_l, float in_r, float& out_l, float& out_r) {
    constexpr float kFeedback = 0.86f, kDamp = 0.25f, kApFeedback = 0.5f, kInputGain = 0.2f;
    const float input = (in_l + in_r) * kInputGain;
    const auto comb = [&](Delay& d) {
        const float out = d.buf[d.pos];
        d.state = out * (1.0f - kDamp) + d.state * kDamp;
        d.buf[d.pos] = input + d.state * kFeedback;
        if (++d.pos >= d.size) d.pos = 0;
        return out;
    };
    const auto allpass = [&](Delay& d, float x) {
        const float buffered = d.buf[d.pos];
        const float out = buffered - x;
        d.buf[d.pos] = x + buffered * kApFeedback;
        if (++d.pos >= d.size) d.pos = 0;
        return out;
    };
    float l = 0, r = 0;
    for (Delay& d : comb_l_) l += comb(d);
    for (Delay& d : comb_r_) r += comb(d);
    for (Delay& d : ap_l_) l = allpass(d, l);
    for (Delay& d : ap_r_) r = allpass(d, r);
    out_l = l;
    out_r = r;
}

// ---------------------------------------------------------------------------------------------------------
// The synthesizer
// ---------------------------------------------------------------------------------------------------------

Synth::Synth() = default;

u32 Synth::active_voices() const {
    u32 n = 0;
    for (const Voice& v : voices_) n += v.active;
    return n;
}

void Synth::begin_block(Voice& v) {
    if (static_cast<u64>(v.next_block) + kVagBlockBytes > memory_size_ || !memory_) {
        v.active = false;
        ++ended;
        return;
    }
    // The last three samples of the block that just ended are the interpolator's history.
    v.buf[0] = v.buf[kVagBlockSamples];
    v.buf[1] = v.buf[kVagBlockSamples + 1];
    v.buf[2] = v.buf[kVagBlockSamples + 2];
    const u8 flags = vag_decode_block(memory_ + v.next_block, v.adpcm, v.buf + 3);
    if (flags & kVagLoopStart) v.loop_block = v.next_block;
    v.ended_flag = (flags & kVagEnd) != 0;
    v.loop_after = (flags & kVagRepeat) != 0;
    v.next_block += kVagBlockBytes;
    v.index = 0;
}

void Synth::voice_on(const VoiceStart& s) {
    Voice* slot = nullptr;
    for (Voice& v : voices_)
        if (!v.active) {
            slot = &v;
            break;
        }
    if (!slot) {
        // Steal: a voice already in its release with the lowest level first, else the oldest of the lowest priority.
        Voice* best = nullptr;
        for (Voice& v : voices_) {
            if (!best) {
                best = &v;
                continue;
            }
            const bool v_rel = v.adsr.phase() == Adsr::Phase::Release,
                       b_rel = best->adsr.phase() == Adsr::Phase::Release;
            if (v_rel != b_rel) {
                if (v_rel) best = &v;
                continue;
            }
            if (v_rel && b_rel) {
                if (v.adsr.level() < best->adsr.level()) best = &v;
                continue;
            }
            if (v.priority < best->priority || (v.priority == best->priority && v.started < best->started)) best = &v;
        }
        slot = best;
        ++stolen;
    }
    Voice& v = *slot;
    v = Voice{};
    v.active = true;
    v.owner = s.owner;
    v.tone = s.tone;
    v.priority = s.priority;
    v.started = ++order_;
    v.next_block = s.address;
    v.loop_block = s.address;
    v.pitch = std::min<u16>(s.pitch, 0x3FFF);
    v.gain_l = s.gain_l;
    v.gain_r = s.gain_r;
    v.send_l = s.send_l;
    v.send_r = s.send_r;
    v.adsr.key_on(s.adsr1, s.adsr2);
    begin_block(v);
    ++started;
    peak_voices = std::max(peak_voices, active_voices());
}

void Synth::voice_off(u32 owner, u32 tone) {
    for (Voice& v : voices_)
        if (v.active && !v.released && v.owner == owner && v.tone == tone) {
            v.released = true;
            v.adsr.key_off();
        }
}

void Synth::stop_owner(u32 owner) {
    for (Voice& v : voices_)
        if (v.active && !v.released && v.owner == owner) {
            v.released = true;
            v.adsr.key_off();
        }
}

void Synth::kill_all() {
    for (Voice& v : voices_) v.active = false;
    reverb_.clear();
}

void Synth::set_reverb(bool enabled, float volume) {
    reverb_enabled_ = enabled;
    reverb_volume_ = volume;
}

void Synth::render(float* l, float* r, u32 frames) {
    constexpr u32 kBlock = 256;
    float send_l[kBlock], send_r[kBlock];
    for (u32 base = 0; base < frames; base += kBlock) {
        const u32 n = std::min(kBlock, frames - base);
        std::fill_n(send_l, n, 0.0f);
        std::fill_n(send_r, n, 0.0f);
        bool any_send = false;
        for (Voice& v : voices_) {
            if (!v.active) continue;
            any_send |= (v.send_l != 0 || v.send_r != 0);
            for (u32 i = 0; i < n; ++i) {
                // Catmull-Rom between the two samples before the current one, the ones around them as neighbours.
                const float t = static_cast<float>(v.frac) * (1.0f / 4096.0f);
                const float x0 = v.buf[v.index], x1 = v.buf[v.index + 1], x2 = v.buf[v.index + 2],
                            x3 = v.buf[v.index + 3];
                const float c1 = 0.5f * (x2 - x0), c2 = x0 - 2.5f * x1 + 2.0f * x2 - 0.5f * x3,
                            c3 = 0.5f * (x3 - x0) + 1.5f * (x1 - x2);
                const float s = (((c3 * t + c2) * t + c1) * t + x1) * (1.0f / 32768.0f) *
                                (static_cast<float>(v.adsr.level()) * (1.0f / 32767.0f));
                l[base + i] += s * v.gain_l;
                r[base + i] += s * v.gain_r;
                send_l[i] += s * v.send_l;
                send_r[i] += s * v.send_r;
                v.adsr.tick();
                if (v.adsr.finished()) {
                    v.active = false;
                    ++ended;
                    break;
                }
                v.frac += v.pitch;
                while (v.frac >= 0x1000 && v.active) {
                    v.frac -= 0x1000;
                    if (++v.index >= kVagBlockSamples) {
                        if (v.ended_flag) {
                            if (v.loop_after) {
                                v.next_block = v.loop_block;
                            } else {
                                v.active = false; // the sample is over
                                ++ended;
                                break;
                            }
                        }
                        begin_block(v);
                    }
                }
                if (!v.active) break;
            }
        }
        if (reverb_enabled_ && any_send) {
            for (u32 i = 0; i < n; ++i) {
                float wl, wr;
                reverb_.process(send_l[i], send_r[i], wl, wr);
                l[base + i] += wl * reverb_volume_;
                r[base + i] += wr * reverb_volume_;
            }
        } else if (reverb_enabled_) {
            // Let the tail ring out with a silent input.
            for (u32 i = 0; i < n; ++i) {
                float wl, wr;
                reverb_.process(0.0f, 0.0f, wl, wr);
                l[base + i] += wl * reverb_volume_;
                r[base + i] += wr * reverb_volume_;
            }
        }
    }
}

} // namespace p3fes::audio
