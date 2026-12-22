// CRI's PS2RNA (the output layer of ADX) as natives (DESIGN.txt section 5; knowledge/iop_services.md S-RNA rules). The
// ADX decoder stays translated: it writes 16-bit PCM into one ring buffer (an SJRBF in guest memory) per channel.
// On the console PS2RNA moves that PCM to rings in IOP memory with SIF DMA, the IOP's mixer consumes it at the stream's
// sample rate, and the EE learns how much is queued through the RPC exchange it runs once a frame (PS2RNA_ExecServer).
// ADXT starts playback when enough is queued, computes the playback position from how much has been consumed, and
// ends the stream when the queue has drained, so the native keeps one counter: the samples consumed, driven by the
// virtual clock and published only when ExecServer runs, exactly as the EE would see them. The PCM is kept in native
// rings and goes to the mixer (audio/mixer.h) as it is transferred, as it reaches the IOP's ring; the mixer plays it
// from the play switch on at the stream's rate with the volume and pans PS2RNA holds, so the output has the IOP ring's
// lead over the counter and never waits for the next ExecServer.

#include <algorithm>
#include <cmath>
#include <cstring>

#include "system/audio_source.h"
#include "system/guest_memory.h"
#include "system/natives.h"
#include "system/services.h"

namespace p3fes::system {

namespace natives {

using cpu::Context;

namespace {

constexpr u32 kHandleTable = 0x007A'B850, kHandleStride = 0x64, kHandleCount = 16;
constexpr u32 kNvoices = 0x007A'93F0, kSetupFlag = 0x007A'93F8, kOutputMode = 0x007A'9438, kVoiceTable = 0x007A'9450;
constexpr u32 kRingSamples = 0x2000, kRingBytes = 0x4000, kUnit = 0x40; // the IOP ring, and one transfer unit

// The handle's fields (knowledge/iop_services.md S-RNA-HANDLE).
enum Field : u32 {
    kUsed = 0x00, kChannelsAllocated = 0x04, kSources = 0x18, kIopHandle = 0x20, kCapacity = 0x28, kRingSize = 0x2C,
    kSfreq = 0x30, kVolume = 0x38, kPan0 = 0x40, kPan1 = 0x44, kPlay = 0x50, kActive = 0x52, kXferRequest = 0x58,
    kXferStopped = 0x59, kFlush = 0x5B,
};

// An SJRBF ring buffer SJ (CRI's SJ library, translated): the fields the transfer touches.
enum Sjrbf : u32 {
    kDataBytes = 0x0C, kFreeBytes = 0x10, kDataOffset = 0x18, kBuffer = 0x1C, kBufferSize = 0x20, kMargin = 0x24,
    kTotalFreed = 0x2C, kDataHandedOut = 0x30,
};

u8 rd8(u32 address) { return guest_read<u8>(address); }
void wr8(u32 address, u8 value) { guest_write<u8>(address, value); }

RnaHandle* handle_of(u32 pointer) {
    CriState& cri = services().cri;
    if (pointer < kHandleTable || (pointer - kHandleTable) % kHandleStride != 0) return nullptr;
    const u32 index = (pointer - kHandleTable) / kHandleStride;
    return index < kHandleCount && cri.handles[index].used ? &cri.handles[index] : nullptr;
}

// The mixer's stream slot of a handle is its index in the handle table.
u32 slot_of(const CriState& cri, const RnaHandle& h) { return static_cast<u32>(&h - cri.handles.data()); }

// The previous transfer finishes: the source ring gets its space back (SJRBF PutChunk on the free area).
void complete_transfer(RnaChannel& ch) {
    if (!ch.pending_free || !ch.source) return;
    wr32(ch.source + kFreeBytes, rd32(ch.source + kFreeBytes) + ch.pending_free);
    wr32(ch.source + kTotalFreed, rd32(ch.source + kTotalFreed) + ch.pending_free);
    ch.pending_free = 0;
}

// The next transfer: one chunk (at most the source's contiguous data and the ring's contiguous free space, a multiple of
// 64 bytes) from the head of the source's data area to the ring's tail. The fill counts it from now, and the mixer
// gets the same samples now: they wait in its stream until the play switch and the clock reach them (A-RNA-PCM).
u32 issue_transfer(Services& s, u32 slot, u32 channel, RnaChannel& ch) {
    const u32 sj = ch.source;
    if (!sj) return 0;
    const u32 data = rd32(sj + kDataBytes), offset = rd32(sj + kDataOffset), size = rd32(sj + kBufferSize),
              margin = rd32(sj + kMargin), buffer = rd32(sj + kBuffer);
    if (!size || offset >= size) return 0;
    const u32 source_chunk = static_cast<u32>(std::min<u64>(data, u64{size - offset} + margin));
    const u32 free_bytes = (kRingSamples - ch.fill) * 2, contiguous = std::min(free_bytes, (kRingSamples - ch.write) * 2);
    u32 n = std::min(source_chunk, contiguous) / kUnit * kUnit;
    if (n == 0) return 0;
    std::memcpy(ch.ring.data() + ch.write, guest_ptr(buffer + offset), n);
    s.audio->mixer.stream_push(slot, channel, ch.ring.data() + ch.write, n / 2);
    wr32(sj + kDataOffset, static_cast<u32>((u64{offset} + n) % size));
    wr32(sj + kDataBytes, data - n);
    wr32(sj + kDataHandedOut, rd32(sj + kDataHandedOut) + n);
    ch.write = (ch.write + n / 2) % kRingSamples;
    ch.fill += n / 2;
    ch.pending_free = n;
    s.cri.samples_transferred += n / 2;
    return n;
}

} // namespace

// PS2RNA_Init() (0x0055ff70): reference counted; the first call creates the mixer's state (nvoices voices from the
// setup call, or 16). The original binds the DTX server on the IOP and allocates IOP memory, which the native never does.
void ps2rna_init(Context&) {
    CriState& cri = services().cri;
    wr32(0x007A'943C, ++cri.references);
    if (cri.references != 1) return;
    cri.voice_count = rd32(kSetupFlag) == 0 ? 16 : std::min<u32>(rd32(kNvoices), 32);
    cri.voice_used.fill(false);
    wr32(kOutputMode, 2); // the IOP's output mode: stereo
}

// PS2RNA_Finish() (0x00560698): the last reference tears the mixer down.
void ps2rna_finish(Context&) {
    CriState& cri = services().cri;
    if (!cri.references) return;
    wr32(0x007A'943C, --cri.references);
    if (cri.references) return;
    for (auto& h : cri.handles) {
        if (!h.used) continue;
        for (u32 ch = 0; ch < h.channels; ++ch) complete_transfer(h.ch[ch]);
        services().audio->mixer.stream_close(audio::Mixer::samples_at(services().kernel.now()), slot_of(cri, h));
        wr8(h.guest + kUsed, 0);
        h = RnaHandle{};
    }
    cri.voice_used.fill(false);
}

// PS2RNA_Create(sources, channels) (0x00560758): takes a slot of the guest handle table (the translated setters write
// it), a voice per channel, and keeps the sources' SJRBF addresses. Returns the handle, or 0 when no slot or voice is free.
void ps2rna_create(Context& c) {
    CriState& cri = services().cri;
    const u32 sources = arg32(c, 0), channels = arg32(c, 1);
    if (!cri.references || !sources || channels == 0 || channels > 2) return set_result(c, 0);
    if (!guest_ram_range(sources, channels * 4)) return set_result(c, 0);
    std::array<u32, 2> rings{};
    for (u32 ch = 0; ch < channels; ++ch) {
        rings[ch] = rd32(sources + 4 * ch);
        if (!rings[ch] || !guest_ram_range(rings[ch], kDataHandedOut + 4)) return set_result(c, 0);
    }
    u32 slot = kHandleCount;
    for (u32 i = 0; i < kHandleCount; ++i)
        if (!cri.handles[i].used && rd8(kHandleTable + i * kHandleStride) == 0) {
            slot = i;
            break;
        }
    if (slot == kHandleCount) return set_result(c, 0);
    std::array<s32, 2> voices{-1, -1};
    for (u32 ch = 0; ch < channels; ++ch) {
        for (u32 v = 0; v < cri.voice_count; ++v)
            if (!cri.voice_used[v]) {
                cri.voice_used[v] = true;
                voices[ch] = static_cast<s32>(v);
                break;
            }
        if (voices[ch] < 0) { // not enough voices: release those taken
            for (const s32 v : voices)
                if (v >= 0) cri.voice_used[static_cast<size_t>(v)] = false;
            return set_result(c, 0);
        }
    }
    const u32 guest = kHandleTable + slot * kHandleStride;
    std::memset(guest_ptr(guest), 0, kHandleStride);
    RnaHandle& h = cri.handles[slot];
    h = RnaHandle{};
    h.used = true;
    h.guest = guest;
    h.channels = channels;
    h.voice = voices;
    h.last_cycle = services().kernel.now();
    for (u32 ch = 0; ch < channels; ++ch) {
        const u32 sj = rings[ch];
        h.ch[ch].ring.assign(kRingSamples, 0);
        h.ch[ch].source = sj;
        wr32(guest + 0x08 + 4 * ch, kVoiceTable + 0x18 * static_cast<u32>(voices[ch]));
        wr32(guest + kSources + 4 * ch, sj);
    }
    const u32 first = rings[0];
    wr32(guest + kChannelsAllocated, channels);
    wr32(guest + kIopHandle, 1);
    wr32(guest + kCapacity, rd32(first + kDataBytes) + rd32(first + kFreeBytes));
    wr32(guest + kRingSize, kRingBytes);
    wr8(guest + kActive, static_cast<u8>(channels));
    wr8(guest + 0x53, static_cast<u8>(channels));
    wr8(guest + 0x56, static_cast<u8>(rd32(kOutputMode)));
    wr8(guest + 0x57, static_cast<u8>(rd32(kOutputMode)));
    wr8(guest + kXferStopped, 1);
    // The mixer holds what the transfers push until the play switch (a reused slot was closed and plays by default).
    services().audio->mixer.stream_play(audio::Mixer::samples_at(services().kernel.now()), slot, false);
    wr8(guest + kUsed, 1);
    ++cri.creates;
    set_result(c, static_cast<s32>(guest));
}

// PS2RNA_Destroy(handle) (0x00560af8): the thunk has already stopped the output and the transfers.
void ps2rna_destroy(Context& c) {
    CriState& cri = services().cri;
    RnaHandle* h = handle_of(arg32(c, 0));
    if (!h) return;
    for (u32 ch = 0; ch < h->channels; ++ch) complete_transfer(h->ch[ch]);
    for (const s32 v : h->voice)
        if (v >= 0) cri.voice_used[static_cast<size_t>(v)] = false;
    wr8(h->guest + kUsed, 0);
    services().audio->mixer.stream_close(audio::Mixer::samples_at(services().kernel.now()), slot_of(cri, *h));
    *h = RnaHandle{};
    ++cri.destroys;
}

// PS2RNA_SetXferReq(handle, request) (0x00560c88): 1 asks for the transfer (ExecServer starts it when the rings are
// empty); 0 stops it, finishing the transfer in flight.
void ps2rna_set_xfer_req(Context& c) {
    const u32 guest = arg32(c, 0);
    RnaHandle* h = handle_of(guest);
    const u32 request = arg32(c, 1);
    if (!h) return;
    wr8(guest + kXferRequest, static_cast<u8>(request));
    if (request == 1) return;
    for (u32 ch = 0; ch < h->channels; ++ch) {
        complete_transfer(h->ch[ch]);
        h->ch[ch].running = false;
    }
    wr8(guest + kXferStopped, 1);
    wr8(guest + kXferRequest, 0);
}

// PS2RNA_GetNumData(handle) (0x00560eb0): samples queued in the output ring of channel 0 (0 to 8,192). It changes only
// when ExecServer runs.
void ps2rna_get_num_data(Context& c) {
    const RnaHandle* h = handle_of(arg32(c, 0));
    set_result(c, h ? static_cast<s32>(h->ch[0].fill) : 0);
}

// PS2RNA_GetNumRoom(handle) (0x00560f18): free samples of that ring.
void ps2rna_get_num_room(Context& c) {
    const RnaHandle* h = handle_of(arg32(c, 0));
    set_result(c, h ? static_cast<s32>(kRingSamples - h->ch[0].fill) : 0);
}

// PS2RNA_ExecServer() (0x00561138), once per frame: (a) start the transfer of each handle that asked for it when its rings
// are empty, (b) move one chunk per running channel from the source ring, (c) advance the consumption to the virtual
// time, then apply the commands the setters changed since the last exchange (flush, channel count, sample rate, volume,
// pan, and the play switch last).
void ps2rna_exec_server(Context&) {
    Services& s = services();
    CriState& cri = s.cri;
    ++cri.exec_calls;
    const u64 now = s.kernel.now();
    // Samples arriving at this exchange cannot fill a gap in the preceding interval.
    s.audio->advance(now);
    if (s.options.live_audio) pull_unheard(s.audio->mixer.behind());
    for (RnaHandle& h : cri.handles) {
        if (!h.used) continue;
        const u32 guest = h.guest, active = std::min<u32>(rd8(guest + kActive), h.channels);
        // (a) the per-handle start step
        if (rd8(guest + kXferRequest) == 1) {
            u32 idle = 0;
            for (u32 ch = 0; ch < active; ++ch)
                if (!h.ch[ch].running && h.ch[ch].fill == 0) ++idle;
            if (idle == active && active > 0) {
                for (u32 ch = 0; ch < active; ++ch) h.ch[ch].running = true;
                wr8(guest + kFlush, 0);
            }
        }
        // (b) The old configuration played until now. Stereo channels advance together.
        // Keep the previous fill for accounting, but issue using the room the EE saw.
        u32 queued = h.ch[0].fill;
        if (h.posted_channels == 2) queued = std::min(queued, h.ch[1].fill);
        for (u32 ch = 0; ch < h.channels; ++ch) {
            complete_transfer(h.ch[ch]);
            if (ch < active && h.ch[ch].running) issue_transfer(s, slot_of(cri, h), ch, h.ch[ch]);
        }
        // (c) the IOP side: consumption since the last exchange under the state that held then, then the new commands
        if (h.playing && h.sfreq != 0) {
            const unsigned __int128 elapsed = static_cast<unsigned __int128>(now - h.last_cycle) * h.sfreq + h.accumulator;
            const u64 samples = static_cast<u64>(elapsed / kEeHz);
            h.accumulator = static_cast<u64>(elapsed % kEeHz);
            const u32 take = static_cast<u32>(std::min<u64>(samples, queued));
            for (u32 ch = 0; ch < h.posted_channels; ++ch) {
                RnaChannel& r = h.ch[ch];
                r.read = (r.read + take) % kRingSamples;
                r.fill -= take;
            }
            h.consumed += take;
            h.underrun += samples - take;
            cri.samples_consumed += take;
            cri.samples_underrun += samples - take;
        }
        h.last_cycle = now;
        if (const u8 flush = rd8(guest + kFlush); flush != h.shadow_flush) {
            h.shadow_flush = flush;
            if (flush == 1) {
                for (u32 ch = 0; ch < h.channels; ++ch) h.ch[ch].fill = 0, h.ch[ch].read = h.ch[ch].write;
                s.audio->mixer.stream_flush(audio::Mixer::samples_at(now), slot_of(cri, h));
            }
        }
        if (const u32 sfreq = rd32(guest + kSfreq)) h.sfreq = sfreq;
        h.volume = static_cast<s32>(rd32(guest + kVolume));
        h.pan[0] = static_cast<s32>(rd32(guest + kPan0));
        h.pan[1] = static_cast<s32>(rd32(guest + kPan1));
        if (const bool play = active && rd8(guest + kPlay) == 1; play != h.playing) {
            h.playing = play;
            h.accumulator = 0;
            s.audio->mixer.stream_play(audio::Mixer::samples_at(now), slot_of(cri, h), h.playing);
        }
        // What the mixer plays this stream with: the rate, the volume (the ADX library's tenths of a decibel, 0
        // loudest) and each channel's pan (-15 left to +15 right).
        if (h.sfreq != 0 && (h.sfreq != h.posted_rate || active != h.posted_channels || h.volume != h.posted_volume ||
                             h.pan[0] != h.posted_pan0 || h.pan[1] != h.posted_pan1)) {
            const float gain = std::pow(10.0f, static_cast<float>(std::min(h.volume, 0)) / 200.0f);
            const float gains[2] = {gain, gain}, pans[2] = {static_cast<float>(h.pan[0]), static_cast<float>(h.pan[1])};
            s.audio->mixer.stream_config(audio::Mixer::samples_at(now), slot_of(cri, h), active, h.sfreq, gains, pans);
            h.posted_rate = h.sfreq;
            h.posted_channels = active;
            h.posted_volume = h.volume;
            h.posted_pan0 = h.pan[0];
            h.posted_pan1 = h.pan[1];
        }
        if (h.playing) s.audio->mixer.stream_queued(slot_of(cri, h), h.ch[0].fill);
    }
}

} // namespace natives

} // namespace p3fes::system
