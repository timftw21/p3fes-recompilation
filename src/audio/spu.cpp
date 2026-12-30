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

u8 vag_decode_block(const u8* block, AdpcmState& state, s16* out) {
    // The two predictor coefficients of each filter, in 64ths (the same table CD-XA ADPCM uses).
    static constexpr s32 kF0[5] = {0, 60, 115, 98, 122};
    static constexpr s32 kF1[5] = {0, 0, -52, -55, -60};
    u32 shift = block[0] & 0xF;
    u32 filter = (block[0] >> 4) & 0xF;
    // Reserved encodings use the PS1 convention for shifts. Neither fallback is verified on PS2.
    if (shift > 12) shift = 9;
    if (filter > 4) filter = 4;
    const u8 flags = block[1];
    s32 old = state.old, older = state.older;
    for (u32 i = 0; i < kVagBlockSamples; ++i) {
        const u32 byte = block[2 + i / 2];
        const u32 nibble = (i & 1) ? (byte >> 4) : (byte & 0xF);
        s32 sample = static_cast<s16>(static_cast<u16>(nibble << 12)) >> shift;
        sample += (old * kF0[filter] + older * kF1[filter]) >> 6;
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
    // The slowest attack/sustain and release encodings held throughout the hardware probe.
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
    if (level_ < 0) {
        level_ = 0;
        phase_ = Phase::Off;
        return;
    }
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
    // A fast linear release can read below zero for one sample. A negative level is already silent.
    if (phase_ == Phase::Release && !exponential_ && level_ + step < 0) {
        level_ += step;
        return;
    }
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

// MODHSYN interpolates a 200-point sine before halving it. Build the table off the audio thread.
static const auto kSine = [] {
    std::array<s32, 201> wave{};
    for (u32 i = 0; i < 200; ++i)
        wave[i] = static_cast<s32>(32767 * std::sin(i * (std::numbers::pi / 100)));
    return wave;
}();

void Lfo::start(const Modulation& m) {
    // Times in the kit's units: its timer's 4,167 us are 1,066 of 1/256 ms.
    const auto ticks = [](u32 ms) { return (ms * 256 + 533) / 1066; };
    shape_ = m;
    delay_ = ticks(m.delay_ms);
    phase_ = 0;
    const u32 period = ticks(m.period_ms), fade = ticks(m.fade_ms);
    step_ = m.wave && period ? 0x10000 / period : 0;
    fade_ = fade ? std::max(0x10000 / fade, 1u) : 0;
    level_ = fade ? 0 : 0x10000;
}

s32 Lfo::tick() {
    if (delay_) {
        --delay_;
        return 0;
    }
    phase_ = (phase_ + step_) & 0xFFFF;
    const s32 p = static_cast<s32>(phase_);
    s32 wave = 0;
    switch (shape_.wave) {
    case 1: wave = (p - 0x8000) >> 1; break;
    case 2: wave = (0x7FFF - p) >> 1; break;
    case 3: wave = p > 0xBFFF ? p - 0x10000 : p > 0x4000 ? 0x8000 - p : p; break;
    case 4: wave = p > 0x7FFF ? 0x4000 : -0x4000; break;
    case 6: {
        const s32 position = p * 200;
        const u32 i = static_cast<u32>(position >> 16);
        wave = (kSine[i] + (((kSine[i + 1] - kSine[i]) * (position & 0xFFFF)) >> 16)) / 2;
        break;
    }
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
    cursor_ = 0;
    empty_ = true;
}

// LIBSD 0x4F38 gives the distances in groups of four samples.
static constexpr ReverbPreset kHall{
    .same = {4 * 0x15ba, 4 * 0x11bb},
    .same_tap = {4 * 0x11c0, 4 * 0x0dc3},
    .diff = {4 * 0x0dc0, 4 * 0x09c1},
    .diff_tap = {4 * 0x09c2, 4 * 0x05c1},
    .comb = {{4 * 0x14c2, 4 * 0x10bd}, {4 * 0x11bc, 4 * 0x0dc1},
             {4 * 0x0bc4, 4 * 0x07c1}, {4 * 0x0a00, 4 * 0x06cd}},
    .ap = {{4 * 0x05c0, 4 * 0x041a}, {4 * 0x0274, 4 * 0x013a}},
    .ap_delay = {4 * 0x01a5, 4 * 0x0139},
    .input = {-0x8000, -0x8000},
    .wall = -0x4000,
    .reflection = 0x6000,
    .gain = {0x5000, 0x4c00, -0x4800, -0x4400},
    .ap_gain = {0x6000, 0x5c00},
};

Stereo Reverb::process(Stereo in, bool write, const ReverbPreset& p) {
    // Until the first send after a clear, all taps are zero. Keep the half-rate phase aligned.
    // Never discard a tail once the delay line has been excited.
    if (empty_) {
        if (in.l == 0 && in.r == 0) {
            phase_ = (phase_ + 1) & 63;
            return {};
        }
        empty_ = false;
    }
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
    // A-REVERB: the SCPH-30001 retains seven fractional bits in each product until the sum is used.
    const auto product = [](s32 sample, s32 gain) { return static_cast<s32>((s64{sample} * gain) >> 8); };
    const auto filter = [&](const History& samples, bool output) {
        const s16* window = samples.data() + phase_ + 65 - fir.size();
        const auto load = [](const s16* src) { return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src)); };
        __m256i sums = _mm256_setzero_si256();
        for (u32 i = 0; i < fir.size(); i += 16) {
            // Every pair includes either zero or the exact centre product (weight 0x4000).
            // Shifting each pair therefore rounds each tap separately. Output gain is two.
            const __m256i pair = _mm256_madd_epi16(load(window + i), load(fir.data() + i));
            sums = _mm256_add_epi32(sums, output ? _mm256_srai_epi32(pair, 7) : _mm256_srai_epi32(pair, 8));
        }
        using EightSums = s32 __attribute__((vector_size(32)));
        const s32 sum = __builtin_reduce_add(__builtin_bit_cast(EightSums, sums));
        return clip(sum >> 7);
    };
    const auto tap = [&](u32 offset) -> s16& {
        const u32 index = cursor_ + offset;
        return delay_[index < kSamples ? index : index - kSamples];
    };
    Stereo out;
    for (u32 ch = 0; ch < 2; ++ch) {
        input_[ch][phase_] = input_[ch][phase_ + 64] = clip(ch == 0 ? in.l : in.r);
        // Right runs on even samples. Advance the shared delay cursor before left runs on odd ones.
        const bool active = (phase_ & 1) != ch;
        s32 wet = 0;
        if (active) {
            if (write) {
                const s32 input = product(filter(input_[ch], false), p.input[ch]);
                const auto reflect = [&](u32 dest, u32 src) {
                    const s32 wall = (input + product(tap(src), p.wall)) >> 7;
                    const s32 prev = product(tap(dest - 1), 0x8000 - p.reflection);
                    tap(dest) = clip((product(wall, p.reflection) + prev) >> 7);
                };
                reflect(p.same[ch], p.same_tap[ch]);
                reflect(p.diff[ch], p.diff_tap[ch ^ 1]);
            }
            // The comb sum feeds the first all-pass directly. Round for delay writes and the final output.
            s32 sum = 0;
            for (u32 i = 0; i < 4; ++i) sum += product(tap(p.comb[i][ch]), p.gain[i]);
            for (u32 i = 0; i < 2; ++i) {
                const s32 delayed = tap(p.ap[i][ch] - p.ap_delay[i]);
                const s32 value = (sum - product(delayed, p.ap_gain[i])) >> 7;
                if (write) tap(p.ap[i][ch]) = clip(value);
                sum = delayed * 128 + product(value, p.ap_gain[i]);
            }
            wet = sum >> 7;
        }
        output_[ch][phase_] = output_[ch][phase_ + 64] = clip(wet);
        // Zero insertion leaves just the centre tap on the complementary phase.
        (ch == 0 ? out.l : out.r) = active ? filter(output_[ch], true) : output_[ch][(phase_ - 19) & 63];
    }
    if ((phase_ & 1) == 0) cursor_ = (cursor_ + 1) % kSamples;
    phase_ = (phase_ + 1) & 63;
    return out;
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
    if (!memory_ || static_cast<u64>(v.next_block) + kVagBlockBytes > v.end) {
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

// LIBSD uses separate, truncated coarse and fine ratios. Their product is truncated before octave rounding.
template <u32 N> static auto pitch_ratios(u32 steps) {
    std::array<u32, N> ratios{};
    for (u32 i = 0; i < N; ++i)
        ratios[i] = static_cast<u32>(32768 * std::exp2(static_cast<double>(i) / steps));
    return ratios;
}
static const auto kNotes = pitch_ratios<12>(12);
static const auto kFine = pitch_ratios<128>(12 * 128);

u16 kit_pitch(u32 rate, s32 tuning) {
    const s32 note = tuning >> 7;
    const s32 octave = note / 12 - (note % 12 < 0);
    const u32 semitone = static_cast<u32>(note - octave * 12);
    u32 pitch = (kNotes[semitone] * kFine[tuning & 127]) >> 16;
    const s32 shift = 2 - octave;
    if (shift > 16) return 0;
    if (shift > 0) pitch = (pitch + (1u << (shift - 1))) >> shift;
    const u64 scale = (u64{rate} << 16) / 48000;
    return static_cast<u16>(std::min<u64>((pitch * scale) >> 16, 0x3FFF));
}

static void gain(Voice& v) {
    const s32 volume = static_cast<s32>((s64{v.volume} * std::max(v.tremolo_level, 0)) >> 14);
    const s32 quiet = std::max(0, 63 - std::abs(v.pan - 64)) * 128 / 63;
    v.gain_l = std::min(0x3FFF, volume * (v.pan > 64 ? quiet : 128) >> 7);
    v.gain_r = std::min(0x3FFF, volume * (v.pan < 64 ? quiet : 128) >> 7);
}

static void apply_controls(Voice& v, MidiControls controls) {
    v.pan = static_cast<u8>(std::clamp(v.midi.pan_offset + controls.pan, 0, 127));
    v.volume = static_cast<s32>(v.midi.volume * controls.volume / 127);
    gain(v);
    const s32 range = controls.bend < 0 ? v.midi.bend_down : v.midi.bend_up;
    v.tuning = v.midi.tuning + range * controls.bend / 8192;
    v.pitch = kit_pitch(v.rate, v.tuning);
}

// MODHSYN 0x4a24, 0x4c80 and 0xaf78. A slide and vibrato are added in note units before pitch conversion.
static void modulate(Voice& v) {
    v.modulation_wait = service_duration(v.next_service++);
    if (v.vibrato.running() || v.slide_ticks) {
        if (v.slide_ticks) {
            if (++v.slide_tick >= v.slide_ticks) {
                v.tuning = v.slide_end;
                v.slide_ticks = 0;
            } else {
                v.tuning = v.slide_start + ((v.slide_step * static_cast<s32>(v.slide_tick)) >> 8);
            }
        }
        if (v.vibrato.running()) v.vibrato_offset = v.vibrato.tick() / 0x4000;
        v.pitch = kit_pitch(v.rate, v.tuning + v.vibrato_offset);
    }
    if (v.tremolo.running()) {
        v.tremolo_level = 0x4000 + v.tremolo.tick() / 128;
        gain(v);
    }
}

void Synth::midi_control(u32 owner, u32 channel, MidiControls controls) {
    for (auto& v : voices_)
        if (v.active && v.owner == owner && v.midi.channel == channel) apply_controls(v, controls);
}

void Synth::pitch_slide(u32 owner, u32 tone, s32 cents, u32 ms) {
    for (auto& v : voices_) {
        if (!v.active || v.owner != owner || v.tone != tone) continue;
        const s32 delta = cents * 128 / 100;
        v.slide_start = v.tuning;
        v.slide_end = v.tuning + delta;
        v.slide_ticks = std::max(2u, ms * 256 / 1066) - 1;
        v.slide_step = delta * 256 / static_cast<s32>(v.slide_ticks);
        v.slide_tick = 0;
    }
}

void Synth::voice_on(const VoiceStart& s) {
    // MODHSYN 0x725c: the tone can restrict the choice. Otherwise use the core with more free voices.
    const u32 mask = (s.mix & 0x30) ? s.mix >> 4 & 3 : 3;
    Voice* slot = nullptr;
    u32 most_free = 0;
    for (u32 core = 0; core < 2; ++core) {
        if (!(mask & (1u << core))) continue;
        u32 count = 0;
        Voice* first = nullptr;
        for (Voice& v : std::span(voices_).subspan(core * 24, 24)) {
            if (v.active) continue;
            if (!first) first = &v;
            ++count;
        }
        if (count > most_free) {
            slot = first;
            most_free = count;
        }
    }
    if (!slot) {
        // The kit walks the active lists in core 1, core 0 order, oldest first. A newly keyed
        // voice is treated as loud through its first update. Pending starts are a separate fallback.
        const auto rank = [&](const Voice& v) {
            const bool fresh = clock_ <= v.protected_until;
            const bool core0 = &v < voices_.data() + 24;
            return std::tuple(v.start_wait != 0, !v.released, v.priority,
                              fresh && !v.released ? 0x7FFF : v.adsr.level(), core0, v.order);
        };
        for (u32 core = 0; core < 2; ++core) {
            if (!(mask & (1u << core))) continue;
            for (Voice& v : std::span(voices_).subspan(core * 24, 24))
                if (v.priority <= s.priority && (!slot || rank(v) < rank(*slot))) slot = &v;
        }
        if (!slot) return;
        ++stolen;
    }
    Voice& v = *slot;
    v = Voice{};
    v.active = true;
    v.order = ++started;
    v.protected_until = clock_ + service_duration(s.service);
    // MODHSYN 0x19F8–0x1A0C updates newly keyed voices after all commands for this service.
    // Leave the wait at zero so a slide at this same timestamp is included in the first step.
    v.next_service = s.service;
    v.owner = s.owner;
    v.tone = s.tone;
    v.priority = s.priority;
    v.next_block = v.loop_block = s.address;
    v.end = std::min(s.end, memory_size_);
    v.rate = s.rate;
    v.tuning = s.tuning;
    v.pitch = kit_pitch(v.rate, v.tuning);
    v.volume = s.volume;
    v.pan = s.pan;
    v.mix = s.mix;
    v.midi = s.midi;
    if (v.midi.channel != 0xFF) apply_controls(v, v.midi.controls);
    else gain(v);
    v.vibrato.start(s.vibrato);
    v.tremolo.start(s.tremolo);
    v.adsr.key_on(s.adsr1, s.adsr2);
    // Key-on latches at the next even frame. Six preparation frames precede the first envelope step.
    v.start_wait = 8 - static_cast<u32>(clock_ & 1);
    peak_voices = std::max(peak_voices, active_voices());
}

void Synth::voice_off(u32 owner, u32 tone) {
    for (Voice& v : voices_)
        if (v.active && !v.released && v.owner == owner && v.tone == tone) {
            v.released = true;
            v.off_wait = 2 - static_cast<u32>(clock_ & 1);
        }
}

void Synth::stop_owner(u32 owner) {
    for (Voice& v : voices_)
        if (v.active && !v.released && v.owner == owner) {
            v.released = true;
            v.off_wait = 2 - static_cast<u32>(clock_ & 1);
        }
}

bool Synth::playing(u32 owner) const {
    return std::ranges::any_of(voices_, [owner](const Voice& v) { return v.active && v.owner == owner; });
}

void Synth::kill_all() {
    for (Voice& v : voices_) v.active = false;
    for (auto& core : cores_) core.reverb.clear();
}

void Synth::set_reverb(u32 core, bool hall, bool enabled, Stereo depth, bool clear) {
    Core& c = cores_[core];
    if (clear) c.reverb.clear();
    c.hall = hall;
    c.write = enabled;
    c.depth = depth;
}

void Synth::render_voice(Voice& v, Bus* bus, u32 frames) {
    for (u32 i = 0; i < frames; ++i) {
        if (v.modulation_wait == 0) modulate(v);
        --v.modulation_wait;
        if (v.off_wait) --v.off_wait;
        else if (v.released) v.adsr.key_off();
        if (v.start_wait) {
            if (--v.start_wait == 0) {
                begin_block(v);
                if (!v.active) return;
                v.index = 3;
            }
            continue;
        }
        v.adsr.tick();
        if (v.adsr.finished()) {
            v.active = false;
            ++ended;
            return;
        }
        v.frac += v.pitch;
        while (v.frac >= 0x1000) {
            v.frac -= 0x1000;
            if (++v.index == kVagBlockSamples) {
                if (v.ended_flag) v.next_block = v.loop_block;
                begin_block(v);
                if (!v.active) return;
            }
        }
        const u32 phase = v.frac >> 4;
        const s16* pcm = v.buf + v.index;
        // Seven fractional bits per tap reproduce the SCPH-30001 voice readback (A-INTERP).
        const s32 sample = ((kGaussian[255 - phase] * pcm[0] >> 8) + (kGaussian[511 - phase] * pcm[1] >> 8) +
                            (kGaussian[256 + phase] * pcm[2] >> 8) + (kGaussian[phase] * pcm[3] >> 8)) >> 7;
        const s32 scaled = (sample * std::max(0, v.adsr.level())) >> 15;
        const s32 l = (scaled * v.gain_l) >> 14, r = (scaled * v.gain_r) >> 14;
        if (v.mix & 1) bus[i].dry.l += l;
        if (v.mix & 2) bus[i].dry.r += r;
        if (v.mix & 4) bus[i].wet.l += l;
        if (v.mix & 8) bus[i].wet.r += r;
        // The end flag is seen 16 source samples ahead. A non-repeating voice has one output step left.
        if (v.last_sample) {
            v.active = false;
            ++ended;
            return;
        }
        v.last_sample = v.ended_flag && !v.loop_after && v.index >= 3 + kVagBlockSamples - 16;
    }
}

void Synth::render(Stereo* mix, u32 frames, bool advance) {
    constexpr u32 kBlock = 256;
    const auto clip = [](s32 x) { return std::clamp(x, -32768, 32767); };
    for (u32 base = 0; base < frames; base += kBlock) {
        const u32 n = std::min(kBlock, frames - base);
        Stereo previous[kBlock]{};
        for (u32 core = 0; core < 2; ++core) {
            Core& c = cores_[core];
            Bus bus[kBlock]{};
            if (advance) {
                for (Voice& v : std::span(voices_).subspan(core * 24, 24))
                    if (v.active) render_voice(v, bus, n);
            }
            for (u32 i = 0; i < n; ++i) {
                if (muted_) bus[i] = {};
                const Stereo dry = bus[i].dry;
                Stereo wet;
                if (advance && c.hall) {
                    const Stereo echo = c.reverb.process(bus[i].wet, c.write, kHall);
                    wet = {(echo.l * c.depth.l) >> 15, (echo.r * c.depth.r) >> 15};
                }
                // LIBSD 0x1858 and CRI_ADXI 0x5bb8 put both direct inputs at 0x7fff. Each multiplication
                // rounds down independently. The dry voice sum has its own signed 16-bit boundary.
                const auto input = [](s32 x) { return (x * 0x7FFF) >> 15; };
                const Stereo stream = core == 1 ? mix[base + i] : Stereo{};
                const s32 l = clip(dry.l) + wet.l + input(previous[i].l) + input(stream.l);
                const s32 r = clip(dry.r) + wet.r + input(previous[i].r) + input(stream.r);
                peak_dry = std::max({peak_dry, std::abs(dry.l), std::abs(dry.r)});
                peak_wet = std::max({peak_wet, std::abs(wet.l), std::abs(wet.r)});
                peak_sum = std::max({peak_sum, std::abs(l), std::abs(r)});
                dry_limited += clip(dry.l) != dry.l || clip(dry.r) != dry.r;
                limited_frames += clip(l) != l || clip(r) != r;
                previous[i] = {clip((clip(l) * c.master.l) >> 14), clip((clip(r) * c.master.r) >> 14)};
            }
        }
        std::copy_n(previous, n, mix + base);
    }
    if (advance) clock_ += frames;
}

} // namespace p3fes::audio
