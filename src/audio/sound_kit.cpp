#include "audio/sound_kit.h"

#include <algorithm>
#include <cmath>

namespace p3fes::audio {

namespace {

constexpr u32 kNone = 0xFFFF'FFFFu;

bool has_id(std::span<const u8> b, u32 at, const char* id) {
    return at <= b.size() && b.size() - at >= 8 && std::memcmp(b.data() + at, id, 8) == 0;
}
u32 rd32(std::span<const u8> b, u32 at) { return at + 4 <= b.size() ? load<u32>(b.data() + at) : kNone; }
u16 rd16(std::span<const u8> b, u32 at) { return at + 2 <= b.size() ? load<u16>(b.data() + at) : 0; }
u8 rd8(std::span<const u8> b, u32 at) { return at < b.size() ? b[at] : 0; }

// The kit's volume operations turn 7 bits into 15 by x * 129, so the loudest voice has 0x3FFF of the chip's 0x7FFF:
// half scale (knowledge/audio_rules.md A-VOLUME).
constexpr float kVoiceScale = 0.5f;

float pan_left(float p) { return std::min(1.0f, 2.0f * (1.0f - p)); }
float pan_right(float p) { return std::min(1.0f, 2.0f * p); }

// 4.12 pitch for a sample of `rate` Hz played `semitones` away from its own pitch.
u16 pitch_for(u32 rate, double semitones) {
    const double step = static_cast<double>(rate) / kSampleRate * std::exp2(semitones / 12.0);
    return static_cast<u16>(std::clamp(std::lround(step * 4096.0), 1L, 0x3FFFL));
}

} // namespace

// ---------------------------------------------------------------------------------------------------------
// The bank
// ---------------------------------------------------------------------------------------------------------

bool ToneBank::parse(std::span<const u8> hd, std::string& error) {
    *this = ToneBank{};
    if (!has_id(hd, 0, "IECSsreV") || !has_id(hd, 0x10, "IECSdaeH")) {
        error = "not a sound-kit HD (SCEIVers and SCEIHead chunks expected)";
        return false;
    }
    bd_size = rd32(hd, 0x20);
    const u32 prog = rd32(hd, 0x24), sset = rd32(hd, 0x28), smpl = rd32(hd, 0x2C), vagi = rd32(hd, 0x30),
              setb = rd32(hd, 0x34);

    if (vagi != kNone) {
        if (!has_id(hd, vagi, "IECSigaV")) {
            error = "the Vagi chunk is missing";
            return false;
        }
        const u32 max = rd32(hd, vagi + 12);
        for (u32 i = 0; i <= max && i < 4096; ++i) {
            const u32 off = rd32(hd, vagi + 16 + 4 * i);
            VagEntry e;
            if (off != kNone && vagi + off + 8 <= hd.size()) {
                e.offset = rd32(hd, vagi + off);
                e.rate = rd16(hd, vagi + off + 4);
                e.attr = rd8(hd, vagi + off + 6);
            }
            vags.push_back(e);
        }
    }

    if (setb != kNone) {
        if (!has_id(hd, setb, "IECSbteS")) {
            error = "the Setb chunk is missing";
            return false;
        }
        const u32 size = rd32(hd, setb + 8), table = rd32(hd, setb + 16);
        const u32 count = rd32(hd, setb + table) + 1;
        if (count > 256) {
            error = "implausible Setb set count";
            return false;
        }
        for (u32 k = 0; k < count; ++k) {
            const u32 off = rd32(hd, setb + table + 4 + 4 * k);
            const u32 next = k + 1 < count ? rd32(hd, setb + table + 4 + 4 * (k + 1)) : size;
            std::vector<SeTone> tones;
            if (off != kNone && next > off) {
                const u32 header = rd32(hd, setb + off);
                const u32 records = header < next - off ? (next - off - header) / 50 : 0;
                for (u32 i = 0; i < records; ++i) {
                    const u32 r =
                        setb + off + 4 + 50 * i; // the set's first word is 8; the first record starts 4 bytes in
                    if (r + 50 > hd.size()) break;
                    SeTone t;
                    t.vag = rd16(hd, r + 4);
                    t.volume = rd8(hd, r + 7);
                    t.pan = rd8(hd, r + 8);
                    t.transpose = static_cast<s8>(rd8(hd, r + 9));
                    t.fine = static_cast<s8>(rd8(hd, r + 10));
                    t.mix = rd8(hd, r + 17);
                    t.adsr1 = rd16(hd, r + 18);
                    t.adsr2 = rd16(hd, r + 20);
                    t.present = t.vag < vags.size() && vags[t.vag].rate != 0;
                    tones.push_back(t);
                }
            }
            se_sets.push_back(std::move(tones));
        }
    }

    if (smpl != kNone && has_id(hd, smpl, "IECSlpmS")) {
        const u32 max = rd32(hd, smpl + 12);
        for (u32 i = 0; i <= max && i < 4096; ++i) {
            const u32 off = rd32(hd, smpl + 16 + 4 * i);
            MidiSample s;
            if (off != kNone) {
                const u32 r = smpl + off;
                s.vag = rd16(hd, r);
                s.pan = rd8(hd, r + 3);
                s.volume = rd8(hd, r + 4);
                s.root = rd8(hd, r + 11);
                s.fine = static_cast<s8>(rd8(hd, r + 12));
                s.adsr1 = rd16(hd, r + 18);
                s.adsr2 = rd16(hd, r + 20);
            }
            samples.push_back(s);
        }
    }
    if (sset != kNone && has_id(hd, sset, "IECStesS")) {
        const u32 max = rd32(hd, sset + 12);
        for (u32 i = 0; i <= max && i < 4096; ++i) {
            const u32 off = rd32(hd, sset + 16 + 4 * i);
            sample_sets.push_back(off == kNone ? 0xFFFF : rd16(hd, sset + off + 4));
        }
    }
    if (prog != kNone && has_id(hd, prog, "IECSgorP")) {
        const u32 max = rd32(hd, prog + 12);
        for (u32 i = 0; i <= max && i < 256; ++i) {
            const u32 off = rd32(hd, prog + 16 + 4 * i);
            MidiProgram p;
            if (off != kNone) {
                const u32 r = prog + off, header = rd32(hd, r);
                const u32 count = rd8(hd, r + 4), stride = rd8(hd, r + 5);
                p.present = true;
                p.volume = rd8(hd, r + 6);
                p.pan = rd8(hd, r + 7);
                p.transpose = static_cast<s8>(rd8(hd, r + 8));
                p.detune = static_cast<s8>(rd8(hd, r + 9));
                for (u32 k = 0; k < count && stride >= 20; ++k) {
                    const u32 s =
                        r + header + k * stride; // the program's first word is the offset of its splits from its start
                    MidiSplit sp;
                    sp.sample_set = rd16(hd, s);
                    sp.low = rd8(hd, s + 2);
                    sp.high = rd8(hd, s + 4);
                    sp.volume = rd8(hd, s + 16);
                    sp.pan = rd8(hd, s + 17);
                    sp.transpose = static_cast<s8>(rd8(hd, s + 18));
                    sp.detune = static_cast<s8>(rd8(hd, s + 19));
                    p.splits.push_back(sp);
                }
            }
            programs.push_back(std::move(p));
        }
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------
// The sequence data
// ---------------------------------------------------------------------------------------------------------

bool SequenceData::parse(std::span<const u8> sq, std::string& error) {
    *this = SequenceData{};
    if (!has_id(sq, 0, "IECSsreV") || !has_id(sq, 0x10, "IECSuqeS")) {
        error = "not sound-kit sequence data (SCEIVers and SCEISequ chunks expected)";
        return false;
    }
    bytes.assign(sq.begin(), sq.end());
    const std::span<const u8> b(bytes);
    const u32 midi_chunk = rd32(b, 0x24), se_chunk = rd32(b, 0x28);

    if (se_chunk != kNone) {
        if (!has_id(b, se_chunk, "IECSqseS")) {
            error = "the Sesq chunk is missing";
            return false;
        }
        const u32 sets = rd32(b, se_chunk + 12) + 1;
        if (sets > 256) {
            error = "implausible Sesq set count";
            return false;
        }
        for (u32 i = 0; i < sets; ++i) {
            const u32 so = rd32(b, se_chunk + 0x20 + 4 * i);
            std::vector<SeSequence> seqs;
            if (so != kNone) {
                const u32 s = se_chunk + so;
                const u32 count = rd32(b, s) + 1;
                for (u32 k = 0; k < count && k < 4096; ++k) {
                    const u32 eo = rd32(b, s + 16 + 4 * k);
                    SeSequence q;
                    if (eo != kNone) {
                        const u32 e = se_chunk + eo, header = rd32(b, e), length = rd32(b, e + 8);
                        if (header < 0x1000 && e + header + length <= b.size()) {
                            q.present = true;
                            q.volume = rd8(b, e + 4);
                            q.pan = rd8(b, e + 5);
                            q.resolution = std::max<u16>(rd16(b, e + 6), 1);
                            q.offset = e + header;
                            q.size = length;
                        }
                    }
                    seqs.push_back(q);
                }
            }
            se_sets.push_back(std::move(seqs));
        }
    }
    if (midi_chunk != kNone && has_id(b, midi_chunk, "IECSidiM")) {
        const u32 size = rd32(b, midi_chunk + 8), count = rd32(b, midi_chunk + 12) + 1;
        for (u32 i = 0; i < count && i < 4096; ++i) {
            const u32 off = rd32(b, midi_chunk + 16 + 4 * i);
            MidiSequence m;
            if (off != kNone) {
                const u32 next = i + 1 < count ? rd32(b, midi_chunk + 16 + 4 * (i + 1)) : size;
                const u32 e = midi_chunk + off, header = rd32(b, e);
                if (next > off && header < next - off && e + (next - off) <= b.size()) {
                    m.present = true;
                    m.division = std::max<u16>(rd16(b, e + 4), 1);
                    m.offset = e + header;
                    m.size = next - off - header;
                }
            }
            midi.push_back(m);
        }
    }
    return true;
}

u32 read_vlq(const u8*& p, const u8* end) {
    u32 value = 0;
    while (p < end) {
        const u8 byte = *p++;
        value = (value << 7) | (byte & 0x7F);
        if (!(byte & 0x80)) break;
    }
    return value;
}

bool decode_se_event(const u8* p, const u8* end, SeEvent& out) {
    if (p >= end) return false;
    out = SeEvent{};
    switch (p[0]) {
    case 0x90:
    case 0xA0:
        if (end - p < 4) return false;
        out.kind = p[0] == 0x90 ? SeEvent::Trigger : SeEvent::Release;
        out.tone = (static_cast<u32>(p[1] & 0x7F) << 7) | (p[2] & 0x7F);
        out.value = p[3];
        out.length = 4;
        return true;
    case 0xB0: { // tone, a parameter, a time (a quantity) and a 16-bit value
        if (end - p < 4) return false;
        out.kind = SeEvent::Ramp;
        out.tone = (static_cast<u32>(p[1] & 0x7F) << 7) | (p[2] & 0x7F);
        out.value = p[3];
        const u8* q = p + 4;
        read_vlq(q, end);
        if (end - q < 2) return false;
        out.length = static_cast<u32>(q + 2 - p);
        return true;
    }
    case 0xC0:
        out.kind = SeEvent::Mode;
        out.length = (end - p >= 2 && p[1] == 0x7F) ? 2 : 6;
        return static_cast<u32>(end - p) >= out.length;
    case 0xFF:
        out.kind = SeEvent::End;
        out.length = 1;
        return true;
    default:
        return false;
    }
}

// ---------------------------------------------------------------------------------------------------------
// The kit
// ---------------------------------------------------------------------------------------------------------

SoundKit::SoundKit(Mixer& mixer) : mixer_(mixer) {}

bool SoundKit::bank_hd(u32 id, std::span<const u8> hd, std::string& error) {
    if (id >= banks_.size()) return false;
    auto bank = std::make_unique<ToneBank>();
    const bool ok = bank->parse(hd, error);
    if (banks_[id]) bank->bd_size = banks_[id]->bd_size;
    banks_[id] = std::move(bank);
    return ok;
}

void SoundKit::bank_bd(u32 id, u32 address, u32 size) {
    if (id >= banks_.size()) return;
    if (!banks_[id]) banks_[id] = std::make_unique<ToneBank>();
    bank_address_[id] = address;
    banks_[id]->bd_size = size;
}

void SoundKit::bank_deleted(u32 id) {
    if (id < banks_.size()) banks_[id].reset();
}

bool SoundKit::data_created(u32 id, std::span<const u8> sq, std::string& error) {
    if (id >= data_.size()) return false;
    auto data = std::make_unique<SequenceData>();
    const bool ok = data->parse(sq, error);
    data_[id] = std::move(data);
    return ok;
}

void SoundKit::data_deleted(u32 id) {
    if (id < data_.size()) data_[id].reset();
}

u32 SoundKit::active_count() const {
    u32 n = 0;
    for (const SequenceInstance& s : instances_) n += s.active;
    return n;
}

u32 SoundKit::active_on_track(u32 track) const {
    u32 n = 0;
    for (const SequenceInstance& s : instances_) n += s.active && s.track == track;
    return n;
}

void SoundKit::set_master(u64 now, u32 left7, u32 right7) {
    if (left7 == master_left_ && right7 == master_right_) return;
    master_left_ = left7;
    master_right_ = right7;
    mixer_.master(now, static_cast<float>(left7) / 127.0f, static_cast<float>(right7) / 127.0f);
}

void SoundKit::set_effect(u64 now, bool enabled, u32 volume15) {
    mixer_.reverb(now, enabled, static_cast<float>(volume15) / 32767.0f);
}

void SoundKit::start(u32 handle, u32 track, u32 bank, u32 data, u32 set, u32 index, u64 now) {
    static_assert(std::tuple_size_v<decltype(instances_)> == 32);
    SequenceInstance& s = instances_[handle & 31];
    if (s.active) mixer_.stop_owner(now, s.serial); // a handle that comes round again takes over
    s = SequenceInstance{};
    s.active = true;
    s.handle = handle & 31;
    s.track = track;
    s.serial = next_serial_++;
    s.bank = bank;
    s.data = data;
    s.start = now;
    s.channel_volume.fill(100);
    s.channel_pan.fill(64);
    ++sequences_started;
    const SequenceData* d = this->data(data);
    if (d && set < d->se_sets.size() && index < d->se_sets[set].size() && d->se_sets[set][index].present) {
        const SeSequence& q = d->se_sets[set][index];
        s.midi = false;
        s.offset = q.offset;
        s.end = q.offset + q.size;
        s.position = q.offset;
        s.ticks_per_second = q.resolution;
        s.sequence_volume = q.volume;
        s.sequence_pan = q.pan;
        const u8* p = d->bytes.data() + s.position;
        const u8* limit = d->bytes.data() + s.end;
        s.tick = read_vlq(p, limit);
        s.position = static_cast<u32>(p - d->bytes.data());
    } else if (d && set == 0 && index < d->midi.size() && d->midi[index].present && d->se_sets.empty()) {
        const MidiSequence& m = d->midi[index];
        s.midi = true;
        s.offset = m.offset;
        s.end = m.offset + m.size;
        s.position = m.offset;
        s.ticks_per_second = m.division; // ticks per quarter note here
        const u8* p = d->bytes.data() + s.position;
        const u8* limit = d->bytes.data() + s.end;
        s.tick = read_vlq(p, limit);
        s.position = static_cast<u32>(p - d->bytes.data());
    } else {
        // A sequence the data does not hold: the instance stays until it is stopped (knowledge/audio_rules.md
        // A-KIT-MISSING).
        s.offset = s.end = s.position = 0;
        s.idle = true;
    }
}

bool SoundKit::stop(u32 handle, u64 now) {
    if (handle >= instances_.size() || !instances_[handle].active) return false;
    SequenceInstance& s = instances_[handle];
    mixer_.stop_owner(now, s.serial);
    s.active = false;
    return true;
}

void SoundKit::stop_track(u32 track, u64 now) {
    for (SequenceInstance& s : instances_)
        if (s.active && s.track == track) stop(s.handle, now);
}

void SoundKit::finish(SequenceInstance& s, u64) {
    s.active = false;
    ++sequences_ended;
}

void SoundKit::advance(u64 now) {
    for (SequenceInstance& s : instances_) {
        if (!s.active || s.idle) continue;
        if (s.midi)
            run_midi(s, now);
        else
            run_se(s, now);
    }
}

void SoundKit::trigger_se(SequenceInstance& s, u64 at, u32 tone, u8 velocity) {
    const ToneBank* bank = this->bank(s.bank);
    const u32 set = tone / 128, index = tone % 128;
    if (!bank || set >= bank->se_sets.size() || index >= bank->se_sets[set].size() ||
        !bank->se_sets[set][index].present) {
        ++missing_tones;
        return;
    }
    const SeTone& t = bank->se_sets[set][index];
    const VagEntry& vag = bank->vags[t.vag];
    VoiceStart v;
    v.owner = s.serial;
    v.tone = tone;
    v.address = bank_address_[s.bank] + vag.offset;
    v.pitch = pitch_for(vag.rate, t.transpose + t.fine / 128.0);
    v.adsr1 = t.adsr1;
    v.adsr2 = t.adsr2;
    const int pan = std::clamp(static_cast<int>(t.pan) + static_cast<int>(s.sequence_pan) - 64, 0, 127);
    const float p = static_cast<float>(pan) / 127.0f;
    const float gain = kVoiceScale * (static_cast<float>(s.sequence_volume) / 127.0f) *
                       (static_cast<float>(velocity) / 127.0f) * (static_cast<float>(t.volume) / 127.0f);
    v.gain_l = gain * pan_left(p);
    v.gain_r = gain * pan_right(p);
    if (t.mix & 4) v.send_l = v.gain_l;
    if (t.mix & 8) v.send_r = v.gain_r;
    mixer_.voice_on(at, v);
    ++triggers;
}

void SoundKit::run_se(SequenceInstance& s, u64 now) {
    const SequenceData* d = this->data(s.data);
    if (!d) {
        s.active = false;
        return;
    }
    const u8* base = d->bytes.data();
    while (s.active) {
        const u64 at = s.start + s.tick * kSampleRate / s.ticks_per_second;
        if (at > now) break;
        SeEvent e;
        if (s.position >= s.end || !decode_se_event(base + s.position, base + s.end, e)) {
            if (s.position < s.end) ++unknown_events;
            finish(s, at);
            break;
        }
        s.position += e.length;
        ++s.events;
        switch (e.kind) {
        case SeEvent::Trigger:
            trigger_se(s, at, e.tone, e.value);
            break;
        case SeEvent::Release:
            mixer_.voice_off(at, s.serial, e.tone);
            ++releases;
            break;
        case SeEvent::Ramp:
        case SeEvent::Mode:
            break;
        case SeEvent::End:
            finish(s, at);
            break;
        }
        if (!s.active) break;
        const u8* p = base + s.position;
        s.tick += read_vlq(p, base + s.end);
        s.position = static_cast<u32>(p - base);
    }
}

void SoundKit::note_on(SequenceInstance& s, u64 at, u32 channel, u32 note, u32 velocity) {
    const ToneBank* bank = this->bank(s.bank);
    if (!bank || s.program[channel] >= bank->programs.size() || !bank->programs[s.program[channel]].present) {
        ++missing_tones;
        return;
    }
    const MidiProgram& prog = bank->programs[s.program[channel]];
    for (const MidiSplit& sp : prog.splits) {
        if (note < sp.low || note > sp.high || sp.sample_set >= bank->sample_sets.size()) continue;
        const u16 sample_index = bank->sample_sets[sp.sample_set];
        if (sample_index >= bank->samples.size()) continue;
        const MidiSample& smp = bank->samples[sample_index];
        if (smp.vag >= bank->vags.size() || bank->vags[smp.vag].rate == 0) continue;
        const VagEntry& vag = bank->vags[smp.vag];
        VoiceStart v;
        v.owner = s.serial;
        v.tone = (channel << 8) | note;
        v.address = bank_address_[s.bank] + vag.offset;
        const double semitones =
            static_cast<double>(static_cast<int>(note) - smp.root + prog.transpose + sp.transpose) +
            (smp.fine + prog.detune + sp.detune) / 128.0 + (s.bend[channel] / 8192.0) * 2.0;
        v.pitch = pitch_for(vag.rate, semitones);
        v.adsr1 = smp.adsr1;
        v.adsr2 = smp.adsr2;
        const float gain = kVoiceScale * (static_cast<float>(velocity) / 127.0f) * (smp.volume / 127.0f) *
                           (sp.volume / 127.0f) * (prog.volume / 127.0f) * (s.channel_volume[channel] / 127.0f);
        const float p = static_cast<float>(std::clamp<int>(s.channel_pan[channel], 0, 127)) / 127.0f;
        v.gain_l = gain * pan_left(p);
        v.gain_r = gain * pan_right(p);
        mixer_.voice_on(at, v);
        ++triggers;
    }
    ++midi_notes;
}

void SoundKit::run_midi(SequenceInstance& s, u64 now) {
    const SequenceData* d = this->data(s.data);
    if (!d) {
        s.active = false;
        return;
    }
    const u8* base = d->bytes.data();
    const u8* end = base + s.end;
    const auto time_of = [&](u64 tick) {
        // Samples from the tempo change: ticks * (microseconds a quarter note) / division / 1,000,000 seconds.
        return s.start + s.tempo_sample +
               (tick - s.tempo_tick) * s.tempo_us * kSampleRate / (u64{s.ticks_per_second} * 1'000'000);
    };
    while (s.active) {
        const u64 at = time_of(s.tick);
        if (at > now) break;
        if (s.position >= s.end) {
            finish(s, at);
            break;
        }
        const u8* p = base + s.position;
        u8 status = *p;
        if (status & 0x80) {
            ++p;
            s.running = status;
        } else {
            status = s.running;
        }
        const u32 channel = status & 0x0F;
        const u8 type = status & 0xF0;
        bool done = false;
        if (type == 0xF0 && status == 0xFF) {
            if (p >= end) {
                finish(s, at);
                break;
            }
            const u8 meta = *p++;
            const u32 len = read_vlq(p, end);
            if (meta == 0x2F)
                done = true;
            else if (meta == 0x51 && len >= 3 && p + 3 <= end) {
                s.tempo_sample = time_of(s.tick) - s.start;
                s.tempo_tick = s.tick;
                s.tempo_us = (static_cast<u32>(p[0]) << 16) | (static_cast<u32>(p[1]) << 8) | p[2];
            }
            p += len;
        } else if (type == 0xF0) {
            const u32 len = read_vlq(p, end);
            p += len;
        } else {
            const u32 data_bytes = (type == 0xC0 || type == 0xD0) ? 1 : 2;
            if (end - p < data_bytes) {
                finish(s, at);
                break;
            }
            const u8 a = p[0], b = data_bytes == 2 ? p[1] : 0;
            p += data_bytes;
            switch (type) {
            case 0x80:
                mixer_.voice_off(at, s.serial, (channel << 8) | a);
                break;
            case 0x90:
                if (b == 0)
                    mixer_.voice_off(at, s.serial, (channel << 8) | a);
                else
                    note_on(s, at, channel, a, b);
                break;
            case 0xB0:
                if (a == 7)
                    s.channel_volume[channel] = b;
                else if (a == 10)
                    s.channel_pan[channel] = b;
                break;
            case 0xC0:
                s.program[channel] = a;
                break;
            case 0xE0:
                s.bend[channel] = ((static_cast<s32>(b) << 7) | a) - 8192;
                break;
            default:
                break;
            }
        }
        ++s.events;
        s.position = static_cast<u32>(p - base);
        if (done) {
            finish(s, at);
            break;
        }
        s.tick += read_vlq(p, end);
        s.position = static_cast<u32>(p - base);
    }
}

} // namespace p3fes::audio
