#include "audio/spu.h"

#include <algorithm>
#include <cmath>
#include <immintrin.h>
#include <numbers>
#include <tuple>

namespace p3fes::audio {

// ---------------------------------------------------------------------------------------------------------
// PS-ADPCM
// ---------------------------------------------------------------------------------------------------------

void upload_sound(std::span<SoundBlock> memory, u32 offset, std::span<const u8> bytes) {
    if (offset > memory.size_bytes() || bytes.size() > memory.size_bytes() - offset)
        fail("sound upload outside bank memory");
    while (!bytes.empty()) {
        SoundBlock& target = memory[offset / kVagBlockBytes];
        const u32 within = offset % kVagBlockBytes;
        const size_t n = std::min<size_t>(bytes.size(), kVagBlockBytes - within);
        SoundBlock block = n == kVagBlockBytes ? 0 : __atomic_load_n(&target, __ATOMIC_RELAXED);
        std::memcpy(reinterpret_cast<u8*>(&block) + within, bytes.data(), n);
        __atomic_store_n(&target, block, __ATOMIC_RELAXED);
        offset += static_cast<u32>(n);
        bytes = bytes.subspan(n);
    }
}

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
    increment_ = 0x8000 >> std::max(0, sh - 11);
    step_ = s * (1 << std::max(0, 11 - sh));
    shift_ = shift;
    // The slowest attack/sustain and release encodings stop the envelope counter.
    hold_ = shift == 31 && (phase_ == Phase::Release || step == 3);
    increase_ = increase;
    exponential_ = exponential;
    counter_ = 0;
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
    s32 step = step_, increment = increment_;
    if (increase_ && exponential_ && level_ > 0x6000) {
        if (shift_ <= 10) step >>= shift_ == 10 ? 1 : 2;
        if (shift_ >= 10) increment >>= shift_ == 10 ? 1 : 2;
    } else if (!increase_ && exponential_) {
        step = (step * level_) >> 15;
    }
    counter_ += hold_ ? 0 : std::max(1, increment);
    if (counter_ < 0x8000) return;
    counter_ = 0;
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
// Modulation
// ---------------------------------------------------------------------------------------------------------

void Lfo::start(const Modulation& m) {
    // Times in the kit's units: its timer's 4,167 us are 1,066 of 1/256 ms.
    const auto ticks = [](u32 ms) { return (ms * 256 + 533) / 1066; };
    shape_ = m;
    phase_ = 0;
    const u32 period = ticks(m.period_ms), fade = ticks(m.fade_ms);
    step_ = m.wave && period ? 0x10000 / period : 0;
    fade_ = fade ? std::max(0x10000 / fade, 1u) : 0;
    level_ = fade ? 0 : 0x10000;
}

s32 Lfo::tick() {
    phase_ = (phase_ + step_) & 0xFFFF;
    const s32 p = static_cast<s32>(phase_);
    s32 wave = 0;
    switch (shape_.wave) {
    case 1: wave = (p - 0x8000) >> 1; break;
    case 2: wave = (0x7FFF - p) >> 1; break;
    case 3: wave = p > 0xBFFF ? p - 0x10000 : p > 0x4000 ? 0x8000 - p : p; break;
    case 4: wave = p > 0x7FFF ? 0x4000 : -0x4000; break;
    case 6: wave = static_cast<s32>(0x7FFF * std::sin(p * (std::numbers::pi / 0x8000))) / 2; break;
    default: break;
    }
    if (level_ < 0x10000) {
        wave = wave * static_cast<s32>(level_) / 0x10000;
        level_ = std::min(level_ + fade_, 0x10000u);
    }
    return wave * (wave < 0 ? shape_.down : shape_.up);
}

// ---------------------------------------------------------------------------------------------------------
// Reverb
// ---------------------------------------------------------------------------------------------------------

void Reverb::clear() {
    delay_.fill(0);
    input_ = {};
    output_ = {};
    cursor_ = phase_ = 0;
    empty_ = true;
}

void Reverb::process(float in_l, float in_r, float& out_l, float& out_r) {
    // Until the first send after a clear, all taps are zero. Keep the half-rate phase aligned.
    // Never discard a tail once the delay line has been excited.
    if (empty_) {
        if (in_l == 0 && in_r == 0) {
            phase_ = (phase_ + 1) & 63;
            out_l = out_r = 0;
            return;
        }
        empty_ = false;
    }
    // Hall coefficients and delay offsets from libsd. Delay offsets are in groups of four samples.
    static constexpr int same[] = {0x15ba, 0x11bb}, same_tap[] = {0x11c0, 0x0dc3};
    static constexpr int diff[] = {0x0dc0, 0x09c1}, diff_tap[] = {0x09c2, 0x05c1};
    static constexpr int comb[4][2] = {{0x14c2, 0x10bd}, {0x11bc, 0x0dc1}, {0x0bc4, 0x07c1}, {0x0a00, 0x06cd}};
    static constexpr int gain[] = {0x5000, 0x4c00, -0x4800, -0x4400};
    static constexpr int ap[2][2] = {{0x05c0, 0x041a}, {0x0274, 0x013a}};
    static constexpr int ap_delay[] = {0x01a5, 0x0139}, ap_gain[] = {0x6000, 0x5c00};
    // Lay out the symmetric half-band filter in sample order, padded to a whole number of vectors.
    static constexpr auto fir = [] {
        constexpr s16 taps[] = {-1, 2, -10, 35, -103, 266, -616, 1332, -2960, 10246};
        std::array<s16, 48> weights{};
        weights[47 - 19] = 0x4000;
        for (u32 i = 0; i < std::size(taps); ++i)
            weights[47 - 2 * i] = weights[47 - 38 + 2 * i] = taps[i];
        return weights;
    }();
    const auto clip = [](s32 x) { return static_cast<s16>(std::clamp(x, -32768, 32767)); };
    const auto q15 = [](s64 x) { return static_cast<s32>(x >> 15); };
    const auto filter = [&](const History& samples, int scale) {
        const s16* window = samples.data() + phase_ + 65 - fir.size();
        // The absolute weights sum to less than 65536. Widen before applying the output gain.
        const auto load = [](const s16* p) { return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p)); };
        __m256i sums = _mm256_setzero_si256();
        for (u32 i = 0; i < fir.size(); i += 16)
            sums = _mm256_add_epi32(sums, _mm256_madd_epi16(load(window + i), load(fir.data() + i)));
        using EightSums = s32 __attribute__((vector_size(32)));
        const s32 sum = __builtin_reduce_add(__builtin_bit_cast(EightSums, sums));
        return clip(q15(s64{sum} * scale));
    };
    const auto tap = [&](int units, int offset = 0) -> s16& {
        // Each tap is less than one delay line ahead, including the previous sample of a reflection.
        const u32 index = cursor_ + static_cast<u32>(units * 4 + offset);
        return delay_[index < kSamples ? index : index - kSamples];
    };
    const float in[] = {in_l, in_r};
    for (u32 ch = 0; ch < 2; ++ch) {
        input_[ch][phase_] = input_[ch][phase_ + 64] = clip(static_cast<s32>(std::clamp(in[ch], -1.0f, 1.0f) * 32768));
        s32 wet = 0;
        if ((phase_ & 1) == 0) {
            const s32 input = -static_cast<s32>(filter(input_[ch], 1));
            const auto reflect = [&](int dest, int src) {
                const int prev = tap(dest, -1);
                tap(dest) = clip(prev + q15((input + q15(-0x4000 * tap(src)) - prev) * s64{0x6000}));
            };
            reflect(same[ch], same_tap[ch]);
            reflect(diff[ch], diff_tap[ch ^ 1]);
            s64 sum = 0;
            for (u32 i = 0; i < 4; ++i) sum += gain[i] * tap(comb[i][ch]);
            wet = q15(sum);
            for (u32 i = 0; i < 2; ++i) {
                const int delayed = tap(ap[i][ch] - ap_delay[i]);
                const int value = wet - q15(delayed * ap_gain[i]);
                tap(ap[i][ch]) = clip(value);
                wet = delayed + q15(s64{value} * ap_gain[i]);
            }
        }
        output_[ch][phase_] = output_[ch][phase_ + 64] = clip(wet);
        // Odd samples of the half-rate output are zero. Only the centre tap (0x4000 * 2) survives on odd phases.
        const s16 sample = (phase_ & 1) ? output_[ch][(phase_ - 19) & 63] : filter(output_[ch], 2);
        (ch == 0 ? out_l : out_r) = sample / 32768.0f;
    }
    if ((phase_ & 1) == 0) cursor_ = (cursor_ + 1) % kSamples;
    phase_ = (phase_ + 1) & 63;
}

// ---------------------------------------------------------------------------------------------------------
// Voices
// ---------------------------------------------------------------------------------------------------------

// The measured four-tap Gaussian coefficients published in psx-spx, SPU ADPCM Pitch.
static constexpr s16 kGaussian[512] = {
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 3, 3,
    3, 4, 4, 5, 5, 6, 7, 7, 8, 9, 9, 10, 11, 12, 13, 14,
    15, 16, 17, 18, 19, 21, 22, 24, 25, 27, 28, 30, 32, 33, 35, 37,
    39, 41, 44, 46, 48, 51, 53, 56, 58, 61, 64, 67, 70, 73, 77, 80,
    84, 87, 91, 95, 99, 103, 107, 111, 116, 120, 125, 130, 135, 140, 145, 150,
    156, 161, 167, 173, 179, 186, 192, 199, 205, 212, 219, 227, 234, 242, 250, 257,
    266, 274, 283, 291, 300, 309, 319, 328, 338, 348, 358, 369, 379, 390, 401, 412,
    424, 436, 448, 460, 473, 485, 498, 512, 525, 539, 553, 567, 582, 597, 612, 627,
    643, 659, 675, 692, 708, 726, 743, 761, 779, 797, 816, 835, 854, 874, 894, 914,
    935, 956, 977, 999, 1020, 1043, 1066, 1089, 1112, 1136, 1160, 1184, 1209, 1234, 1260, 1286,
    1312, 1339, 1366, 1394, 1422, 1450, 1479, 1508, 1537, 1567, 1598, 1628, 1660, 1691, 1723, 1756,
    1789, 1822, 1856, 1890, 1924, 1959, 1995, 2031, 2067, 2104, 2141, 2179, 2217, 2256, 2295, 2334,
    2374, 2415, 2456, 2497, 2539, 2582, 2624, 2668, 2712, 2756, 2801, 2846, 2892, 2938, 2985, 3032,
    3079, 3128, 3176, 3225, 3275, 3325, 3376, 3427, 3479, 3531, 3584, 3637, 3691, 3745, 3799, 3855,
    3910, 3967, 4023, 4081, 4138, 4197, 4255, 4315, 4374, 4435, 4495, 4557, 4619, 4681, 4744, 4807,
    4871, 4935, 5000, 5065, 5131, 5197, 5264, 5332, 5399, 5468, 5536, 5606, 5676, 5746, 5817, 5888,
    5959, 6032, 6104, 6177, 6251, 6325, 6400, 6475, 6550, 6626, 6702, 6779, 6856, 6934, 7012, 7091,
    7170, 7249, 7329, 7409, 7490, 7571, 7653, 7735, 7817, 7900, 7983, 8066, 8150, 8234, 8319, 8404,
    8489, 8575, 8661, 8748, 8834, 8922, 9009, 9097, 9185, 9273, 9362, 9451, 9541, 9630, 9720, 9811,
    9901, 9992, 10083, 10174, 10266, 10358, 10450, 10542, 10635, 10727, 10820, 10913, 11007, 11100, 11194, 11288,
    11382, 11476, 11571, 11665, 11760, 11855, 11950, 12045, 12140, 12236, 12331, 12427, 12522, 12618, 12714, 12809,
    12905, 13001, 13097, 13193, 13289, 13385, 13481, 13577, 13673, 13769, 13865, 13961, 14056, 14152, 14248, 14343,
    14439, 14534, 14630, 14725, 14820, 14915, 15010, 15104, 15199, 15293, 15387, 15481, 15575, 15669, 15762, 15855,
    15948, 16041, 16133, 16226, 16317, 16409, 16500, 16592, 16682, 16773, 16863, 16953, 17042, 17131, 17220, 17308,
    17396, 17484, 17571, 17658, 17744, 17830, 17916, 18001, 18086, 18170, 18254, 18337, 18420, 18502, 18584, 18665,
    18746, 18826, 18905, 18985, 19063, 19141, 19219, 19295, 19372, 19447, 19522, 19597, 19671, 19744, 19816, 19888,
    19959, 20030, 20100, 20169, 20238, 20306, 20373, 20439, 20505, 20570, 20634, 20698, 20760, 20822, 20884, 20944,
    21004, 21063, 21121, 21178, 21235, 21290, 21345, 21399, 21452, 21505, 21556, 21607, 21657, 21706, 21754, 21801,
    21848, 21893, 21938, 21982, 22025, 22066, 22107, 22148, 22187, 22225, 22262, 22299, 22334, 22369, 22402, 22435,
    22467, 22498, 22527, 22556, 22584, 22611, 22637, 22662, 22686, 22709, 22731, 22752, 22772, 22791, 22809, 22826,
    22842, 22857, 22872, 22885, 22897, 22908, 22918, 22927, 22935, 22942, 22948, 22953, 22957, 22960, 22962, 22963,
};

Synth::Synth() = default;

u32 Synth::active_voices() const {
    u32 n = 0;
    for (const Voice& v : voices_) n += v.active;
    return n;
}

void Synth::begin_block(Voice& v) {
    if (static_cast<u64>(v.next_block) + kVagBlockBytes > v.end || (!memory_ && !shared_) ||
        (shared_ && v.next_block % kVagBlockBytes)) {
        v.active = false;
        ++ended;
        return;
    }
    // The last three samples of the block that just ended are the interpolator's history.
    v.buf[0] = v.buf[kVagBlockSamples];
    v.buf[1] = v.buf[kVagBlockSamples + 1];
    v.buf[2] = v.buf[kVagBlockSamples + 2];
    SoundBlock block;
    if (shared_) block = __atomic_load_n(shared_ + v.next_block / kVagBlockBytes, __ATOMIC_RELAXED);
    else std::memcpy(&block, memory_ + v.next_block, sizeof(block));
    const u8 flags = vag_decode_block(reinterpret_cast<const u8*>(&block), v.adpcm, v.buf + 3);
    if (flags & kVagLoopStart) v.loop_block = v.next_block;
    v.ended_flag = (flags & kVagEnd) != 0;
    v.loop_after = (flags & kVagRepeat) != 0;
    v.next_block += kVagBlockBytes;
    v.index = 0;
}

static void apply_controls(Voice& v, MidiControls controls) {
    const int pan = std::clamp(v.midi.pan_offset + controls.pan, 0, 127);
    const float gain = v.midi.gain * (controls.volume / 127.0f);
    v.gain_l = gain * (pan <= 64 ? 1.0f : (127 - pan) / 63.0f);
    v.gain_r = gain * (pan >= 64 ? 1.0f : pan / 64.0f);
    const double bend = (controls.bend < 0 ? v.midi.bend_down : v.midi.bend_up) * (controls.bend / (128.0 * 8192));
    v.pitch = static_cast<u16>(std::lround(std::clamp(v.midi.pitch * std::exp2(bend / 12.0), 1.0, 16383.0)));
}

// One step of the kit's timer for a modulated voice (MODHSYN 0x4a24 and 0x4c80).
static void modulate(Voice& v) {
    v.modulation_wait = kModulationSamples;
    if (v.vibrato.running()) v.vibrato_ratio = std::exp2(v.vibrato.tick() / 0x4000 / (128 * 12.0));
    if (v.tremolo.running())
        v.tremolo_gain = static_cast<float>(std::max(0x4000 + v.tremolo.tick() / 128, 0)) / 0x4000;
}

void Synth::midi_control(u32 owner, u32 channel, MidiControls controls) {
    for (auto& v : voices_)
        if (v.active && v.owner == owner && v.midi.channel == channel) apply_controls(v, controls);
}

void Synth::pitch_slide(u32 owner, u32 tone, s32 cents, u64 frames) {
    for (auto& v : voices_) {
        if (!v.active || v.owner != owner || v.tone != tone) continue;
        v.slide_pitch = v.pitch;
        v.slide_end = v.pitch * std::exp2(cents / 1200.0);
        v.slide_frames = frames;
        if (frames) v.slide_ratio = std::exp2(cents / (1200.0 * frames));
        else v.pitch = static_cast<u16>(std::lround(std::clamp(v.slide_end, 1.0, 16383.0)));
    }
}

void Synth::voice_on(const VoiceStart& s) {
    Voice* slot = nullptr;
    for (Voice& v : voices_)
        if (!v.active) {
            slot = &v;
            break;
        }
    if (!slot) {
        // Steal (MODHSYN 0x8cf8): a released voice before a held one, then the lowest priority, then the lowest
        // envelope, never one of a higher priority than the new voice. The kit takes a voice just started as loud.
        const auto rank = [](const Voice& v) {
            const Adsr::Phase phase = v.adsr.phase();
            return std::tuple(phase != Adsr::Phase::Release, v.priority,
                              phase == Adsr::Phase::Attack ? 0x7FFF : v.adsr.level());
        };
        for (Voice& v : voices_)
            if (v.priority <= s.priority && (!slot || rank(v) < rank(*slot))) slot = &v;
        if (!slot) return;
        ++stolen;
    }
    Voice& v = *slot;
    v = Voice{};
    v.active = true;
    v.owner = s.owner;
    v.tone = s.tone;
    v.priority = s.priority;
    v.begin = v.next_block = s.address;
    v.loop_block = s.address;
    v.end = std::min(s.end, memory_size_);
    v.pitch = std::min<u16>(s.pitch, 0x3FFF);
    v.gain_l = s.gain_l;
    v.gain_r = s.gain_r;
    v.send_l = s.send_l;
    v.send_r = s.send_r;
    v.midi = s.midi;
    if (v.midi.channel != 0xFF) apply_controls(v, v.midi.controls);
    v.vibrato.start(s.vibrato);
    v.tremolo.start(s.tremolo);
    v.modulated = v.vibrato.running() || v.tremolo.running();
    v.modulation_wait = kModulationSamples;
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

void Synth::kill_range(u32 from, u32 to) {
    for (Voice& v : voices_) {
        if (v.active && v.begin < to && v.end > from) {
            v.active = false;
            ++ended;
        }
    }
}

void Synth::kill_all() {
    for (Voice& v : voices_) v.active = false;
    reverb_.clear();
}

void Synth::set_reverb(bool enabled, float left, float right, bool clear) {
    if (clear) reverb_.clear();
    reverb_enabled_ = enabled;
    reverb_l_ = left;
    reverb_r_ = right;
}

void Synth::render(float* l, float* r, u32 frames) {
    constexpr u32 kBlock = 256;
    float send_l[kBlock], send_r[kBlock];
    for (u32 base = 0; base < frames; base += kBlock) {
        const u32 n = std::min(kBlock, frames - base);
        std::fill_n(send_l, n, 0.0f);
        std::fill_n(send_r, n, 0.0f);
        for (Voice& v : voices_) {
            if (!v.active) continue;
            // The volume registers end at 0x3FFF, the chip's full scale.
            const auto scaled = [&](float gain) { return std::min(gain * v.tremolo_gain, 1.0f); };
            float gain_l = scaled(v.gain_l), gain_r = scaled(v.gain_r);
            float wet_l = scaled(v.send_l), wet_r = scaled(v.send_r);
            for (u32 i = 0; i < n; ++i) {
                if (v.modulated && --v.modulation_wait == 0) {
                    modulate(v);
                    gain_l = scaled(v.gain_l), gain_r = scaled(v.gain_r);
                    wet_l = scaled(v.send_l), wet_r = scaled(v.send_r);
                }
                const u32 phase = v.frac >> 4;
                const s16* pcm = v.buf + v.index;
                const s32 sample = ((kGaussian[255 - phase] * pcm[0]) >> 15) +
                                   ((kGaussian[511 - phase] * pcm[1]) >> 15) +
                                   ((kGaussian[256 + phase] * pcm[2]) >> 15) +
                                   ((kGaussian[phase] * pcm[3]) >> 15);
                const float s = static_cast<float>(sample) * (1.0f / 32768.0f) *
                                (static_cast<float>(v.adsr.level()) * (1.0f / 32768.0f));
                l[base + i] += s * gain_l;
                r[base + i] += s * gain_r;
                send_l[i] += s * wet_l;
                send_r[i] += s * wet_r;
                v.adsr.tick();
                if (v.adsr.finished()) {
                    v.active = false;
                    ++ended;
                    break;
                }
                if (v.modulated)
                    v.frac += static_cast<u32>(std::lround(std::clamp(v.pitch * v.vibrato_ratio, 1.0, 16383.0)));
                else
                    v.frac += v.pitch;
                if (v.slide_frames) {
                    v.slide_pitch = --v.slide_frames ? v.slide_pitch * v.slide_ratio : v.slide_end;
                    v.pitch = static_cast<u16>(std::lround(std::clamp(v.slide_pitch, 1.0, 16383.0)));
                }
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
        if (reverb_enabled_) {
            for (u32 i = 0; i < n; ++i) {
                float wl, wr;
                reverb_.process(send_l[i], send_r[i], wl, wr);
                l[base + i] += wl * reverb_l_;
                r[base + i] += wr * reverb_r_;
            }
        }
    }
}

} // namespace p3fes::audio
