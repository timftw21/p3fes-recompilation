#include "audio/sound_kit.h"

#include <algorithm>
#include <bit>

namespace p3fes::audio {

namespace {

constexpr u32 kNone = 0xFFFF'FFFFu;

using Bytes = std::span<const u8>;

Bytes chunk(Bytes file, u32 offset, std::string_view id) {
    const auto tag = slice(file, offset, 12);
    if (std::memcmp(tag.data(), id.data(), 8) != 0) fail("missing {} chunk", id);
    const u32 size = load<u32>(tag, 8);
    if (size < 12) fail("invalid {} chunk size", id);
    return slice(file, offset, size);
}

// Each offset is relative to the chunk, including offsets listed by nested set tables.
std::vector<u32> offsets(Bytes b, size_t table, u32 last) {
    const size_t count = last == kNone ? 0 : size_t{last} + 1;
    const Bytes entries = slice(b, table, count * 4);
    std::vector<u32> result(count);
    for (size_t i = 0; i < count; ++i) {
        result[i] = load<u32>(entries, i * 4);
        if (result[i] != kNone && (result[i] < table + entries.size() || result[i] >= b.size()))
            fail("invalid sound-kit record offset {}", result[i]);
    }
    return result;
}

template<class F>
void records(Bytes b, size_t table, u32 last, F visit) {
    const auto index = offsets(b, table, last);
    auto ends = index;
    ends.push_back(static_cast<u32>(b.size()));
    std::ranges::sort(ends);
    for (u32 offset : index) {
        if (offset == kNone) visit(Bytes{});
        else visit(slice(b, offset, *std::ranges::upper_bound(ends, offset) - offset));
    }
}

u64 event_time(const SequenceInstance& s, u32* remainder = nullptr) {
    if (!s.midi) {
        // MODSESQ stores intervals in 1/128 us. Each service credits its time first and drains all due ticks.
        constexpr u64 period = kKitPeriodUs * 128;
        const u64 interval = 128'000'000 / s.ticks_per_second;
        u64 elapsed;
        if (__builtin_mul_overflow(s.tick, interval, &elapsed)) return UINT64_MAX;
        const u64 services = std::max<u64>(1, elapsed / period + (elapsed % period != 0));
        u64 at;
        if (__builtin_add_overflow(s.start, service_frame(s.service + services), &at)) return UINT64_MAX;
        return at;
    }
    // 48,000 / 1,000,000 reduces to 6 / 125. Divide ticks first so even the slowest MIDI tempo fits.
    static_assert(kSampleRate == 48000);
    const u64 ticks = s.tick - s.tempo_tick;
    const u64 divisor = s.ticks_per_second * 125ull;
    const u64 scale = s.tempo_us * 6ull;
    const u64 fraction = (ticks % divisor) * scale + s.tempo_remainder;
    if (remainder) *remainder = static_cast<u32>(fraction % divisor);
    u64 at;
    if (__builtin_mul_overflow(ticks / divisor, scale, &at) ||
        __builtin_add_overflow(at, fraction / divisor, &at) ||
        __builtin_add_overflow(at, s.tempo_sample, &at) || __builtin_add_overflow(at, s.start, &at))
        return UINT64_MAX;
    return at;
}

} // namespace

// ---------------------------------------------------------------------------------------------------------
// The bank
// ---------------------------------------------------------------------------------------------------------

bool ToneBank::parse(Bytes hd, std::string& error) try {
    *this = {};
    error.clear();
    const auto version = chunk(hd, 0, "IECSsreV");
    const auto head = chunk(hd, static_cast<u32>(version.size()), "IECSdaeH");
    hd = slice(hd, 0, load<u32>(head, 12));
    bd_size = load<u32>(head, 16);
    const auto each = [&](u32 field, std::string_view id, auto visit) {
        const u32 addr = load<u32>(head, field);
        if (addr != kNone) {
            const auto b = chunk(hd, addr, id);
            records(b, 16, load<u32>(b, 12), visit);
        }
    };
    each(32, "IECSigaV", [&](Bytes r) {
        auto& vag = vags.emplace_back();
        if (r.empty()) return;
        vag.offset = load<u32>(r, 0);
        vag.rate = load<u16>(r, 4);
        vag.attr = load<u8>(r, 6);
        if (vag.rate && (vag.offset % kVagBlockBytes || vag.offset >= bd_size)) fail("invalid VAG offset");
    });
    // The BD transfer defines the readable range. A recording stops at its VAG flags, not the next
    // start address. Different entries can refer to overlapping parts of the same recording.
    const u32 setb = load<u32>(head, 36);
    if (setb != kNone) {
        const auto b = chunk(hd, setb, "IECSbteS");
        const size_t table = load<u32>(b, 16);
        records(b, table + 4, load<u32>(b, table), [&](Bytes set) {
            auto& tones = se_sets.emplace_back();
            if (set.empty()) return;
            const size_t header = load<u32>(set, 0);
            if (header != 8 || header > set.size()) fail("invalid Setb tone header");
            const size_t count = (set.size() - header) / 50;
            if (count > 128) fail("invalid Setb tone count");
            for (size_t i = 0; i < count; ++i) {
                const auto r = slice(set, header + 50 * i, 50);
                const auto signed8 = [&](size_t at) { return static_cast<s8>(r[at]); };
                const auto signed16 = [&](size_t at) { return static_cast<s16>(load<u16>(r, at)); };
                auto& t = tones.emplace_back();
                t.vag = load<u16>(r, 0);
                t.volume = r[3];
                t.pan = r[4];
                t.transpose = signed8(5);
                t.fine = signed8(6);
                t.priority = r[9];
                t.mix = r[13];
                t.adsr1 = load<u16>(r, 14);
                t.adsr2 = load<u16>(r, 16);
                // Bits 0 and 2, and 4 and 6, start the modulation with the key on: every modulated tone on the disc.
                if (r[49] & 0x05) t.vibrato = {r[18], load<u16>(r, 24), load<u16>(r, 38), signed16(28), signed16(30)};
                if (r[49] & 0x50) t.tremolo = {r[19], load<u16>(r, 26), load<u16>(r, 40), signed8(32), signed8(33)};
                t.present = t.vag < vags.size() && vags[t.vag].rate != 0;
            }
        });
    }
    each(28, "IECSlpmS", [&](Bytes r) {
        auto& s = samples.emplace_back();
        if (r.empty()) return;
        r = slice(r, 0, 42);
        s.vag = load<u16>(r, 0);
        s.low = r[2];
        s.high = r[4];
        s.root = r[11];
        s.fine = static_cast<s8>(r[12]);
        s.pan = r[13];
        s.priority = r[15];
        s.volume = r[16];
        s.adsr1 = load<u16>(r, 18);
        s.adsr2 = load<u16>(r, 20);
        s.vibrato_delay = load<u16>(r, 32);
        s.vibrato_fade = load<u16>(r, 34);
        s.tremolo_delay = load<u16>(r, 36);
        s.tremolo_fade = load<u16>(r, 38);
        s.lfo = r[40];
        s.mix = r[41];
    });
    each(24, "IECStesS", [&](Bytes r) {
        auto& set = sample_sets.emplace_back();
        if (r.empty()) return;
        const size_t count = load<u8>(r, 3);
        set.low = r[1];
        set.high = r[2];
        for (size_t i = 0; i < count; ++i) set.layers.push_back(load<u16>(r, 4 + i * 2));
    });
    each(20, "IECSgorP", [&](Bytes r) {
        auto& p = programs.emplace_back();
        if (r.empty()) return;
        const size_t header = load<u32>(r, 0);
        const auto info = slice(r, 0, 36);
        const u32 count = info[4], stride = info[5];
        if (header < info.size() || (count && stride < 20)) fail("invalid program split header");
        const auto splits = slice(r, header, size_t{count} * stride);
        p.present = true;
        p.volume = info[6];
        p.pan = info[7];
        p.transpose = static_cast<s8>(info[8]);
        p.detune = static_cast<s8>(info[9]);
        p.vibrato = {info[14], load<u16>(info, 20), 0, load<s16>(info, 24), load<s16>(info, 26)};
        p.tremolo = {info[15], load<u16>(info, 22), 0, static_cast<s8>(info[32]), static_cast<s8>(info[33])};
        for (size_t k = 0; k < count; ++k) {
            const auto s = splits.subspan(k * stride, stride);
            auto& sp = p.splits.emplace_back();
            sp.sample_set = load<u16>(s, 0);
            sp.bend_down = load<u16>(s, 6);
            sp.bend_up = load<u16>(s, 8);
            sp.low = s[2];
            sp.high = s[4];
            sp.volume = s[16];
            sp.pan = s[17];
            sp.transpose = static_cast<s8>(s[18]);
            sp.detune = static_cast<s8>(s[19]);
        }
    });
    return true;
} catch (const Failure& ex) {
    *this = {};
    error = ex.what();
    return false;
}

bool SequenceData::parse(Bytes sq, std::string& error) try {
    *this = {};
    error.clear();
    const auto version = chunk(sq, 0, "IECSsreV");
    const auto head = chunk(sq, static_cast<u32>(version.size()), "IECSuqeS");
    sq = slice(sq, 0, load<u32>(head, 12));
    const u32 midi_chunk = load<u32>(head, 20), se_chunk = load<u32>(head, 24);
    if (se_chunk != kNone) {
        const auto b = chunk(sq, se_chunk, "IECSqseS");
        for (u32 set : offsets(b, 32, load<u32>(b, 12))) {
            auto& sequences = se_sets.emplace_back();
            if (set == kNone) continue;
            for (u32 e : offsets(b, size_t{set} + 16, load<u32>(b, set))) {
                auto& q = sequences.emplace_back();
                if (e == kNone) continue;
                const auto h = slice(b, e, 12);
                const u32 header = load<u32>(h, 0);
                q.resolution = load<u16>(h, 6);
                if (header < h.size() || !q.resolution) fail("invalid Sesq event header");
                const auto events = slice(b, size_t{e} + header, load<u32>(h, 8));
                q.present = true;
                q.volume = h[4];
                q.pan = h[5];
                q.header = se_chunk + e;
                q.offset = static_cast<u32>(events.data() - sq.data());
                q.size = static_cast<u32>(events.size());
            }
        }
    }
    if (midi_chunk != kNone) {
        const auto b = chunk(sq, midi_chunk, "IECSidiM");
        records(b, 16, load<u32>(b, 12), [&](Bytes r) {
            auto& m = midi.emplace_back();
            if (r.empty()) return;
            const size_t header = load<u32>(r, 0);
            m.division = load<u16>(r, 4);
            if (header < 6 || header >= r.size() || !m.division) fail("invalid MIDI sequence header");
            m.present = true;
            m.offset = static_cast<u32>(r.data() + header - sq.data());
            m.size = static_cast<u32>(r.size() - header);
        });
    }
    bytes.assign(sq.begin(), sq.end());
    return true;
} catch (const Failure& ex) {
    *this = {};
    error = ex.what();
    return false;
}

u32 read_vlq(const u8*& p, const u8* end) {
    u32 value = 0;
    for (u32 i = 0; i < 4 && p < end; ++i) {
        const u8 byte = *p++;
        value = (value << 7) | (byte & 0x7F);
        if (!(byte & 0x80)) return value;
    }
    return kNone;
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
        out.duration = read_vlq(q, end);
        if (out.duration == kNone || (out.value != 14 && out.value != 15)) return false;
        if (end - q < 2) return false;
        out.amount = load<u16>(q);
        out.length = static_cast<u32>(q + 2 - p);
        return true;
    }
    case 0xC0:
        out.kind = SeEvent::Mode;
        if (end - p < 2) return false;
        out.value = p[1];
        out.length = out.value == 0x7F ? 2 : 6;
        if (end - p < out.length) return false;
        if (out.value == 0x7F) return true;
        if (out.value > 1) return false;
        out.loop_id = p[2];
        out.amount = load<u16>(p + 3);
        out.repeats = p[5];
        return true;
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
    if (!bank->parse(hd, error)) return false;
    if (banks_[id]) end_where([&](const SequenceInstance& s) { return s.bank == id; });
    banks_[id] = std::move(bank);
    return true;
}

void SoundKit::bank_bd(u32 id, u32 address, u32 size) {
    if (id >= banks_.size()) return;
    if (bank_size_[id]) end_where([&](const SequenceInstance& s) { return s.bank == id; });
    bank_address_[id] = address;
    bank_size_[id] = size;
}

void SoundKit::end(SequenceInstance& s) {
    s.active = s.retained = false;
    allocated_[s.track] &= ~(1u << s.handle);
    playing_[s.track] &= ~(1u << s.handle);
}

// Voices already sounding play on: they need nothing of the sequence, its player or the bank's headers.
template<class F> void SoundKit::end_where(F matches) {
    for (auto& s : instances_) if ((s.active || s.retained) && matches(s)) end(s);
}

void SoundKit::bank_deleted(u32 id, u32 parts) {
    if (id >= banks_.size()) return;
    end_where([&](const SequenceInstance& s) { return s.bank == id; });
    if (parts & 1) banks_[id].reset();
    if (parts & 2) bank_address_[id] = bank_size_[id] = 0;
}

bool SoundKit::data_created(u32 id, std::span<const u8> sq, std::string& error) {
    if (id >= data_.size()) return false;
    auto data = std::make_unique<SequenceData>();
    if (!data->parse(sq, error)) return false;
    data_deleted(id);
    data_[id] = std::move(data);
    return true;
}

void SoundKit::data_deleted(u32 id) {
    if (id >= data_.size()) return;
    end_where([&](const SequenceInstance& s) { return s.data == id; });
    data_[id].reset();
}

s32 SoundKit::status(u32 handle, u32 track) const {
    if (track >= kTracks || handle >= kHandles || !(allocated_[track] & (1u << handle))) return -1;
    const auto& s = instances_[track * kHandles + handle];
    if (!s.active) return 5; // allocated and data finished
    return s.retained ? 3 : 0x103;
}

s32 SoundKit::free_handle(u32 track, u32 from) const {
    if (track >= kTracks || allocated_[track] == UINT32_MAX) return -1;
    const u32 first = from % kHandles;
    return static_cast<s32>((first + std::countr_one(std::rotr(allocated_[track], static_cast<int>(first)))) % kHandles);
}

bool SoundKit::start(u32 handle, u32 track, u32 bank, u32 data, u32 set, u32 index, u64 now, bool retain) {
    const SequenceData* d = this->data(data);
    if (!d) return false;
    const bool effect = set < d->se_sets.size() && index < d->se_sets[set].size() && d->se_sets[set][index].present;
    const bool song = d->se_sets.empty() && set == 0 && index < d->midi.size() && d->midi[index].present;
    if (track >= kTracks || handle >= kHandles || status(handle, track) >= 0 || (!effect && !song)) return false;
    SequenceInstance& s = instances_[track * kHandles + handle];
    s = SequenceInstance{};
    s.active = true;
    s.retained = retain;
    allocated_[track] |= 1u << handle;
    playing_[track] |= 1u << handle;
    s.handle = handle;
    s.track = track;
    s.serial = next_serial_++;
    s.bank = bank;
    s.data = data;
    s.start = effect ? timer_origin_ : now;
    if (effect) s.service = service_at(now - timer_origin_);
    s.channel_volume.fill(100);
    s.channel_pan.fill(64);
    ++sequences_started;
    if (effect) {
        const SeSequence& q = d->se_sets[set][index];
        s.midi = false;
        s.header = q.header;
        s.offset = q.offset;
        s.end = q.offset + q.size;
        s.position = q.offset;
        s.ticks_per_second = q.resolution;
        s.sequence_volume = q.volume;
        s.sequence_pan = q.pan;
        const u8* p = d->bytes.data() + s.position;
        const u8* limit = d->bytes.data() + s.end;
        s.tick = read_vlq(p, limit);
        if (s.tick == kNone) { ++unknown_events; finish(s, now); }
        s.position = static_cast<u32>(p - d->bytes.data());
    } else {
        const MidiSequence& m = d->midi[index];
        s.midi = true;
        s.offset = m.offset;
        s.end = m.offset + m.size;
        s.position = m.offset;
        s.ticks_per_second = m.division; // ticks per quarter note here
        const u8* p = d->bytes.data() + s.position;
        const u8* limit = d->bytes.data() + s.end;
        s.tick = read_vlq(p, limit);
        if (s.tick == kNone) { ++unknown_events; finish(s, now); }
        s.position = static_cast<u32>(p - d->bytes.data());
    }
    return true;
}

bool SoundKit::stop(u32 handle, u32 track, u64 now) {
    if (status(handle, track) < 0) return false;
    SequenceInstance& s = instances_[track * kHandles + handle];
    if (s.active && !s.events) ++stopped_before_first_event;
    if (s.active) mixer_.stop_owner(now, s.serial);
    end(s);
    return true;
}

void SoundKit::detach(u32 track) {
    end_where([&](const SequenceInstance& s) { return s.track == track; });
}

void SoundKit::finish(SequenceInstance& s, u64) {
    if (s.retained) {
        s.active = false;
        playing_[s.track] &= ~(1u << s.handle);
    } else end(s);
    ++sequences_ended;
}

void SoundKit::advance(u64 now) {
    for (;;) {
        SequenceInstance* next = nullptr;
        u64 earliest = now;
        for (u32 track = 0; track < kTracks; ++track)
            for (u32 left = playing_[track]; left; left &= left - 1) {
                SequenceInstance& s = instances_[track * kHandles + static_cast<u32>(std::countr_zero(left))];
                const u64 at = event_time(s);
                if (at < earliest || (at == earliest && !next)) {
                    earliest = at;
                    next = &s;
                }
            }
        if (!next) break;
        if (next->midi) run_midi(*next, earliest);
        else run_se(*next, earliest);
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
    v.service = static_cast<u32>(service_at(at - s.start));
    v.priority = t.priority;
    v.vibrato = t.vibrato;
    v.tremolo = t.tremolo;
    const u64 end = u64{bank_address_[s.bank]} + bank_size_[s.bank];
    if (end > UINT32_MAX || u64{bank_address_[s.bank]} + vag.offset + kVagBlockBytes > end) {
        ++missing_tones;
        return;
    }
    v.end = static_cast<u32>(end);
    v.address = bank_address_[s.bank] + vag.offset;
    v.rate = vag.rate;
    v.tuning = t.transpose * 128 + t.fine;
    v.adsr1 = t.adsr1;
    v.adsr2 = t.adsr2;
    v.pan = static_cast<u8>(std::clamp(t.pan + s.sequence_pan - 64, 0, 127));
    v.volume = static_cast<u16>((velocity * s.sequence_volume / 127) * t.volume);
    v.mix = t.mix;
    mixer_.voice_on(at, v);
    ++triggers;
}

void SoundKit::run_se(SequenceInstance& s, u64 now) {
    const SequenceData* d = this->data(s.data);
    if (!d) {
        end(s);
        return;
    }
    const u8* base = d->bytes.data();
    while (s.active) {
        const u64 at = event_time(s);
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
            mixer_.pitch_slide(at, s.serial, e.tone, e.value == 14 ? e.amount : -static_cast<int>(e.amount),
                               e.duration);
            break;
        case SeEvent::Mode: {
            if (e.value == 0x7F) break;
            auto loop = std::ranges::find(s.loops, e.loop_id, &SequenceInstance::Loop::id);
            if (loop == s.loops.end()) {
                loop = std::ranges::find(s.loops, 0xFF, &SequenceInstance::Loop::id);
                if (loop == s.loops.end()) { ++unknown_events; finish(s, at); break; }
                *loop = {e.loop_id, e.repeats, s.tick};
            } else if (loop->remaining && --loop->remaining == 0) {
                *loop = {};
                break;
            } else if (!e.repeats && s.tick == loop->tick) {
                ++unknown_events; finish(s, at); break; // endless jump with no elapsed time
            }
            loop->tick = s.tick;
            const u64 target = u64{s.header} + e.amount;
            if (target < s.offset || target >= s.end) { ++unknown_events; finish(s, at); break; }
            s.position = static_cast<u32>(target);
            if (e.value == 1) continue; // this form targets the opcode after its delta
            break;
        }
        case SeEvent::End:
            finish(s, at);
            break;
        }
        if (!s.active) break;
        const u8* p = base + s.position;
        const u32 delta = read_vlq(p, base + s.end);
        if (delta == kNone) { ++unknown_events; finish(s, at); break; }
        s.tick += delta;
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
        const auto& set = bank->sample_sets[sp.sample_set];
        if (velocity < set.low || velocity > set.high) continue;
        for (u16 index : set.layers) {
            if (index >= bank->samples.size()) continue;
            const MidiSample& smp = bank->samples[index];
            if (velocity < smp.low || velocity > smp.high || smp.vag >= bank->vags.size()) continue;
            const VagEntry& vag = bank->vags[smp.vag];
            const u64 end = u64{bank_address_[s.bank]} + bank_size_[s.bank];
            if (!vag.rate || end > UINT32_MAX || u64{bank_address_[s.bank]} + vag.offset + kVagBlockBytes > end) {
                ++missing_tones;
                continue;
            }
            VoiceStart v;
            v.owner = s.serial;
            v.tone = (channel << 8) | note;
            v.address = bank_address_[s.bank] + vag.offset;
            v.end = static_cast<u32>(end);
            v.priority = smp.priority;
            v.mix = smp.mix;
            if (smp.lfo & 0x05) {
                v.vibrato = prog.vibrato;
                v.vibrato.delay_ms = smp.vibrato_delay;
                v.vibrato.fade_ms = smp.vibrato_fade;
            }
            if (smp.lfo & 0x50) {
                v.tremolo = prog.tremolo;
                v.tremolo.delay_ms = smp.tremolo_delay;
                v.tremolo.fade_ms = smp.tremolo_fade;
            }
            v.midi.channel = static_cast<u8>(channel);
            v.midi.bend_down = sp.bend_down;
            v.midi.bend_up = sp.bend_up;
            v.rate = vag.rate;
            v.midi.tuning = (static_cast<s32>(note) - smp.root + prog.transpose + sp.transpose) * 128 +
                            smp.fine + prog.detune + sp.detune;
            v.midi.volume = (velocity * prog.volume / 127) * sp.volume / 127 * smp.volume;
            v.midi.pan_offset = prog.pan + sp.pan + smp.pan - 3 * 64;
            v.adsr1 = smp.adsr1;
            v.adsr2 = smp.adsr2;
            v.midi.controls = {s.channel_volume[channel], s.channel_pan[channel], s.bend[channel]};
            mixer_.voice_on(at, v);
            ++triggers;
        }
    }
    ++midi_notes;
}

void SoundKit::run_midi(SequenceInstance& s, u64 now) {
    const SequenceData* d = this->data(s.data);
    if (!d) {
        end(s);
        return;
    }
    const u8* base = d->bytes.data();
    const u8* end = base + s.end;
    while (s.active) {
        const u64 at = event_time(s);
        if (at > now) break;
        if (s.position >= s.end) {
            ++unknown_events;
            finish(s, at);
            break;
        }
        const u8* p = base + s.position;
        u8 status = *p;
        if (status & 0x80) {
            ++p;
            if (status != 0xFF) s.running = status;
        } else {
            status = s.running;
        }
        const u32 channel = status & 0x0F;
        const u8 type = status & 0xF0;
        bool skip_delta = false;
        if (status == 0xFF) {
            if (p == end) { ++unknown_events; finish(s, at); break; }
            const u8 meta = *p++;
            if (meta == 0x2F) { ++s.events; finish(s, at); break; }
            const u32 len = read_vlq(p, end);
            if (len == kNone || len > static_cast<size_t>(end - p) || (meta == 0x51 && len != 3)) {
                ++unknown_events; finish(s, at); break;
            }
            if (meta == 0x51) {
                event_time(s, &s.tempo_remainder);
                s.tempo_sample = at - s.start;
                s.tempo_tick = s.tick;
                s.tempo_us = (u32{p[0]} << 16) | (u32{p[1]} << 8) | p[2];
                if (!s.tempo_us) { ++unknown_events; finish(s, at); break; }
            }
            p += len;
        } else {
            const u32 count = type == 0x80 || type == 0xC0 || type == 0xD0 ? 1 : 2;
            if (type < 0x80 || type >= 0xF0 || end - p < count || (count == 2 && p[0] >= 128)) {
                ++unknown_events; finish(s, at); break;
            }
            skip_delta = (p[count - 1] & 0x80) != 0;
            const u8 a = p[0] & 0x7F, b = count == 2 ? p[1] & 0x7F : 0;
            p += count;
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
                if (a == 7 || a == 10)
                    mixer_.midi_control(at, s.serial, channel, {s.channel_volume[channel], s.channel_pan[channel], s.bend[channel]});
                break;
            case 0xC0:
                s.program[channel] = a;
                break;
            case 0xE0:
                s.bend[channel] = ((static_cast<s32>(b) << 7) | a) - 8192;
                mixer_.midi_control(at, s.serial, channel, {s.channel_volume[channel], s.channel_pan[channel], s.bend[channel]});
                break;
            default:
                break;
            }
        }
        ++s.events;
        s.position = static_cast<u32>(p - base);
        if (!skip_delta) {
            const u32 delta = read_vlq(p, end);
            if (delta == kNone) { ++unknown_events; finish(s, at); break; }
            s.tick += delta;
        }
        s.position = static_cast<u32>(p - base);
    }
}

} // namespace p3fes::audio
