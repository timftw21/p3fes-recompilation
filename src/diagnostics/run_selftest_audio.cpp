// run --selftest audio: the mixer, the PS-ADPCM decoder, the ADSR envelope, the resampler, the sound kit's banks and
// sequencer and PS2RNA's output, against known answers and the game's own bank, sequence and ADX files
// (src/audio, src/system/sound.cpp, cri.cpp; knowledge/audio_rules.md). Most cases need no guest
// code: the sound kit and the mixer are driven directly. The PS2RNA and sound kit wrapper cases run a guest thread on
// the native kernel and call the bound functions through their thunks, as the services self-test does. Captures of the
// mixer's output are written to data/local/audio/ for listening.

#include <cmath>
#include <numbers>
#include <print>

#include "audio/mixer.h"
#include "audio/sound_kit.h"
#include "audio/spu.h"
#include "cpu/arena.h"
#include "cpu/guest.h"
#include "diagnostics/run.h"
#include "install/disc.h"
#include "system/guest_memory.h"
#include "system/kernel.h"
#include "system/natives.h"
#include "system/services.h"

#if P3FES_HAVE_GUEST
#include "functions.h"
#endif

using namespace p3fes::audio;
using namespace p3fes::cpu;
using namespace p3fes::system;

namespace p3fes {

namespace {

struct Result {
    std::string name;
    bool ok = false;
    std::string detail;
};
std::vector<Result>* g_results = nullptr;
fs::path g_iso;
fs::path g_audio_dir;

void expect(bool ok, std::string name, std::string detail = {}) {
    g_results->push_back({std::move(name), ok, std::move(detail)});
}
bool near(double a, double b, double tolerance) { return std::abs(a - b) <= tolerance; }

u64 fnv(const std::vector<s16>& v) {
    u64 h = 1469598103934665603ull;
    for (const s16 s : v) h = (h ^ static_cast<u16>(s)) * 1099511628211ull;
    return h;
}

// ---- PS-ADPCM ----

void adpcm_cases() {
    AdpcmState st;
    u8 block[16] = {0x0C, 0x00}; // shift 12, filter 0, no flags
    for (int i = 0; i < 14; ++i) block[2 + i] = static_cast<u8>(((2 * i + 1) & 0xF) << 4 | ((2 * i) & 0xF));
    s16 out[28];
    u8 flags = vag_decode_block(block, st, out);
    bool ok = flags == 0;
    for (int i = 0; i < 28; ++i) {
        const int nib = i & 0xF;
        ok &= out[i] == (nib >= 8 ? nib - 16 : nib);
    }
    expect(ok, "PS-ADPCM: a block of shift 12 and filter 0 decodes nibble by nibble, low nibble first, sign-extended");

    st = {};
    std::fill_n(block + 2, 14, 0x11); // every nibble 1
    block[0] = 0x1C;                  // filter 1, shift 12
    vag_decode_block(block, st, out);
    // Hand-computed from s[n] = 1 + ((60 * s[n-1] + 32) >> 6): 1, 2, 3, 4, 5, 6, 7, 8, 9, 9, 9, ...
    const s16 expected[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 9, 9, 9};
    ok = true;
    for (size_t i = 0; i < std::size(expected); ++i) ok &= out[i] == expected[i];
    expect(ok, "PS-ADPCM: filter 1 follows the 60/64 predictor (a hand-computed run 1, 2 ... 9, 9, 9)");

    st = {};
    block[0] = 0x0F; // shift 15 acts as 9
    block[1] = kVagEnd | kVagRepeat | kVagLoopStart;
    std::fill_n(block + 2, 14, 0x11);
    flags = vag_decode_block(block, st, out);
    expect(flags == 7 && out[0] == (static_cast<s16>(0x1000) >> 9),
           "PS-ADPCM: the flags come back and a shift above 12 acts as 9");

    st = {};
    block[0] = 0x04; // filter 0, shift 4: nibble 7 is 0x7000 >> 4 = 1792; filter 4 on a full-scale history must clip
    std::fill_n(block + 2, 14, 0x77);
    block[1] = 0;
    vag_decode_block(block, st, out);
    block[0] = 0x44;
    vag_decode_block(block, st, out);
    expect(std::ranges::find(out, static_cast<s16>(32767)) != std::end(out) && out[27] > 1792, "PS-ADPCM: a predictor that runs away saturates at 16 bits instead of wrapping");
}

// ---- ADSR ----

u32 ticks_until(Adsr& a, auto&& done, u32 limit = 4'000'000) {
    u32 n = 0;
    while (!done(a) && n < limit) {
        a.tick();
        ++n;
    }
    return n;
}

void adsr_cases() {
    // Linear attack, shift 10, step 0 (+7): 7 << 1 = 14 a tick, so 0x7FFF after ceil(32767 / 14) = 2341 ticks.
    Adsr a;
    a.key_on(static_cast<u16>((10 << 10) | 0x0F), 0x0000);
    const u32 t10 = ticks_until(a, [](Adsr& x) { return x.phase() != Adsr::Phase::Attack; });
    expect(t10 == 2341, "ADSR: a linear attack of shift 10 and step 0 climbs 14 a tick and takes 2,341 ticks",
           std::format("{}", t10));

    // Shift 12: a step of 7 every 2 ticks: ceil(32767 / 7) = 4,681 steps.
    a.key_on(static_cast<u16>((12 << 10) | 0x0F), 0x0000);
    const u32 t12 = ticks_until(a, [](Adsr& x) { return x.phase() != Adsr::Phase::Attack; });
    expect(t12 == 2 * 4681, "ADSR: a slower attack waits 1 << (shift - 11) ticks between steps",
           std::format("{}", t12));

    // An exponential attack is the linear one until 0x6000 and four times slower above it.
    a.key_on(static_cast<u16>(0x8000 | (11 << 10) | 0x0F), 0x0000);
    const u32 exp_total = ticks_until(a, [](Adsr& x) { return x.phase() != Adsr::Phase::Attack; });
    a.key_on(static_cast<u16>((11 << 10) | 0x0F), 0x0000);
    const u32 lin_to_6000 = ticks_until(a, [](Adsr& x) { return x.level() > 0x6000; });
    a.key_on(static_cast<u16>((11 << 10) | 0x0F), 0x0000);
    const u32 lin_total = ticks_until(a, [](Adsr& x) { return x.phase() != Adsr::Phase::Attack; });
    expect(std::abs(static_cast<s64>(exp_total) - static_cast<s64>(lin_to_6000 + 4 * (lin_total - lin_to_6000))) <= 8,
           "ADSR: an exponential attack runs at the linear rate up to 0x6000 and four times slower above it",
           std::format("{} vs {} + 4 * {}", exp_total, lin_to_6000, lin_total - lin_to_6000));

    // Decay is exponential: the time to halve the level is the same each time. Sustain level 0x800 (nibble 0): the
    // decay stops there.
    a.key_on(static_cast<u16>((0xF << 10) | (13 << 4) | 0x0), 0x0000);
    ticks_until(a, [](Adsr& x) { return x.phase() == Adsr::Phase::Decay; });
    const u32 d1 = ticks_until(a, [](Adsr& x) { return x.level() <= 0x4000; });
    const u32 d2 = ticks_until(a, [](Adsr& x) { return x.level() <= 0x2000; });
    // Each step is (-8 * level) >> 15 rounded down, so a halving takes ln 2 * 16,384 = 11,357 ticks, a little less
    // lower down.
    expect(d1 > 10000 && d1 < 12000 && d2 * 10 >= d1 * 8 && d2 <= d1,
           "ADSR: the decay is exponential (halving the level from 0x7FFF takes about 11,357 ticks, and a little less "
           "each time)",
           std::format("{} and {}", d1, d2));
    const u32 d3 = ticks_until(a, [](Adsr& x) { return x.phase() == Adsr::Phase::Sustain; });
    expect(a.phase() == Adsr::Phase::Sustain && a.level() <= 0x800 && a.level() > 0x700 && d3 > 0,
           "ADSR: the decay hands over to the sustain at the sustain level (nibble + 1) * 0x800",
           std::format("level {:#x}", a.level()));

    // Release, linear, shift 11: 8 a tick, so 0x7FFF to 0 in 4,096 ticks. A sustain that holds (increasing, at the
    // top).
    a.key_on(static_cast<u16>(0x00FF), static_cast<u16>(0x0000 | 11));
    ticks_until(a, [](Adsr& x) { return x.phase() == Adsr::Phase::Sustain; });
    for (int i = 0; i < 4; ++i) a.tick(); // the sustain's increase takes the level back to the top
    a.key_off();
    const u32 lin_rel = ticks_until(a, [](Adsr& x) { return x.finished(); });
    expect(lin_rel == 4096, "ADSR: a linear release of shift 11 falls 8 a tick and ends after 4,096 ticks",
           std::format("{}", lin_rel));
    // Exponential release (bit 5): the same step scaled by the level, so the tail is much longer.
    a.key_on(static_cast<u16>(0x00FF), static_cast<u16>(0x0020 | 11));
    ticks_until(a, [](Adsr& x) { return x.phase() == Adsr::Phase::Sustain; });
    a.key_off();
    const u32 exp_rel = ticks_until(a, [](Adsr& x) { return x.finished(); });
    expect(exp_rel > 2 * lin_rel, "ADSR: an exponential release has a long tail",
           std::format("{} against {}", exp_rel, lin_rel));
    // A key off during the attack goes straight to the release from the current level.
    a.key_on(static_cast<u16>((11 << 10) | 0x0F), static_cast<u16>(11));
    for (int i = 0; i < 1000; ++i) a.tick();
    const s32 at_off = a.level();
    a.key_off();
    const u32 from_attack = ticks_until(a, [](Adsr& x) { return x.finished(); });
    expect(from_attack == static_cast<u32>((at_off + 7) / 8) && at_off == 7000,
           "ADSR: a key off during the attack releases from the level reached",
           std::format("level {} ticks {}", at_off, from_attack));
}

// ---- The resampler and the mixer ----

// The amplitude of a tone at `frequency` in `x` (Goertzel).
double tone_level(const std::vector<float>& x, double frequency, double rate) {
    const double w = 2.0 * std::numbers::pi * frequency / rate, coeff = 2.0 * std::cos(w);
    double s1 = 0, s2 = 0;
    for (const float v : x) {
        const double s = v + coeff * s1 - s2;
        s2 = s1;
        s1 = s;
    }
    const double power = s1 * s1 + s2 * s2 - coeff * s1 * s2;
    return 2.0 * std::sqrt(std::max(power, 0.0)) / static_cast<double>(x.size());
}

std::vector<float> render_stream(Mixer& mixer, u64 frames) {
    std::vector<float> out(frames * 2);
    mixer.render(out.data(), static_cast<u32>(frames));
    return out;
}

void mixer_cases() {
    {
        Mixer mixer;
        const s16 old_samples[] = {100, 200}, samples[] = {10000, 11000, 12000, 13000};
        mixer.queue_pcm(0, 1, kSampleRate, old_samples, 2);
        mixer.close_pcm(0);
        mixer.queue_pcm(0, 2, kSampleRate, samples, 2);
        mixer.master(1, 0, 0);
        mixer.master(0, 1, 1);
        const auto out = render_stream(mixer, 2);
        expect(near(out[0], 10000 / 32768.0, 1e-6) && near(out[1], 11000 / 32768.0, 1e-6) &&
               out[2] == 0 && out[3] == 0, "a reopened stream starts with its new PCM and commands apply in timestamp order");
    }
    // CRI's driver doubles 24 kHz (A-RESAMPLE): the sample before, then the mean of the two, rounded down.
    {
        Mixer m;
        const float gain[2] = {1.0f, 1.0f}, pan[2] = {-15.0f, -15.0f};
        m.stream_config(0, 0, 1, 24000, gain, pan);
        const s16 in[] = {100, 203, -50, -51};
        m.stream_push(0, 0, in, 4);
        const std::vector<float> out = render_stream(m, 8);
        const s32 expected[] = {0, 50, 100, 151, 203, 76, -50, -51};
        bool ok = true;
        for (size_t i = 0; i < std::size(expected); ++i) ok &= near(out[2 * i] * 32768.0, expected[i], 1e-3);
        expect(ok, "resampler: a 24 kHz stream is doubled as CRI's driver does it, in whole numbers");
    }
    // The same on a 3 kHz sine: a straight line keeps (1 + cos(2 pi 3 / 48)) / 2 of it and leaves the rest as its image
    // at 21 kHz.
    {
        Mixer m;
        const float gain[2] = {1.0f, 1.0f}, pan[2] = {-15.0f, -15.0f};
        m.stream_config(0, 0, 1, 24000, gain, pan);
        std::vector<s16> sine(24000);
        for (size_t i = 0; i < sine.size(); ++i)
            sine[i] = static_cast<s16>(
                std::lround(16000.0 * std::sin(2.0 * std::numbers::pi * 3000.0 * static_cast<double>(i) / 24000.0)));
        m.stream_push(0, 0, sine.data(), static_cast<u32>(sine.size()));
        const std::vector<float> out = render_stream(m, 47000);
        std::vector<float> left(out.size() / 2);
        for (size_t i = 0; i < left.size(); ++i) left[i] = out[2 * i];
        std::vector<float> body(left.begin() + 2000, left.begin() + 44000);
        const double main_tone = tone_level(body, 3000.0, 48000.0), image = tone_level(body, 21000.0, 48000.0);
        const double kept = (1.0 + std::cos(2.0 * std::numbers::pi * 3.0 / 48.0)) / 2.0, full = 16000.0 / 32768.0;
        expect(near(main_tone, full * kept, 0.001) && near(image, full * (1.0 - kept), 0.001),
               "resampler: a 3 kHz tone and its 21 kHz image come out at the levels of the driver's straight line",
               std::format("{:.4f} and {:.4f}", main_tone, image));
    }
    // 48 kHz is a straight copy, with a gain per channel and the pan law.
    {
        Mixer m;
        const float gain[2] = {1.0f, 1.0f}, pan[2] = {0.0f, 0.0f};
        m.stream_config(0, 0, 2, 48000, gain, pan);
        std::vector<s16> half(2000, 16384);
        m.stream_push(0, 0, half.data(), 2000);
        m.stream_push(0, 1, half.data(), 2000);
        const std::vector<float> out = render_stream(m, 1000);
        // Both channels centred: each is 0.5 * cos(45 degrees) on each side, 0.7071 in all.
        expect(near(out[1000], 0.5 * std::numbers::sqrt2, 1e-4) && near(out[1001], 0.5 * std::numbers::sqrt2, 1e-4),
               "mixer: two centred half-scale channels give 0.7071 on each side (constant-power pan)",
               std::format("{} {}", out[1000], out[1001]));
        Mixer m2;
        const float g2[2] = {0.1f, 0.1f}, hard[2] = {-15.0f, 15.0f};
        m2.stream_config(0, 0, 2, 48000, g2, hard);
        m2.stream_push(0, 0, half.data(), 2000);
        m2.stream_push(0, 1, half.data(), 2000);
        const std::vector<float> o2 = render_stream(m2, 100);
        expect(near(o2[100], 0.05, 1e-5) && near(o2[101], 0.05, 1e-5),
               "mixer: a gain of 0.1 (-20 dB) with channel 0 left and channel 1 right gives 0.05 on each side");
        // The command's time: a gain change posted for sample 50 applies from there.
        Mixer m3;
        const float g3[2] = {1.0f, 1.0f}, c3[2] = {-15.0f, -15.0f};
        m3.stream_config(0, 0, 1, 48000, g3, c3);
        m3.stream_push(0, 0, half.data(), 2000);
        const float g4[2] = {0.5f, 0.5f};
        m3.stream_config(50, 0, 1, 48000, g4, c3);
        const std::vector<float> o3 = render_stream(m3, 100);
        expect(near(o3[2 * 49], 0.5, 1e-5) && near(o3[2 * 50], 0.25, 1e-5),
               "mixer: a command applies at the sample it is stamped with (49: 0.5, 50: 0.25)");
        // Underrun: a stream with nothing queued plays silence and counts it.
        Mixer m5;
        m5.stream_config(0, 0, 1, 48000, g3, c3);
        const s16 ten[10] = {1000, 1000, 1000, 1000, 1000, 1000, 1000, 1000, 1000, 1000};
        m5.stream_push(0, 0, ten, 10);
        const std::vector<float> o5 = render_stream(m5, 64);
        expect(o5[2 * 5] > 0.0f && o5[2 * 20] == 0.0f && m5.stats().stream_underruns == 1,
               "mixer: a stream that runs out of samples goes silent and the underrun is counted once");
        // The play switch (A-RNA-PCM): samples pushed to a held stream wait, and play from their first at the stamped
        // sample, so PS2RNA's transfers can run ahead of its consumption without being heard early or starving.
        Mixer m7;
        m7.stream_config(0, 0, 1, 48000, g3, c3);
        m7.stream_play(0, 0, false);
        std::vector<s16> ramp(200);
        for (size_t i = 0; i < ramp.size(); ++i) ramp[i] = static_cast<s16>(100 * (i + 1));
        m7.stream_push(0, 0, ramp.data(), static_cast<u32>(ramp.size()));
        m7.stream_play(40, 0, true);
        m7.stream_play(90, 0, false);
        const std::vector<float> o7 = render_stream(m7, 120);
        expect(o7[2 * 39] == 0.0f && near(o7[2 * 40], 100.0 / 32768.0, 1e-6) &&
                   near(o7[2 * 89], 5000.0 / 32768.0, 1e-6) && o7[2 * 90] == 0.0f && m7.stats().stream_underruns == 0,
               "mixer: a held stream keeps what was pushed and plays it from its first sample when switched on",
               std::format("{} {} {} {}", o7[2 * 39], o7[2 * 40], o7[2 * 89], o7[2 * 90]));
        // The end of a stream: once the producer says everything is queued, running dry is not an underrun.
        Mixer m8;
        m8.queue_pcm(kMovieSlot, 1, 48000, ten, 10);
        m8.end_pcm(kMovieSlot);
        const std::vector<float> o8 = render_stream(m8, 64);
        expect(o8[2 * 5] > 0.0f && o8[2 * 20] == 0.0f && m8.stats().stream_underruns == 0,
               "mixer: a stream that runs out after its producer ended it is not counted as an underrun");
        // queue_pcm: interleaved stereo at 24 kHz (left 16384, right -16384) and mono at 48 kHz, set up by the first
        // call.
        {
            Mixer q;
            std::vector<s16> pcm(2 * 2000);
            for (size_t i = 0; i < 2000; ++i) pcm[2 * i] = 16384, pcm[2 * i + 1] = -16384;
            q.queue_pcm(kMovieSlot, 2, 24000, pcm.data(), 2000);
            std::vector<float> out(2 * 2000);
            q.pull(out.data(), 2000);
            expect(near(out[2 * 1000], 0.5, 0.01) && near(out[2 * 1000 + 1], -0.5, 0.01),
                   "mixer: queue_pcm takes interleaved stereo at 24 kHz (channel 0 on the left, channel 1 on the "
                   "right) and pull returns it at 48 kHz",
                   std::format("{} {}", out[2000], out[2001]));
            Mixer q2;
            std::vector<s16> mono(1000, 16384);
            q2.queue_pcm(kMovieSlot, 1, 48000, mono.data(), 1000);
            std::vector<float> o2(2 * 500);
            q2.pull(o2.data(), 500);
            expect(near(o2[2 * 300], 0.5 / std::numbers::sqrt2, 1e-4) &&
                       near(o2[2 * 300 + 1], 0.5 / std::numbers::sqrt2, 1e-4),
                   "mixer: queue_pcm puts a mono stream in the centre", std::format("{} {}", o2[600], o2[601]));
        }
        // Master volume.
        Mixer m6;
        m6.stream_config(0, 0, 2, 48000, g3, hard);
        m6.stream_push(0, 0, half.data(), 2000);
        m6.stream_push(0, 1, half.data(), 2000);
        m6.master(0, 0.5f, 0.25f);
        const std::vector<float> o6 = render_stream(m6, 10);
        expect(near(o6[2], 0.25, 1e-6) && near(o6[3], 0.125, 1e-6),
               "mixer: the master volume scales left and right, each by its own",
               std::format("{} {}", o6[2], o6[3]));
    }
}

// ---- Play's clock (A-LIVE) ----

// An EE that works once a blank and a device that pulls 480 frames every 10 ms of its own clock, but not in a gap: a
// 48 kHz stream as PS2RNA feeds it on the left, and a one-block voice for each of `posts` on the right.
struct LiveRun {
    std::vector<double> heard; // ms from each voice's EE time to its sound
    double jump = 0;           // the largest break in the stream's sine
    double lag_ms = 0;         // how far the stream fell behind the counter since its first second
    u64 underruns = 0, late = 0;
    s64 owed = 0; // what the mixer still means to make up at the end
};

LiveRun live_run(double seconds, double device, double gap_from, double gap_to, const std::vector<double>& posts) {
    Mixer m;
    std::vector<u8> memory(64, 0x77);
    memory[0] = 0, memory[1] = kVagEnd;
    m.bind_sound_memory(memory.data(), static_cast<u32>(memory.size()));
    m.go_live(kSampleRate);
    const float gain[2] = {1.0f, 1.0f}, pan[2] = {-15.0f, -15.0f};
    m.stream_config(0, 0, 1, kSampleRate, gain, pan);
    m.stream_play(0, 0, false);
    LiveRun out;
    const double blank = 1001.0 / 60000.0, w = 2.0 * std::numbers::pi * 997.0 / kSampleRate;
    u64 pushed = 0, blanks = 0, lags = 0;
    u32 fill = 0;
    double owed = 0, x1 = 0, x2 = 0, next_pull = 0.004, first_lag = 0;
    size_t posted = 0;
    std::vector<double> onsets;
    std::vector<float> buffer(960);
    for (;;) {
        const double next_blank = static_cast<double>(blanks) * blank;
        if (std::min(next_blank, next_pull) >= seconds) break;
        if (next_blank <= next_pull) {
            const u64 now = kSampleRate + static_cast<u64>(next_blank * kSampleRate);
            // Events of the interval just run, as the sequencer posts them, then the time they are complete to.
            for (; posted < posts.size() && posts[posted] <= next_blank; ++posted) {
                VoiceStart v;
                v.end = kVagBlockBytes;
                v.gain_r = 1;
                m.voice_on(kSampleRate + static_cast<u64>(posts[posted] * kSampleRate), v);
            }
            m.publish(now);
            if (blanks == 10) m.stream_play(now, 0, true);
            if (blanks > 10) {
                owed += blank * kSampleRate;
                fill -= static_cast<u32>(owed);
                owed -= static_cast<u32>(owed);
            }
            std::vector<s16> pcm((8192 - fill) / 32 * 32);
            for (s16& s : pcm) s = static_cast<s16>(std::lround(16000.0 * std::sin(w * static_cast<double>(pushed++))));
            m.stream_push(0, 0, pcm.data(), static_cast<u32>(pcm.size()));
            fill += static_cast<u32>(pcm.size());
            if (blanks >= 10) m.stream_queued(0, fill);
            ++blanks;
        } else {
            if (next_pull < gap_from || next_pull >= gap_to) {
                m.pull(buffer.data(), 480);
                for (u32 i = 0; i < 480; ++i) {
                    const double t = next_pull + i / 48000.0; // a voice sounds for 0.6 ms
                    if (buffer[2 * i + 1] > 0.003f && (onsets.empty() || t > onsets.back() + 0.005))
                        onsets.push_back(t);
                    const double x = buffer[2 * i];
                    // A sine continues as 2 cos(w) x1 - x2. The gap itself is a break; what follows must not be.
                    if (next_pull > 0.5 && (next_pull < gap_from || next_pull > gap_to + 0.02))
                        out.jump = std::max(out.jump, std::abs(x - 2.0 * std::cos(w) * x1 + x2));
                    x2 = x1, x1 = x;
                }
                const StreamSlot& s = m.stream(0);
                const double lag = static_cast<double>(static_cast<s64>(s.consumed.load() - s.channel[0].pos)) / 48.0;
                if (next_pull > 0.5 && next_pull < 1.5) first_lag += lag, ++lags;
                else out.lag_ms = out.lag_ms * 0.98 + lag * 0.02;
            }
            next_pull += 0.01 / device;
        }
    }
    out.lag_ms -= first_lag / static_cast<double>(std::max<u64>(lags, 1));
    for (size_t i = 0; i < onsets.size() && i < posts.size(); ++i) out.heard.push_back((onsets[i] - posts[i]) * 1000.0);
    out.underruns = m.stats().stream_underruns;
    out.late = m.stats().commands_late;
    out.owed = m.stream(0).drift.owed;
    return out;
}

std::string describe(const LiveRun& r) {
    std::string text = std::format("jump {:.4f} lag {:.1f} ms, {} underruns, {} late, delays", r.jump, r.lag_ms,
                                   r.underruns, r.late);
    for (const double d : r.heard) text += std::format(" {:.1f}", d);
    return text;
}

void live_cases() {
    const auto spread = [](const LiveRun& r) {
        const auto [low, high] = std::ranges::minmax(r.heard);
        return high - low;
    };
    // Notes 30 and 40 ms apart, as COMSE 0/10 has them, fall anywhere between the blanks.
    const std::vector<double> rhythm = {2.0, 2.03, 2.07, 2.10, 2.14, 2.17, 2.21, 2.24};
    const LiveRun steady = live_run(20, 1, 0, 0, rhythm);
    expect(steady.heard.size() == rhythm.size() && spread(steady) < 0.1 && steady.heard[0] > 16 &&
               steady.heard[0] < 32 && !steady.late,
           "play: notes keep their spacing, all late by the same blank and device period", describe(steady));
    expect(steady.jump < 0.001 && std::abs(steady.lag_ms) < 5 && !steady.owed && !steady.underruns,
           "play: nothing is done to a stream while the clocks agree", describe(steady));
    const LiveRun closed = live_run(8, 1, 3.0, 3.3, {2.0, 4.0, 7.0});
    expect(closed.heard.size() == 3 && spread(closed) < 2 && closed.jump < 0.001 && std::abs(closed.lag_ms) < 5,
           "play: a device closed for 0.3 s delays neither the notes after it nor the stream", describe(closed));
    const LiveRun slow = live_run(300, 1 - 500e-6, 0, 0, {2.0, 298.0});
    expect(slow.heard.size() == 2 && slow.heard[1] < 45 && std::abs(slow.lag_ms) < 5 && slow.jump < 0.003,
           "play: a device clock 500 ppm slow (150 ms in 5 minutes) is made up without a click", describe(slow));
    const LiveRun fast = live_run(300, 1 + 500e-6, 0, 0, {2.0, 298.0});
    expect(fast.heard.size() == 2 && spread(fast) < 5 && std::abs(fast.lag_ms) < 5 && fast.jump < 0.003 &&
               !fast.underruns,
           "play: a device clock 500 ppm fast does not run the stream dry", describe(fast));
}

// ---- Hand-built sound-kit data ----

struct Bytes {
    std::vector<u8> v;
    void u8_(u32 x) { v.push_back(static_cast<u8>(x)); }
    void u16_(u32 x) {
        u8_(x);
        u8_(x >> 8);
    }
    void u32_(u32 x) {
        u16_(x);
        u16_(x >> 16);
    }
    void id(const char* s) { v.insert(v.end(), s, s + 8); }
    void at32(size_t at, u32 x) { std::memcpy(&v[at], &x, 4); }
};

// A bank HD with one Setb set of `tones` tones (tone i: vag 0, volume 127, centred, the given ADSR), one VAG at rate
// `rate`.
std::vector<u8> make_hd(u32 rate, u16 adsr1, u16 adsr2, u32 tones = 4, u32 bd_size = 0x100) {
    Bytes b;
    b.id("IECSsreV");
    b.u32_(0x10);
    b.u32_(0x00020000);
    b.id("IECSdaeH");
    b.u32_(0x40);
    b.u32_(0); // file size patched below
    b.u32_(bd_size);
    b.u32_(0xFFFFFFFF);
    b.u32_(0xFFFFFFFF);
    b.u32_(0xFFFFFFFF);
    b.u32_(0x50); // Vagi
    b.u32_(0xB0); // Setb
    while (b.v.size() < 0x50) b.u8_(0xFF);
    b.id("IECSigaV");
    b.u32_(0x60);
    b.u32_(0); // chunk size, max vag 0
    b.u32_(0x14);
    b.u32_(0);
    b.u16_(rate);
    b.u8_(0);
    b.u8_(0xFF);
    while (b.v.size() < 0xB0) b.u8_(0);
    const size_t setb = b.v.size();
    b.id("IECSbteS");
    b.u32_(0);
    b.u32_(0);
    b.u32_(0x14); // size patched, max 0, the set table at +0x14
    b.u32_(0);
    b.u32_(0x20); // one set at +0x20
    b.u32_(0);
    b.u32_(8); // the set header: its size, a record's size, the lowest and highest tone
    b.u8_(50);
    b.u8_(0);
    b.u8_(tones - 1);
    b.u8_(0xFF);
    for (u32 t = 0; t < tones; ++t) {
        const size_t r = b.v.size();
        for (int i = 0; i < 50; ++i) b.u8_(0); // vag 0
        b.v[r + 3] = 0x7F;
        b.v[r + 4] = 0x40;
        b.v[r + 9] = 10;
        b.v[r + 13] = 0x03;
        std::memcpy(&b.v[r + 14], &adsr1, 2);
        std::memcpy(&b.v[r + 16], &adsr2, 2);
    }
    b.at32(setb + 8, static_cast<u32>(b.v.size() - setb));
    b.at32(0x1C, static_cast<u32>(b.v.size()));
    return b.v;
}

// Tone `t`'s record in what make_hd made.
u8* tone_record(std::vector<u8>& hd, u32 t) { return &hd[0xD8 + size_t{50} * t]; }

// A sound-effect SQ with one set of sequences: each is a list of events (delta quantity first), 1000 ticks a second.
std::vector<u8> make_sq(const std::vector<std::vector<u8>>& sequences) {
    Bytes b;
    b.id("IECSsreV");
    b.u32_(0x10);
    b.u32_(0x00020000);
    b.id("IECSuqeS");
    b.u32_(0x20);
    b.u32_(0);
    b.u32_(0xFFFFFFFF);
    b.u32_(0xFFFFFFFF);
    b.u32_(0x30);
    b.u32_(0xFFFFFFFF);
    const size_t chunk = b.v.size();
    b.id("IECSqseS");
    b.u32_(0);
    b.u32_(0); // size patched, max 0 (one set)
    b.u32_(0x10);
    b.u8_(0x7F);
    b.u8_(0x40);
    b.u16_(1000);
    b.u32_(0xFFFFFFFF);
    b.u32_(0xFFFFFFFF); // the default header
    const size_t set_table = b.v.size();
    b.u32_(0); // the set's offset, patched
    const size_t set = b.v.size();
    b.at32(set_table, static_cast<u32>(set - chunk));
    b.u32_(static_cast<u32>(sequences.size() - 1));
    b.u32_(0x0C);
    b.u8_(0x7F);
    b.u8_(0x40);
    b.u16_(1000);
    b.u32_(0xFFFFFFFF);
    const size_t offsets = b.v.size();
    for (size_t i = 0; i < sequences.size(); ++i) b.u32_(0);
    for (size_t i = 0; i < sequences.size(); ++i) {
        b.at32(offsets + 4 * i, static_cast<u32>(b.v.size() - chunk));
        b.u32_(0x10);
        b.u8_(0x7F);
        b.u8_(0x40);
        b.u16_(1000);
        b.u32_(static_cast<u32>(sequences[i].size()));
        b.u32_(0);
        b.v.insert(b.v.end(), sequences[i].begin(), sequences[i].end());
        while (b.v.size() % 16) b.u8_(0);
    }
    b.at32(chunk + 8, static_cast<u32>(b.v.size() - chunk));
    b.at32(0x1C, static_cast<u32>(b.v.size()));
    return b.v;
}

// A VAG block: filter 0, shift 12, nibbles `value` (the same all through), with the given flags.
void put_block(std::vector<u8>& mem, size_t at, u8 value, u8 flags) {
    mem[at] = 0x0C;
    mem[at + 1] = flags;
    for (int i = 0; i < 14; ++i) mem[at + 2 + i] = static_cast<u8>(value << 4 | value);
}

// The kit, a bank in sound memory at 0x5010 and sequence data, wired the way sound.cpp does it.
struct KitRig {
    Mixer mixer;
    SoundKit kit{mixer};
    std::vector<u8> memory = std::vector<u8>(2u << 20);
    std::string error;
    KitRig() {
        mixer.set_virtual(true);
        mixer.bind_sound_memory(memory.data(), static_cast<u32>(memory.size()));
    }
};

void kit_cases() {
    // The events the SE grammar knows, decoded from bytes.
    {
        const u8 trigger[] = {0x90, 0x02, 0x7F, 0x50}, release[] = {0xA0, 0x01, 0x72, 0x00},
                 ramp[] = {0xB0, 0x02, 0x50, 0x0F, 0x87, 0x68, 0x90, 0x01}, end[] = {0xFF};
        SeEvent e;
        bool ok = decode_se_event(trigger, trigger + 4, e) && e.kind == SeEvent::Trigger && e.tone == 2 * 128 + 0x7F &&
                  e.value == 0x50 && e.length == 4;
        ok &= decode_se_event(release, release + 4, e) && e.kind == SeEvent::Release && e.tone == 128 + 0x72;
        ok &= decode_se_event(ramp, ramp + 8, e) && e.kind == SeEvent::Ramp && e.length == 8 && e.duration == 1000 && e.amount == 400;
        ok &= decode_se_event(end, end + 1, e) && e.kind == SeEvent::End;
        const u8* p = ramp + 4;
        ok &= read_vlq(p, ramp + 8) == 1000 && p == ramp + 6;
        expect(ok, "sound kit: a trigger is 0x90 and a 14-bit tone number and velocity, a release 0xA0, a ramp has a "
                   "tone, a parameter, a quantity and 16 bits");
    }
    // Sequence timing: triggers at 0, 300 and a release at 600 ticks (1,000 ticks a second) from the start sample.
    {
        KitRig r;
        const std::vector<u8> hd = make_hd(48000, 0x00FF, 0x0000 | 0x1F);
        const std::vector<u8> sq = make_sq({{0x00, 0x90, 0x00, 0x00, 0x7F, 0x82, 0x2C, 0x90, 0x00, 0x01, 0x40, 0x82,
                                             0x2C, 0xA0, 0x00, 0x00, 0x00, 0x00, 0xFF}});
        put_block(r.memory, 0x5010, 5, kVagLoopStart | kVagEnd | kVagRepeat);
        const bool hd_ok = r.kit.bank_hd(0, hd, r.error);
        r.kit.bank_bd(0, 0x5010, 0x100);
        const bool sq_ok = r.kit.data_created(0, sq, r.error);
        const u64 start = 96000;
        r.kit.start(3, 0, 0, 0, 0, 0, start);
        r.kit.advance(start + 14399);
        const u64 t0 = r.kit.triggers;
        r.kit.advance(start + 14400);
        const u64 t1 = r.kit.triggers;
        r.kit.advance(start + 28799);
        const u64 rel0 = r.kit.releases;
        const bool active_before = r.kit.active(3, 0);
        r.kit.advance(start + 28800);
        expect(hd_ok && sq_ok && t0 == 1 && t1 == 2 && rel0 == 0 && r.kit.releases == 1 && active_before &&
                   !r.kit.active(3, 0) && r.kit.sequences_ended == 1,
               "sound kit: events happen at their tick (1,000 a second = 48 samples a tick) and the sequence ends with "
               "its end event",
               std::format("{} {} {} {} {} {}", hd_ok, sq_ok, t0, t1, rel0, r.kit.releases));
    }
    // Voices: the sequence starts voices that play, a looped sample goes on, a key off releases it, a sample with the
    // end flag stops.
    {
        KitRig r;
        const std::vector<u8> hd = make_hd(48000, 0x00FF, 0x0000 | 11);
        const std::vector<u8> sq =
            make_sq({{0x00, 0x90, 0x00, 0x00, 0x7F, 0x87, 0x68, 0xA0, 0x00, 0x00, 0x00, 0x00, 0xFF},
                     {0x00, 0x90, 0x00, 0x01, 0x7F, 0x00, 0xFF}});
        put_block(r.memory, 0x5010, 5, kVagLoopStart | kVagEnd | kVagRepeat); // tone 0: a looped block
        put_block(r.memory, 0x5020, 5, kVagEnd);                              // tone 1 plays vag 0 too: see below
        r.kit.bank_hd(0, hd, r.error);
        r.kit.bank_bd(0, 0x5010, 0x100);
        r.kit.data_created(0, sq, r.error);
        r.kit.start(0, 0, 0, 0, 0, 0, 0);
        r.kit.advance(0);
        r.mixer.advance_to(4800);
        const u32 playing = r.mixer.synth().active_voices();
        r.mixer.advance_to(48000);
        const u32 at_one_second = r.mixer.synth().active_voices();
        r.kit.advance(48000);
        r.mixer.advance_to(48000 + 1000);
        const u32 releasing = r.mixer.synth().active_voices();
        r.mixer.advance_to(48000 + 6000); // a release of shift 11 falls 8 a tick: 4,096 ticks
        const u32 gone = r.mixer.synth().active_voices();
        expect(playing == 1 && at_one_second == 1 && releasing == 1 && gone == 0,
               "sound kit: a looped voice plays until the sequence releases it and ends when its release has run out",
               std::format("{} {} {} {}", playing, at_one_second, releasing, gone));
        // A sequence stopped by the game releases its voices.
        KitRig r2;
        r2.kit.bank_hd(0, hd, r2.error);
        r2.kit.bank_bd(0, 0x5010, 0x100);
        r2.kit.data_created(0, sq, r2.error);
        put_block(r2.memory, 0x5010, 5, kVagLoopStart | kVagEnd | kVagRepeat);
        r2.kit.start(1, 0, 0, 0, 0, 0, 0);
        r2.kit.advance(100);
        r2.mixer.advance_to(1000);
        const u32 before_stop = r2.mixer.synth().active_voices();
        const bool stopped = r2.kit.stop(1, 0, 1000);
        const bool again = r2.kit.stop(1, 0, 1000);
        r2.mixer.advance_to(1000 + 6000);
        expect(before_stop == 1 && stopped && !again && r2.mixer.synth().active_voices() == 0,
               "sound kit: stopping a sequence releases its voices, and stopping it again is refused");
        // A sample with the end flag and no repeat is over after its 28 samples: the voice ends when the data does.
        KitRig r3;
        const std::vector<u8> sq3 = make_sq({{0x00, 0x90, 0x00, 0x00, 0x7F, 0x00, 0xFF}});
        r3.kit.bank_hd(0, hd, r3.error);
        r3.kit.bank_bd(0, 0x5010, 0x100);
        r3.kit.data_created(0, sq3, r3.error);
        put_block(r3.memory, 0x5010, 5, kVagEnd);
        r3.kit.start(0, 0, 0, 0, 0, 0, 0);
        r3.kit.advance(10);
        r3.mixer.advance_to(20);
        const u32 early = r3.mixer.synth().active_voices();
        r3.mixer.advance_to(200);
        expect(early == 1 && r3.mixer.synth().active_voices() == 0,
               "sound kit: a voice whose sample has the end flag and no repeat ends with its data");
    }
    // Queued events retain valid data across a failed replacement and are cancelled when that data is deleted.
    {
        KitRig rig;
        const auto hd = make_hd(48000, 0xFF, 0);
        const auto sq = make_sq({{0, 0x90, 0, 0, 127, 1, 0xFF}});
        bool ok = rig.kit.bank_hd(0, hd, rig.error) && rig.kit.data_created(0, sq, rig.error);
        rig.kit.start(0, 0, 0, 0, 0, 0, 0);
        ok &= !rig.kit.bank_hd(0, std::span(hd).first(32), rig.error);
        ok &= !rig.kit.data_created(0, std::span(sq).first(sq.size() - 1), rig.error);
        rig.kit.advance(0);
        ok &= rig.kit.active(0, 0) && rig.kit.missing_tones == 1; // BD has not arrived
        rig.kit.data_deleted(0);
        expect(ok && !rig.kit.active(0, 0) && rig.kit.bank(0)->vags.size() == 1,
               "a failed bank or sequence replacement preserves the playing instance, and deletion stops it");
    }
    // Pitch: a looped 28-sample block repeats every 28 output samples at 0x1000 and every 56 at 0x0800.
    {
        for (const u32 rate : {48000u, 24000u}) {
            KitRig r;
            std::vector<u8> hd = make_hd(rate, 0x00FF, 0x0000 | 11);
            // A block whose nibbles differ, so that the loop has a shape.
            put_block(r.memory, 0x5010, 0, kVagLoopStart | kVagEnd | kVagRepeat);
            r.memory[0x5010] = 4; // Exercise pitch with an audible waveform after integer interpolation.
            for (int i = 0; i < 14; ++i)
                r.memory[0x5010 + 2 + i] = static_cast<u8>(((i * 3 + 1) & 0xF) << 4 | ((i * 5) & 0xF));
            const std::vector<u8> sq = make_sq({{0x00, 0x90, 0x00, 0x00, 0x7F, 0x00, 0xFF}});
            r.kit.bank_hd(0, hd, r.error);
            r.kit.bank_bd(0, 0x5010, 0x100);
            r.kit.data_created(0, sq, r.error);
            r.kit.start(0, 0, 0, 0, 0, 0, 0);
            r.kit.advance(0);
            const std::vector<float> out = render_stream(r.mixer, 1000);
            const u32 period = rate == 48000 ? 28 : 56;
            bool periodic = true, varies = false;
            for (u32 n = 100; n + period < 900; ++n) {
                periodic &= near(out[2 * n], out[2 * (n + period)], 1e-5);
                varies |= std::abs(out[2 * n] - out[2 * (n + 1)]) > 1e-4;
            }
            expect(periodic && varies, std::format("synthesizer: a {} Hz sample plays at the pitch it has (the loop of "
                                                   "28 samples repeats every {} output samples)",
                                                   rate, period));
        }
    }
    // The pan law and the volumes of a trigger: velocity 0x40 is half as loud as 0x7F, and a tone on the right is
    // silent on the left.
    {
        KitRig r;
        std::vector<u8> hd = make_hd(48000, 0x00FF, 0x0000 | 11);
        put_block(r.memory, 0x5010, 5, kVagLoopStart | kVagEnd | kVagRepeat);
        r.kit.bank_hd(0, hd, r.error);
        r.kit.bank_bd(0, 0x5010, 0x100);
        const std::vector<u8> sq =
            make_sq({{0x00, 0x90, 0x00, 0x00, 0x7F, 0x00, 0xFF}, {0x00, 0x90, 0x00, 0x00, 0x40, 0x00, 0xFF}});
        r.kit.data_created(0, sq, r.error);
        r.kit.start(0, 0, 0, 0, 0, 0, 0);
        r.kit.advance(0);
        const std::vector<float> loud = render_stream(r.mixer, 600);
        KitRig q;
        put_block(q.memory, 0x5010, 5, kVagLoopStart | kVagEnd | kVagRepeat);
        q.kit.bank_hd(0, hd, q.error);
        q.kit.bank_bd(0, 0x5010, 0x100);
        q.kit.data_created(0, sq, q.error);
        q.kit.start(0, 0, 0, 0, 0, 1, 0);
        q.kit.advance(0);
        const std::vector<float> soft = render_stream(q.mixer, 600);
        double a = 0, b = 0;
        for (u32 n = 300; n < 600; ++n) a += std::abs(loud[2 * n]), b += std::abs(soft[2 * n]);
        expect(a > 0 && near(b / a, 64.0 / 127.0, 0.01),
               "synthesizer: a trigger's velocity scales the voice linearly (0x40 against 0x7F)",
               std::format("{:.4f}", b / a));
    }
}

// ---- The kit's rules (MODHSYN, MODSESQ) ----

// Tone 0 of a hand-built bank playing a loop, with one change to its record.
struct ToneRig : KitRig {
    template<class F> ToneRig(const std::vector<std::vector<u8>>& sequences, F change, bool shaped = false) {
        std::vector<u8> hd = make_hd(48000, 0x00FF, 0x1FC0); // a sustain that holds
        change(tone_record(hd, 0));
        put_block(memory, 0x5010, 7, kVagLoopStart | kVagEnd | kVagRepeat);
        memory[0x5010] = 0; // 28,672 throughout
        for (int i = 0; shaped && i < 14; ++i)
            memory[0x5010 + 2 + i] = static_cast<u8>(((i * 3 + 1) & 0xF) << 4 | ((i * 5) & 0xF));
        kit.bank_hd(0, hd, error);
        kit.bank_bd(0, 0x5010, 0x100);
        kit.data_created(0, make_sq(sequences), error);
    }
    std::vector<float> play(u32 frames) {
        kit.start(0, 0, 0, 0, 0, 0, 0);
        kit.advance(frames);
        return render_stream(mixer, frames);
    }
};

// Whether the left side repeats every `period` frames of [from, to).
bool repeats(const std::vector<float>& x, u32 period, u32 from, u32 to) {
    bool same = true, varies = false;
    for (u32 n = from; n + period < to; ++n) {
        same &= near(x[2 * n], x[2 * (n + period)], 1e-4);
        varies |= std::abs(x[2 * n] - x[2 * (n + period / 2)]) > 1e-3;
    }
    return same && varies;
}

void kit_rule_cases() {
    const std::vector<std::vector<u8>> once = {{0x00, 0x90, 0x00, 0x00, 0x7F, 0x00, 0xFF}};
    const auto as_is = [](u8*) {};
    const double sample = 28672.0 / 32768.0 * 0.9959; // what the four Gaussian taps of phase 0 add up to
    // A-VOLUME: 127 and 127 are 0x3F01 of the 0x4000 that is full scale.
    {
        ToneRig r(once, as_is);
        const std::vector<float> out = r.play(1000);
        expect(near(out[2 * 900], sample * 0x3F01 / 0x4000, 0.001) && near(out[2 * 900 + 1], out[2 * 900], 1e-6),
               "sound kit: a tone at full volume and velocity plays its samples at 0x3F01 / 0x4000 on both sides",
               std::format("{:.4f}", out[2 * 900]));
    }
    // A-LFO: a square tremolo of 80 ms and 60/128 steps every 200 frames, low for the first half (9 of 19 steps).
    {
        const auto tremolo = [](u8 volume) {
            return [volume](u8* tone) {
                tone[3] = volume, tone[19] = 4, tone[26] = 80, tone[32] = tone[33] = 60, tone[49] = 0x10;
            };
        };
        ToneRig r(once, tremolo(64)), loud(once, tremolo(127));
        const std::vector<float> out = r.play(4000), top = loud.play(4000);
        const double level = sample * 127 * 64 / 16384, low = level * (1 - 60 / 128.0), high = level * (1 + 60 / 128.0);
        expect(near(out[2 * 190], level, 0.001) && near(out[2 * 210], low, 0.001) && near(out[2 * 1990], low, 0.001) &&
                   near(out[2 * 2010], high, 0.001) && near(top[2 * 2010], sample, 0.001),
               "sound kit: a tone's tremolo steps with the kit's 240 Hz timer and ends at the volume register's top",
               std::format("{:.4f} {:.4f} {:.4f} {:.4f} {:.4f}", out[2 * 190], out[2 * 210], out[2 * 1990],
                           out[2 * 2010], top[2 * 2010]));
        // A square vibrato of an octave either way: 100 ms are 24 steps, the first 12 low.
        ToneRig v(once, [](u8* tone) {
            tone[18] = 4, tone[24] = 100, tone[28] = tone[30] = 0x00, tone[29] = tone[31] = 0x06, tone[49] = 0x01;
        }, true);
        const std::vector<float> octave = v.play(4800);
        expect(repeats(octave, 28, 60, 199) && repeats(octave, 56, 300, 2500) && repeats(octave, 14, 2700, 4700),
               "sound kit: a tone's vibrato of 1,536/128 semitones plays an octave lower, then an octave higher");
        Lfo triangle, faded;
        triangle.start({3, 100, 0, 128, 64});
        faded.start({4, 100, 1000, 0x100, 0x100});
        std::vector<s32> t, f;
        for (int i = 0; i < 24; ++i) t.push_back(triangle.tick()), f.push_back(faded.tick());
        expect(t[0] == 2730 * 128 && t[6] == 13658 * 128 && t[17] == -16372 * 64 && t[18] == -13666 * 64 && f[0] == 0 &&
                   f[10] == -(0x4000 * 2730 / 0x10000) * 0x100 && f[20] == (0x4000 * 5460 / 0x10000) * 0x100,
               "sound kit: the triangle's halves take their own depth and a fade brings the depth in over its time",
               std::format("{} {} {} {} {} {} {}", t[0], t[6], t[17], t[18], f[0], f[10], f[20]));
    }
    // F-SE-EVENTS: a slide of 1,200 cents in 100 ms, up and then down again.
    {
        ToneRig r({{0x00, 0x90, 0x00, 0x00, 0x7F, 0x64, 0xB0, 0x00, 0x00, 0x0E, 0x64, 0xB0, 0x04, 0x81, 0x48, 0xB0,
                    0x00, 0x00, 0x0F, 0x64, 0xB0, 0x04, 0x00, 0xFF}}, as_is, true);
        const std::vector<float> out = r.play(24000);
        expect(repeats(out, 28, 1000, 4700) && repeats(out, 14, 9700, 14300) && repeats(out, 28, 19300, 23900),
               "sound kit: a pitch slide goes up by its cents in its time, stays there, and comes down again");
    }
    // A-VAG: a loop that starts in the second of three blocks never plays the first again.
    {
        ToneRig r(once, as_is);
        put_block(r.memory, 0x5010, 7, 0), put_block(r.memory, 0x5020, 1, kVagLoopStart);
        put_block(r.memory, 0x5030, 2, kVagEnd | kVagRepeat);
        r.memory[0x5010] = r.memory[0x5020] = r.memory[0x5030] = 0;
        const std::vector<float> out = r.play(2000);
        float low = 1, high = 0;
        for (u32 n = 200; n < 2000; ++n) low = std::min(low, out[2 * n]), high = std::max(high, out[2 * n]);
        expect(out[2 * 15] > 0.3f && near(low, 0.125 * 0.984, 0.002) && near(high, 0.25 * 0.984, 0.002),
               "PS-ADPCM: a voice loops from the block with the loop start flag, not from its first",
               std::format("{} then {} to {}", out[2 * 15], low, high));
    }
    // A-KIT-START: each player has 32 handles, and a start takes the next free one.
    {
        KitRig r;
        const std::vector<u8> hd = make_hd(48000, 0x00FF, 0x1FC0);
        const std::vector<u8> sq = make_sq({{0x00, 0x90, 0x00, 0x00, 0x7F, 0x87, 0x68, 0xFF}, {0x00, 0xFF}});
        r.kit.bank_hd(0, hd, r.error);
        r.kit.bank_bd(0, 0x5010, 0x100);
        r.kit.data_created(0, sq, r.error);
        bool ok = r.kit.start(0, 1, 0, 0, 0, 0, 0) && r.kit.start(5, 0, 0, 0, 0, 0, 0);
        u32 next = 1;
        std::vector<s32> given;
        for (u32 i = 0; i < 34; ++i) {
            const s32 handle = r.kit.free_handle(0, next);
            ok &= handle >= 0 && r.kit.start(static_cast<u32>(handle), 0, 0, 0, 0, 1, i);
            r.kit.advance(i);
            given.push_back(handle);
            next = static_cast<u32>(handle) + 1;
        }
        ok &= given[3] == 4 && given[4] == 6 && given[30] == 0 && given[31] == 1;
        ok &= r.kit.active(5, 0) && r.kit.active(0, 1);
        ok &= !r.kit.start(5, 0, 0, 0, 0, 1, 40) && !r.kit.start(6, 0, 0, 0, 0, 2, 40) && !r.kit.active(6, 0);
        for (u32 h = 0; h < 32; ++h) r.kit.start(h, 0, 0, 0, 0, 0, 40);
        expect(ok && r.kit.free_handle(0, 7) == -1 && r.kit.free_handle(1, 0) == 1,
               "sound kit: a start takes the player's next free handle and never one a sequence plays under",
               std::format("{} {} {} {}", given[3], given[4], given[30], given[31]));
    }
    // A-KIT-MEMORY: a voice outlives its player and its bank, and ends when its sample is overwritten.
    {
        ToneRig r({{0x00, 0x90, 0x00, 0x00, 0x7F, 0x87, 0x68, 0xA0, 0x00, 0x00, 0x00, 0x00, 0xFF}}, as_is);
        r.play(1000);
        const bool was_active = r.kit.active(0, 0);
        r.kit.detach(0);
        r.kit.bank_deleted(0);
        render_stream(r.mixer, 100);
        const u32 after_delete = r.mixer.synth().active_voices();
        r.mixer.kill_range(0, 0, 0x5010);
        r.mixer.kill_range(0, 0x5110, 0x6000);
        render_stream(r.mixer, 100);
        const u32 beside = r.mixer.synth().active_voices();
        r.mixer.kill_range(0, 0x5000, 0x5011);
        render_stream(r.mixer, 100);
        expect(was_active && !r.kit.active(0, 0) && after_delete == 1 && beside == 1 &&
                   r.mixer.synth().active_voices() == 0,
               "sound kit: deleting a player and its bank leaves the voice, overwriting its sample ends it",
               std::format("{} {} {}", after_delete, beside, r.mixer.synth().active_voices()));
    }
    // A-VOICES: with 48 voices sounding, the released one goes first, then the lowest priority; a lower one is refused.
    {
        std::vector<u8> memory(16 * 128); // a block for each owner, to tell whose voice sounds
        for (size_t at = 0; at < memory.size(); at += 16)
            put_block(memory, at, 7, kVagLoopStart | kVagEnd | kVagRepeat);
        Synth synth;
        synth.bind_memory(memory.data(), static_cast<u32>(memory.size()));
        const auto play = [&](u32 owner, u8 priority) {
            VoiceStart v;
            v.owner = owner, v.priority = priority, v.address = owner * 16, v.end = v.address + 16;
            v.adsr1 = 0x00FF, v.adsr2 = 0x1FC0 | 20;
            synth.voice_on(v);
        };
        for (u32 i = 0; i < Synth::kVoices; ++i) play(i, i == 7 ? 5 : 10);
        std::vector<float> l(64), side(64);
        synth.render(l.data(), side.data(), 64);
        synth.stop_owner(30);
        const auto sounds = [&](u32 owner) {
            Synth copy = synth;
            copy.kill_range(owner * 16, owner * 16 + 16);
            return copy.active_voices() < synth.active_voices();
        };
        play(100, 10);
        const bool released_first = !sounds(30) && sounds(7) && sounds(100);
        synth.render(l.data(), side.data(), 64);
        play(101, 10);
        const bool then_lowest = !sounds(7) && sounds(101);
        play(102, 9);
        expect(released_first && then_lowest && !sounds(102) && synth.stolen == 2,
               "synthesizer: a new voice takes a released one, then the lowest priority, and never a higher one",
               std::format("{} {} {}", released_first, then_lowest, synth.stolen));
    }
    // A-REVERB: a tone sent only to the effect is silent until the hall's first comb tap (0xF8 * 4 half-rate steps on
    // the left, 0xFE * 4 on the right) and is heard after it; with the effect off it is never heard.
    {
        const auto wet_only = [](u8* tone) { tone[13] = 0x0C; };
        ToneRig on(once, wet_only), off(once, wet_only);
        on.kit.set_effect(0, true, 15480, 15480);
        const std::vector<float> out = on.play(12000), none = off.play(12000);
        const auto first = [&](size_t side) {
            size_t n = 0;
            while (n < 12000 && std::abs(out[2 * n + side]) < 1e-3f) ++n;
            return n;
        };
        const auto peak = [](const std::vector<float>& x) {
            return *std::ranges::max_element(x, {}, [](float v) { return std::abs(v); });
        };
        expect(first(0) >= 0xF8 * 8 && first(0) < 0xF8 * 8 + 80 && first(1) >= 0xFE * 8 && first(1) < 0xFE * 8 + 80 &&
                   std::abs(peak(out)) > 0.05f && std::abs(peak(out)) < 1.0f && peak(none) == 0.0f,
               "sound kit: a tone routed to the effect alone comes back from the hall after its delay, and only then",
               std::format("left {} right {} peak {:.3f}", first(0), first(1), peak(out)));
    }
    // F-MIDI: 96 ticks a quarter: one at 0.5 s, then the tempo doubles its length: the end is at 72,000 samples.
    {
        Bytes b;
        b.id("IECSsreV"), b.u32_(0x10), b.u32_(0x00020000);
        b.id("IECSuqeS"), b.u32_(0x20), b.u32_(0), b.u32_(0xFFFFFFFF), b.u32_(0x30), b.u32_(0xFFFFFFFF);
        b.u32_(0xFFFFFFFF);
        b.id("IECSidiM"), b.u32_(0), b.u32_(0), b.u32_(0x14);
        b.u32_(6), b.u16_(96);
        for (const u8 x : {0x60, 0xFF, 0x51, 0x03, 0x0F, 0x42, 0x40, 0x60, 0xFF, 0x2F, 0x00}) b.u8_(x);
        while (b.v.size() % 4) b.u8_(0);
        b.at32(0x38, static_cast<u32>(b.v.size() - 0x30));
        b.at32(0x1C, static_cast<u32>(b.v.size()));
        KitRig r;
        const bool ok = r.kit.data_created(0, b.v, r.error) && r.kit.start(0, 0, 0, 0, 0, 0, 0);
        r.kit.advance(71999);
        const bool before = r.kit.active(0, 0);
        r.kit.advance(72000);
        expect(ok && before && !r.kit.active(0, 0) && !r.kit.unknown_events,
               "sound kit: a MIDI sequence follows its division and a tempo change to the sample", r.error);
    }
}

// ---- The game's own banks ----

std::vector<u8> read_cvm(const Disc& disc, const char* cvm, const char* path) {
    const IsoEntry* e = disc.cvm(cvm).volume->find(path);
    if (!e) fail("{} is not in {}", path, cvm);
    return disc.cvm(cvm).volume->read_all(*e);
}

void game_data_cases(const Paths& paths) {
    const Disc disc(g_iso);
    struct Expected {
        const char* name;
        u32 vags, se_sets, sq_sets, sequences;
    };
    // The numbers the files hold (read from them once; a change in the parser's idea of the formats shows here).
    const Expected banks[] = {
        {"SOUND/SPU/COMSE", 53, 2, 7, 105}, {"SOUND/SPU/BSE", 53, 7, 9, 264}, {"SOUND/SPU/TEST", 6, 1, 1, 3}};
    for (const Expected& e : banks) {
        const std::vector<u8> hd = read_cvm(disc, "DATA.CVM", (std::string(e.name) + ".HD").c_str());
        const std::vector<u8> sq = read_cvm(disc, "DATA.CVM", (std::string(e.name) + ".SQ").c_str());
        ToneBank bank;
        SequenceData data;
        std::string error;
        const bool hd_ok = bank.parse(hd, error), sq_ok = data.parse(sq, error);
        u32 sequences = 0, clean = 0, triggers = 0;
        u64 tones_missing = 0;
        for (const auto& set : data.se_sets)
            for (const SeSequence& q : set) {
                if (!q.present) continue;
                ++sequences;
                const u8* p = data.bytes.data() + q.offset;
                const u8* end = p + q.size;
                read_vlq(p, end);
                bool ok = false;
                while (p < end) {
                    SeEvent ev;
                    if (!decode_se_event(p, end, ev)) break;
                    p += ev.length;
                    if (ev.kind == SeEvent::Trigger) {
                        ++triggers;
                        const u32 set_index = ev.tone / 128, index = ev.tone % 128;
                        if (set_index >= bank.se_sets.size() || index >= bank.se_sets[set_index].size() ||
                            !bank.se_sets[set_index][index].present)
                            ++tones_missing;
                    }
                    if (ev.kind == SeEvent::End) {
                        ok = p == end;
                        break;
                    }
                    read_vlq(p, end);
                }
                clean += ok;
            }
        expect(hd_ok && sq_ok && bank.vags.size() == e.vags && bank.se_sets.size() == e.se_sets &&
                   data.se_sets.size() == e.sq_sets && sequences == e.sequences && clean == sequences,
               std::format("sound kit: {} parses as the game ships it ({} VAGs, {} tone sets, {} sequence sets, {} "
                           "sequences, all ending cleanly)",
                           e.name, e.vags, e.se_sets, e.sq_sets, e.sequences),
               std::format("{} {} vags {} sets {} sq sets {} sequences {} clean {} {}", hd_ok, sq_ok, bank.vags.size(),
                           bank.se_sets.size(), data.se_sets.size(), sequences, clean, error));
        if (std::string_view(e.name) == "SOUND/SPU/COMSE") {
            KitRig rig;
            rig.kit.bank_hd(0, hd, error);
            rig.kit.bank_bd(0, 0, bank.bd_size);
            rig.kit.data_created(0, sq, error);
            rig.kit.start(0, 0, 0, 0, 0, 10, 0);
            rig.kit.advance(2 * kSampleRate);
            expect(rig.kit.triggers == 46 && rig.kit.sequences_ended == 1 && !rig.kit.unknown_events,
                   "COMSE sequence 0/10 plays both notes on all 23 passes before ending",
                   std::format("{} triggers", rig.kit.triggers));
        }
        if (std::string_view(e.name) == "SOUND/SPU/BSE") {
            u32 modulated = 0;
            for (const auto& set : bank.se_sets)
                for (const SeTone& t : set) modulated += t.vibrato.wave || t.tremolo.wave;
            const SeTone& t = bank.se_sets[2][67];
            expect(modulated == 14 && t.vibrato.wave == 2 && t.vibrato.period_ms == 1000 && t.vibrato.up == 1536 &&
                       t.vibrato.down == 1536 && t.tremolo.wave == 4 && t.tremolo.period_ms == 80 &&
                       t.tremolo.up == 10 && t.tremolo.down == 80 && t.priority == 10,
                   "sound kit: BSE holds 14 modulated tones, tone 2/67 with a falling saw of 1 s and a tremolo",
                   std::format("{}", modulated));
        }
        expect(triggers > 0 && tones_missing == 0,
               std::format("sound kit: every tone {} triggers exists in its bank ({} triggers)", e.name, triggers),
               std::format("{} missing", tones_missing));
    }
    // The first block of every VAG of the TEST bank decodes, and each VAG ends with an end flag before the next one
    // starts.
    {
        const std::vector<u8> hd = read_cvm(disc, "DATA.CVM", "SOUND/SPU/TEST.HD"),
                              bd = read_cvm(disc, "DATA.CVM", "SOUND/SPU/TEST.BD");
        ToneBank bank;
        std::string error;
        bank.parse(hd, error);
        bool ok = !bank.vags.empty() && bank.bd_size == bd.size();
        for (size_t i = 0; i < bank.vags.size(); ++i) {
            const u32 begin = bank.vags[i].offset,
                      end = i + 1 < bank.vags.size() ? bank.vags[i + 1].offset : static_cast<u32>(bd.size());
            AdpcmState st;
            s16 out[28];
            bool found_end = false;
            for (u32 at = begin; at + 16 <= end; at += 16) {
                const u8 flags = vag_decode_block(bd.data() + at, st, out);
                if (flags & kVagEnd) {
                    found_end = true;
                    break;
                }
            }
            ok &= found_end && bank.vags[i].rate == 44100;
        }
        expect(ok,
               "PS-ADPCM: every VAG of the game's TEST bank ends with the end flag inside its own bytes, at 44,100 Hz");
    }
    // The MIDI bank (programs, sample sets and samples in the HD, MIDI in the SQ): parsed, and four sequences played to
    // a capture.
    {
        const std::vector<u8> hd = read_cvm(disc, "DATA.CVM", "SOUND/BSE.HD"),
                              bd = read_cvm(disc, "DATA.CVM", "SOUND/BSE.BD"),
                              sq = read_cvm(disc, "DATA.CVM", "SOUND/BSE.SQ");
        ToneBank bank;
        SequenceData data;
        std::string error;
        const bool ok = bank.parse(hd, error) && data.parse(sq, error);
        u32 present = 0;
        for (const MidiSequence& m : data.midi) present += m.present;
        expect(ok && bank.vags.size() == 16 && bank.programs.size() == 1 && bank.programs[0].splits.size() == 29 &&
                   bank.samples.size() == 29 && bank.sample_sets.size() == 29 && data.midi.size() == 17 &&
                   present == 17 && data.se_sets.empty(),
               "sound kit: SOUND/BSE (the MIDI bank) parses as shipped (16 VAGs, 1 program of 29 splits, 29 samples "
               "and sample sets, 17 MIDI sequences)",
               std::format("{} vags {} programs {} splits {} samples {} sets {} midi {} present {} {}", ok,
                           bank.vags.size(), bank.programs.size(),
                           bank.programs.empty() ? 0 : bank.programs[0].splits.size(), bank.samples.size(),
                           bank.sample_sets.size(), data.midi.size(), present, error));
        KitRig r;
        std::memcpy(r.memory.data() + 0x5010, bd.data(), bd.size());
        r.kit.bank_hd(0, hd, error);
        r.kit.bank_bd(0, 0x5010, static_cast<u32>(bd.size()));
        r.kit.data_created(0, sq, error);
        r.mixer.enable_capture(true);
        for (u32 i = 0; i < 4; ++i) {
            const u64 at = 48000 * 3 * i;
            r.kit.advance(at);
            r.mixer.advance_to(at);
            r.kit.start(i, 0, 0, 0, 0, i, at);
        }
        r.kit.advance(48000 * 13);
        r.mixer.advance_to(48000 * 13 + 1);
        const MixerStats s = r.mixer.stats();
        fs::create_directories(g_audio_dir);
        r.mixer.write_capture(g_audio_dir / "selftest_bse_midi.wav");
        KitRig all;
        all.kit.bank_hd(0, hd, error);
        all.kit.bank_bd(0, 0, static_cast<u32>(bd.size()));
        all.kit.data_created(0, sq, error);
        for (u32 i = 0; i < data.midi.size(); ++i) all.kit.start(i, 0, 0, 0, 0, i, 0);
        all.kit.advance(60 * kSampleRate);
        KitRig timed;
        timed.kit.data_created(0, sq, error);
        for (u32 i = 0; i < data.midi.size(); ++i) timed.kit.start(i, 0, 0, 0, 0, i, 0);
        u64 longest = 0;
        while (timed.kit.sequences_ended < 17 && longest < 60 * kSampleRate) timed.kit.advance(++longest);
        expect(longest == 47'700,
               "the longest of the BSE MIDI sequences (954 ticks of 480 a quarter) ends at sample 47,700",
               std::format("{}", longest));
        expect(all.kit.sequences_ended == 17 && all.kit.midi_notes == 59 && !all.kit.unknown_events &&
               all.kit.triggers == 59 && !all.kit.missing_tones, "all 17 BSE MIDI sequences end after their 59 notes",
               std::format("{} notes, {} ended, {} unknown", all.kit.midi_notes, all.kit.sequences_ended, all.kit.unknown_events));
        expect(r.kit.midi_notes > 4 && r.mixer.synth().started > 4 && s.peak > 0.02 && r.kit.missing_tones == 0,
               "sound kit: four of the MIDI bank's sequences play notes through the programs and splits (not silence)",
               std::format("{} notes, {} triggers, {} voices, peak {:.3f}, {} tones missing", r.kit.midi_notes,
                           r.kit.triggers, r.mixer.synth().started, s.peak, r.kit.missing_tones));
    }
    // A capture of real sound effects: COMSE's bank and the first sequences of three of its sets, 0.5 s apart,
    // deterministic.
    {
        const std::vector<u8> hd = read_cvm(disc, "DATA.CVM", "SOUND/SPU/COMSE.HD"),
                              bd = read_cvm(disc, "DATA.CVM", "SOUND/SPU/COMSE.BD"),
                              sq = read_cvm(disc, "DATA.CVM", "SOUND/SPU/COMSE.SQ");
        u64 hashes[2] = {};
        double peak = 0, rms = 0;
        for (int run = 0; run < 2; ++run) {
            KitRig r;
            std::memcpy(r.memory.data() + 0x5010, bd.data(), bd.size());
            std::string error;
            r.kit.bank_hd(0, hd, error);
            r.kit.bank_bd(0, 0x5010, static_cast<u32>(bd.size()));
            r.kit.data_created(0, sq, error);
            r.kit.set_effect(0, true, 15480, 15480);
            r.mixer.enable_capture(true);
            const u32 plan[][2] = {{0, 0}, {0, 3}, {1, 0}, {1, 7}, {2, 2}, {0, 8}, {1, 32}, {2, 20}};
            u32 handle = 0;
            for (const auto& item : plan) {
                const u64 at = 24000 * handle;
                r.kit.advance(at);
                r.mixer.advance_to(at);
                r.kit.start(handle & 31, 0, 0, 0, item[0], item[1], at);
                ++handle;
            }
            r.kit.advance(24000 * 14);
            r.mixer.advance_to(24000 * 14 + 1);
            hashes[run] = fnv(r.mixer.capture());
            if (run == 0) {
                const MixerStats s = r.mixer.stats();
                peak = s.peak;
                rms = s.loud_frames ? std::sqrt(s.loud_sum_squares / (2.0 * static_cast<double>(s.loud_frames))) : 0;
                fs::create_directories(g_audio_dir);
                r.mixer.write_capture(g_audio_dir / "selftest_comse.wav");
                expect(r.kit.triggers > 8 && r.mixer.synth().started == r.kit.triggers,
                       "sound kit: eight of the game's sound effects start voices (triggers = voices started)",
                       std::format("{} triggers, {} voices", r.kit.triggers, r.mixer.synth().started));
            }
        }
        expect(peak > 0.05 && peak <= 1.0 && rms > 0.005 && hashes[0] == hashes[1],
               "sound kit: the capture of eight real sound effects is not silence (peak above 0.05) and two renders "
               "are identical",
               std::format("peak {:.3f} rms while sounding {:.4f}", peak, rms));
    }
    (void)paths;
}

// ---- A mini ADX decoder, to give PS2RNA real PCM ----

struct AdxStream {
    u32 rate = 0, channels = 0;
    std::vector<std::vector<s16>> pcm;
};

AdxStream decode_adx(const std::vector<u8>& f, u32 max_samples) {
    AdxStream out;
    if (f.size() < 0x24 || f[0] != 0x80) return out;
    const u32 header = (f[2] << 8 | f[3]) + 4;
    out.channels = f[7];
    out.rate = f[8] << 24 | f[9] << 16 | f[10] << 8 | f[11];
    const u32 cutoff = f[16] << 8 | f[17];
    const double a = std::numbers::sqrt2 - std::cos(2.0 * std::numbers::pi * cutoff / out.rate),
                 b = std::numbers::sqrt2 - 1.0;
    const double c = (a - std::sqrt((a + b) * (a - b))) / b;
    const s32 coef0 = static_cast<s32>(std::floor(c * 8192.0)), coef1 = static_cast<s32>(std::floor(-c * c * 4096.0));
    out.pcm.assign(out.channels, {});
    std::vector<s32> h1(out.channels), h2(out.channels);
    for (size_t at = header; at + 18 * out.channels <= f.size() && out.pcm[0].size() < max_samples;
         at += 18 * out.channels) {
        for (u32 ch = 0; ch < out.channels; ++ch) {
            const u8* frame = &f[at + 18 * ch];
            const s32 scale = (frame[0] << 8 | frame[1]) + 1;
            for (u32 i = 0; i < 32; ++i) {
                s32 nib = (i & 1) ? (frame[2 + i / 2] & 0xF) : (frame[2 + i / 2] >> 4);
                if (nib >= 8) nib -= 16;
                s32 s = nib * scale + ((coef0 * h1[ch]) >> 12) + ((coef1 * h2[ch]) >> 12);
                s = std::clamp(s, -32768, 32767);
                h2[ch] = h1[ch];
                h1[ch] = s;
                out.pcm[ch].push_back(static_cast<s16>(s));
            }
        }
    }
    return out;
}

// ---- The guest scenarios: PS2RNA's output and the sound kit's wrappers, through the thunks ----

constexpr u32 kA = 0x0040'0000, kC = 0x0050'0000; // guest areas

u64 call(Context& c, u32 address, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0, u64 t0 = 0, u64 t1 = 0) {
    GuestFn fn = lookup_function(address);
    if (!fn) throw GuestStop(StopReason::UnknownIndirectTarget, 0, address, 0, "the audio selftest");
    c.gpr[4].lo = a0, c.gpr[5].lo = a1, c.gpr[6].lo = a2, c.gpr[7].lo = a3, c.gpr[8].lo = t0, c.gpr[9].lo = t1;
    c.gpr[31].lo = 0x0020'0008;
    fn(c);
    return c.gpr[2].lo;
}
s32 call32(Context& c, u32 address, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0, u64 t0 = 0, u64 t1 = 0) {
    return static_cast<s32>(call(c, address, a0, a1, a2, a3, t0, t1));
}
void finish(Context& c) {
    c.gpr[3].lo = 4;
    c.gpr[4].lo = 0;
    syscall(c, 0x0020'8000);
}
void spin_cycles(Context& c, u64 cycles) {
    for (u64 i = 0; i < cycles / 16; ++i) poll_loop(c, 0x0020'0050u);
}

struct RnaOutcome {
    AdxStream adx;
    double rms_loud = 0, rms_quiet = 0, queue_error = 0;
    u64 underruns = 0, consumed = 0;
    std::vector<s16> capture;
    u64 first_nonzero = 0;
    u64 hash = 0;
};
RnaOutcome g_rna;
AdxStream g_adx;

void rna_scenario(Context& c) {
    wr32(0x007A'93F0, 15), wr32(0x007A'93F8, 1);
    call(c, 0x0055FF70);
    // The ADX decoder's output rings: one SJRBF of 0x4000 bytes for each channel, refilled by this thread as the
    // decoder would.
    const u32 sj[2] = {kA, kA + 0x40}, buffers[2] = {kC, kC + 0x10000};
    for (int ch = 0; ch < 2; ++ch) {
        std::memset(guest_ptr(sj[ch]), 0, 0x40);
        wr32(sj[ch] + 0x0C, 0), wr32(sj[ch] + 0x10, 0x4000), wr32(sj[ch] + 0x14, 0), wr32(sj[ch] + 0x18, 0);
        wr32(sj[ch] + 0x1C, buffers[ch]), wr32(sj[ch] + 0x20, 0x4000), wr32(sj[ch] + 0x24, 0xC0);
    }
    wr32(kA + 0x100, sj[0]), wr32(kA + 0x104, sj[1]);
    const u32 handle = static_cast<u32>(call(c, 0x00560758, kA + 0x100, 2));
    wr32(handle + 0x30, g_adx.rate);
    guest_write<u8>(handle + 0x52, 2);
    // The first half of the stream at full volume; the second at -20 dB (the library's -200 tenths of a decibel), the
    // channels panned to the left and the right.
    wr32(handle + 0x40, static_cast<u32>(-15)), wr32(handle + 0x44, 15);
    wr32(handle + 0x38, 0);
    size_t fed = 0;
    const size_t total = std::min<size_t>(g_adx.pcm[0].size(), size_t{g_adx.rate} * 8);
    // The two channels are fed in lock step, 512 samples at a time.
    const auto feed_both = [&] {
        for (;;) {
            const u32 d0 = rd32(sj[0] + 0x0C), d1 = rd32(sj[1] + 0x0C), f0 = rd32(sj[0] + 0x10),
                      f1 = rd32(sj[1] + 0x10);
            if (std::min(f0, f1) < 1024 || fed + 512 > total) break;
            const u32 w0 = (rd32(sj[0] + 0x18) + d0) % 0x4000, w1 = (rd32(sj[1] + 0x18) + d1) % 0x4000;
            if (w0 + 1024 > 0x4000 || w1 + 1024 > 0x4000) break;
            for (u32 i = 0; i < 512; ++i) {
                guest_write<s16>(buffers[0] + w0 + 2 * i, g_adx.pcm[0][fed + i]);
                guest_write<s16>(buffers[1] + w1 + 2 * i, g_adx.pcm[1][fed + i]);
            }
            wr32(sj[0] + 0x0C, d0 + 1024), wr32(sj[0] + 0x10, f0 - 1024);
            wr32(sj[1] + 0x0C, d1 + 1024), wr32(sj[1] + 0x10, f1 - 1024);
            fed += 512;
        }
    };
    call(c, 0x00560c88, handle, 1);
    feed_both();
    spin_cycles(c, 4'000'000);
    call(c, 0x00561138);
    guest_write<u8>(handle + 0x50, 1);
    const u64 frame_cycles = kEeHz / 60;
    bool quiet_set = false;
    const u64 half = static_cast<u64>(total) * kEeHz / g_adx.rate / 2;
    const u64 start = running_kernel()->now();
    while (running_kernel()->now() - start < static_cast<u64>(total) * kEeHz / g_adx.rate) {
        spin_cycles(c, frame_cycles);
        call(c, 0x00561138); // ExecServer
        feed_both();
        if (!quiet_set && running_kernel()->now() - start > half) {
            wr32(handle + 0x38, static_cast<u32>(-200));
            quiet_set = true;
        }
    }
    g_rna.consumed = services().cri.handles[0].consumed;
    call(c, 0x00560c88, handle, 0);
    call(c, 0x00560af8, handle);
    finish(c);
}

// The sound kit's wrappers with the game's own COMSE bank and sequences, as the game loads and plays them (0x0010cdd0):
// the files go through the IOP heap and SIF DMA, the bank is copied to sound memory with VoiceTrans, a bank, an entry,
// sequence data and a player are created, and sequences are started, queried and stopped.
std::vector<u8> g_comse_hd, g_comse_bd, g_comse_sq;
struct KitOutcome {
    s32 bank = -9, entry = -9, data = -9, player = -9;
    s32 handle[3] = {-9, -9, -9};
    s32 stop_first = -9, playing = -9, playing_late = -9, data_ended = -9, after_end = -9, stop_playing = -9,
        stop_again = -9, absent = -9, after_absent = -9;
    u64 triggers_early = 0;
};
KitOutcome g_kit_run;

u32 to_iop(Context& c, const std::vector<u8>& bytes) {
    const u32 iop = static_cast<u32>(call(c, 0x0050B690, 0, bytes.size(), 0)); // sceSifAllocSysMemory
    std::memcpy(guest_ptr(kC), bytes.data(), bytes.size());
    wr32(kA, kC | 0x2000'0000), wr32(kA + 4, iop), wr32(kA + 8, static_cast<u32>(bytes.size())), wr32(kA + 12, 0);
    call(c, 0x00506088, kA, 1); // sceSifSetDma
    return iop;
}

void kit_scenario(Context& c) {
    KitOutcome& k = g_kit_run;
    call(c, 0x00512868);                          // sceSdRemoteInit
    call(c, 0x0051DB00, 3, 0x83, 0x105, 0x3C, 0); // the effect: hall
    call(c, 0x0051DB00, 3, 0x84, 0x3C, 0x3C);     // effect volume
    call(c, 0x0051DB00, 3, 0x82, 1);              // effect on
    call(c, 0x0051DB00, 3, 0x80, 0x7F, 0x7F);     // master volume
    const u32 hd = to_iop(c, g_comse_hd), sq = to_iop(c, g_comse_sq), bd = to_iop(c, g_comse_bd);
    call(c, 0x0051DBC0, 1, bd, 0x5010, g_comse_bd.size()); // VoiceTrans
    k.bank = call32(c, 0x0051DC70, 3, static_cast<u64>(-1), hd, g_comse_hd.size(), 0x5010, g_comse_bd.size());
    k.entry = call32(c, 0x0051DC70, 5, static_cast<u64>(-1), static_cast<u64>(k.bank), 0, 0);
    k.data = call32(c, 0x0051DDF0, 0, static_cast<u64>(-1), sq, g_comse_sq.size(), 0);
    k.player = call32(c, 0x0051DDF0, 5, static_cast<u64>(k.entry), static_cast<u64>(k.data), 0, 0);
    // Three sound effects, a second apart: the sequences of COMSE's sets 0, 1 and 2 (the game passes the set and the
    // number).
    const u32 plan[3][2] = {{0, 0}, {1, 7}, {1, 34}};
    const u64 start = running_kernel()->now();
    k.stop_first = call32(c, 0x0051DF58, static_cast<u64>(k.player), 2, 10, 0);
    for (int i = 0; i < 3; ++i) {
        k.handle[i] = call32(c, 0x0051DF58, static_cast<u64>(k.player), 0, 10, plan[i][0], plan[i][1]);
        if (i == 0) {
            k.playing = call32(c, 0x0051E028, static_cast<u64>(k.player), 0, 10, static_cast<u64>(k.handle[0]));
            k.data_ended = call32(c, 0x0051E028, static_cast<u64>(k.player), 1, 10, static_cast<u64>(k.handle[0]));
        }
        if (i == 2) { // the third one is long: it is playing right after it starts, and the game can stop it
            k.playing_late = call32(c, 0x0051E028, static_cast<u64>(k.player), 0, 10, static_cast<u64>(k.handle[2]));
            k.stop_playing = call32(c, 0x0051DF58, static_cast<u64>(k.player), 2, 10, static_cast<u64>(k.handle[2]));
            k.stop_again = call32(c, 0x0051DF58, static_cast<u64>(k.player), 2, 10, static_cast<u64>(k.handle[2]));
        }
        spin_cycles(c, kEeHz);
        call(c, 0x00561138); // ExecServer: the sequencer and the mixer follow the clock
    }
    k.triggers_early = services().audio->kit.triggers;
    while (running_kernel()->now() - start < 8 * kEeHz) {
        spin_cycles(c, kEeHz / 60);
        call(c, 0x00561138);
    }
    k.after_end = call32(c, 0x0051E028, static_cast<u64>(k.player), 1, 10, static_cast<u64>(k.handle[0]));
    k.absent = call32(c, 0x0051DF58, static_cast<u64>(k.player), 0, 10, 0, 99);
    k.after_absent = call32(c, 0x0051DF58, static_cast<u64>(k.player), 0, 10, 0, 0);
    finish(c);
}

struct Outcome {
    RunResult result;
    bool exited() const { return result.stop && result.stop->reason == StopReason::Exit && result.stop->arg0 == 0; }
    std::string describe() const {
        if (!result.stop) return "no stop";
        return std::format("{} '{}' pc 0x{:x}", stop_reason_name(result.stop->reason), result.stop->text,
                           result.stop->pc);
    }
};

Outcome run_scenario(const Paths& paths, GuestFn main, const fs::path& capture, std::string* audio_report = nullptr) {
    KernelOptions options;
    options.time_limit_cycles = 60 * kEeHz;
    options.timer_overflow_interrupts = 0x1;
    options.gp = 0x007D'2CF0;
    Kernel kernel(options);
    ServiceOptions so;
    so.iso = g_iso;
    so.card_directory = scratch_card_directory(paths.local);
    so.audio_capture = capture;
    Outcome out;
    {
        Services services(kernel, so);
        out.result = kernel.run(main);
        services.finish();
        if (audio_report) {
            JsonWriter w;
            services.write_report(w);
            *audio_report = w.text();
        }
        if (so.audio_capture.empty() == false) {
            const MixerStats s = services.audio->mixer.stats();
            g_rna.underruns = s.stream_underruns;
            g_rna.capture = services.audio->mixer.capture();
            g_rna.first_nonzero = s.first_sound_frame < 0 ? 0 : static_cast<u64>(s.first_sound_frame);
        }
    }
    return out;
}

double rms_of(const std::vector<s16>& v, size_t from, size_t to) {
    double sum = 0;
    for (size_t i = from; i < to && i < v.size(); ++i) sum += static_cast<double>(v[i]) * v[i];
    return std::sqrt(sum / static_cast<double>(std::max<size_t>(to - from, 1))) / 32768.0;
}

} // namespace

int audio_selftest(const Paths& paths, JsonWriter& out) {
    std::vector<Result> results;
    g_results = &results;
    out.begin_object().key("checks").begin_array();
    bool all = true;
    const auto flush = [&] {
        for (const Result& r : results) {
            out.begin_object().field("check", r.name).field("ok", r.ok);
            if (!r.detail.empty()) out.field("detail", r.detail);
            out.end_object();
            std::println(stderr, "{} {}{}{}", r.ok ? "ok    " : "FAILED", r.name, r.ok || r.detail.empty() ? "" : ": ",
                         r.ok ? "" : r.detail);
            all &= r.ok;
        }
        results.clear();
    };
    try {
        g_iso = paths.iso.empty() ? find_iso(paths.root) : paths.iso;
        g_audio_dir = paths.local / "audio";
        adpcm_cases();
        adsr_cases();
        mixer_cases();
        live_cases();
        kit_cases();
        kit_rule_cases();
        flush();
        game_data_cases(paths);
        flush();
#if !P3FES_HAVE_GUEST
        expect(false, "the guest code is built (run p3fes-tool recompile --stage all, then build again)");
        flush();
#else
        {
            Arena arena;
            std::vector<FunctionEntry> table(guest::kFunctionTable, guest::kFunctionTable + guest::kFunctionTableSize);
            std::ranges::sort(table,
                              [](const FunctionEntry& a, const FunctionEntry& b) { return a.address < b.address; });
            set_function_table(table.data(), table.size());
            // PS2RNA: real ADX PCM from the game's BGM archive through the ring, the transfer and the consumption into
            // the mixer.
            {
                const Disc disc(g_iso);
                const IsoVolume& bgm = *disc.cvm("BGM.CVM").volume;
                for (const IsoEntry& e : bgm.files()) {
                    if (!e.path.ends_with(".ADX")) continue;
                    const std::vector<u8> head = bgm.read_head(e, 0x40);
                    if (head.size() >= 0x14 && head[0] == 0x80 && head[7] == 2 &&
                        (head[8] << 24 | head[9] << 16 | head[10] << 8 | head[11]) == 24000) {
                        const std::vector<u8> file = bgm.read_all(e);
                        g_adx = decode_adx(file, 24000 * 8);
                        expect(
                            g_adx.channels == 2 && g_adx.pcm[0].size() >= 24000 * 8,
                            std::format("ADX: {} (stereo, 24 kHz) decodes to at least 8 seconds for the test", e.path));
                        break;
                    }
                }
                fs::create_directories(g_audio_dir);
                if (!g_adx.pcm.empty()) {
                    std::string report;
                    const Outcome o = run_scenario(paths, rna_scenario, g_audio_dir / "selftest_ps2rna.wav", &report);
                    const RnaOutcome snapshot = g_rna;
                    // The first half at 0 dB, the second at -20 dB, both measured over the second just inside each
                    // half.
                    const std::vector<s16>& cap = snapshot.capture;
                    const size_t per_second = 2 * 48000;
                    const double loud = rms_of(cap, 2 * per_second, 3 * per_second),
                                 quiet = rms_of(cap, 5 * per_second + per_second / 2, 6 * per_second + per_second / 2);
                    expect(o.exited(), "PS2RNA scenario with real ADX data ends cleanly", o.describe());
                    expect(snapshot.consumed > 24000 * 7 && snapshot.underruns == 0 && loud > 0.01,
                           "PS2RNA: the consumed ADX PCM reaches the mixer (the consumption counter still counts it, "
                           "and the output is not silence)",
                           std::format("consumed {} underruns {} loud {:.4f}", snapshot.consumed, snapshot.underruns,
                                       loud));
                    expect(
                        quiet > 0 && near(quiet / loud, 0.1, 0.04),
                        "PS2RNA: the library's volume of -200 tenths of a decibel plays 20 dB (a factor of 0.1) lower",
                        std::format("{:.4f} / {:.4f} = {:.4f}", quiet, loud, quiet / loud));
                    // Left and right: channel 0 panned left, channel 1 right, so the sides differ like the two channels
                    // do.
                    // At 2 to 3 s of the output the channels are where the decoder put them, one after the other.
                    double ll = 0, rr = 0, apart = 0;
                    for (size_t i = 2 * per_second; i < 3 * per_second; i += 2) {
                        ll += static_cast<double>(cap[i]) * cap[i];
                        rr += static_cast<double>(cap[i + 1]) * cap[i + 1];
                        apart += std::abs(static_cast<double>(cap[i]) - cap[i + 1]);
                    }
                    expect(ll > 0 && rr > 0 && apart > 0,
                           "PS2RNA: the stereo stream's channels reach the left and the right",
                           std::format("{:.3g} {:.3g} {:.3g}", ll, rr, apart));
                    // A second run is bit for bit the first.
                    const Outcome again =
                        run_scenario(paths, rna_scenario, g_audio_dir / "selftest_ps2rna_2.wav", nullptr);
                    expect(fnv(g_rna.capture) == fnv(cap) && again.exited(),
                           "PS2RNA: two runs produce identical samples (the mixer follows the virtual clock)");
                    std::error_code ec;
                    fs::remove(g_audio_dir / "selftest_ps2rna_2.wav", ec);
                }
            }
            // The sound kit's wrappers with the game's COMSE bank and sequence files.
            {
                const Disc disc(g_iso);
                g_comse_hd = read_cvm(disc, "DATA.CVM", "SOUND/SPU/COMSE.HD");
                g_comse_bd = read_cvm(disc, "DATA.CVM", "SOUND/SPU/COMSE.BD");
                g_comse_sq = read_cvm(disc, "DATA.CVM", "SOUND/SPU/COMSE.SQ");
                g_kit_run = KitOutcome{};
                std::string report;
                const Outcome o = run_scenario(paths, kit_scenario, g_audio_dir / "selftest_kit_wrappers.wav", &report);
                const KitOutcome k = g_kit_run;
                expect(o.exited(), "the sound kit scenario ends cleanly", o.describe());
                expect(k.bank == 0 && k.entry == 0 && k.data == 0 && k.player == 0 && k.handle[0] == 0 &&
                           k.handle[1] == 1 && k.handle[2] == 2,
                       "sound kit: the game's calls create the bank, entry, sequence data and player and start three "
                       "sequences with handles 0, 1, 2",
                       std::format("{} {} {} {} handles {} {} {}", k.bank, k.entry, k.data, k.player, k.handle[0],
                                   k.handle[1], k.handle[2]));
                expect(k.playing == 1 && k.data_ended == 0 && k.after_end == -1,
                       "sound kit: the queries say a sequence plays and its data has not ended, and -1 once it has",
                       std::format("{} {} then {}", k.playing, k.data_ended, k.after_end));
                expect(k.stop_first == -102 && k.stop_playing == -302 && k.stop_again == -304 && k.playing_late == 1,
                       "sound kit: a stop answers -102 before the first start, -302 when it stopped a sequence and "
                       "-304 when none played",
                       std::format("{} {} {} {}", k.stop_first, k.playing_late, k.stop_playing, k.stop_again));
                expect(k.absent == -102 && k.after_absent == 4,
                       "sound kit: a sequence the data does not hold answers -102 and still uses up a handle",
                       std::format("{} {}", k.absent, k.after_absent));
                const std::vector<s16>& cap = g_rna.capture;
                expect(g_rna.first_nonzero > 0 && rms_of(cap, 0, cap.size()) > 0.003 && k.triggers_early > 3,
                       "sound kit: the captured output of the wrapper calls is not silence",
                       std::format("{} triggers, first sound at frame {}, rms {:.4f}", k.triggers_early,
                                   g_rna.first_nonzero, rms_of(cap, 0, cap.size())));
            }
            flush();
            set_function_table(nullptr, 0);
        }
#endif
    } catch (const Failure& e) {
        expect(false, "the audio scenarios could run", e.what());
        flush();
    }
    flush();
    out.end_array().field("ok", all).end_object();
    return all ? 0 : 1;
}

} // namespace p3fes
