// libsdr and the Standard Kit as natives (DESIGN.txt sections 3 and 5; knowledge/iop_services.md S-SOUND rules). The
// game's whole sound path is the sceSdRemote RPC (server 0x80000701) with three function numbers: SetParam (0x8010),
// the callback init (0xe620) and the kit channel (0x90f0), behind which SKSOUND, SKHSYNTH and SKSESQ answer 0x40-byte
// packets. The natives stand at the library's functions: sceSdRemoteInit, sceSdRemote, sceSdRemoteCallbackInit and
// the eight kit wrappers, so no packet is built or decoded. The state is a native synthesizer's: core parameters, sound
// memory, banks, tracks, sequence data and players with the ids and error codes the kit returns. The banks and
// sequences are parsed by audio/sound_kit.cpp, the sequencer runs on the virtual clock and the mixer
// (audio/mixer.cpp) renders the voices: the status the game queries is the sequencer's real state.

#include <algorithm>
#include <cstring>

#include "system/guest_memory.h"
#include "system/natives.h"
#include "system/services.h"

namespace p3fes::system {

namespace natives {

using cpu::Context;

namespace {

// The kit's error codes (knowledge/iop_services.md S-KIT-ERRORS; read from the IOP modules' code, not from a console).
constexpr s32 kNoSlot = -101, kBadParameter = -102, kNotLoaded = -201, kInUse = -202, kNotSelected = -302,
              kNotPlaying = -304, kBadCommand = -310, kNoSequences = -402;
constexpr u32 kTrackStarted = 0x80000; // KitTrack::flags, as SKSESQ keeps it: a sequence has been started
constexpr u32 kSpu2Size = 2u << 20;

// The IOP's own name for a missing argument: -1 means "allocate".
bool allocate_request(u32 id) { return id == UINT32_MAX; }

SoundState& sound() { return services().sound; }

audio::AudioSystem& audio() { return *services().audio; }
u64 now_samples() { return audio::Mixer::samples_at(services().kernel.now()); }
// The sequencer and the mixer follow the virtual clock to the time of a kit call.
void tick() { audio().advance(services().kernel.now()); }

s16 parameter(const SoundState& s, u32 entry) {
    const auto it = s.params.find(entry);
    return it == s.params.end() ? 0 : static_cast<s16>(it->second);
}

void refresh_master(const SoundState& s, u32 core) {
    // A fixed master gain is a signed 15-bit value.
    const auto gain = [&](u32 entry) { return static_cast<s16>(parameter(s, entry | core) * 2) >> 1; };
    audio().mixer.master(now_samples(), core, {gain(0x980), gain(0xA80)});
}

void refresh_effect(const SoundState& s, bool clear = false) {
    for (u32 core = 0; core < 2; ++core) {
        const audio::Stereo depth{parameter(s, 0xB80 | core), parameter(s, 0xC80 | core)};
        audio().mixer.reverb(now_samples(), core, (s.effect_mode[core] & 0xFF) == 5,
                             s.effect_enable[core] != 0, depth, clear);
    }
}

std::span<const u8> iop_bytes(u32 address, u32 size) {
    Services& sv = services();
    if (!sv.iop.contains(address, size)) return {};
    return {sv.iop.data(address), size};
}

template <class Array> s32 first_free(const Array& entries, u32 mask, u32 want) {
    for (size_t i = 0; i < entries.size(); ++i)
        if ((entries[i].flags & mask) == want) return static_cast<s32>(i);
    return -1;
}

} // namespace

// sceSdRemoteInit() (0x00512868): binds the sceSdRemote server and waits for it; here the server is native.
void sdr_remote_init(Context& c) {
    sound().remote_up = true;
    set_result(c, 0);
}

// sceSdRemote(flag, command, ...) (0x005129c0). The game issues SetParam (0x8010: entry, value) and the callback
// init (0xe620) here; the kit channel (0x90f0) is bound at its wrappers. Any other command is not bound and stops.
void sdr_remote(Context& c) {
    SoundState& s = sound();
    const u32 command = arg32(c, 1);
    ++s.remote_calls;
    switch (command) {
    case 0x8010: // sceSdSetParam(entry, value)
        s.params[arg32(c, 2)] = arg32(c, 3);
        switch (arg32(c, 2) & ~1u) {
        case 0x980:
        case 0xA80: refresh_master(s, arg32(c, 2) & 1); break;
        case 0xB80:
        case 0xC80: refresh_effect(s); break;
        }
        return set_result(c, 0);
    case 0xE620: // the IOP creates its callback thread: nothing here
        return set_result(c, 0);
    default:
        stop_iop(c, "sceSdRemote", 0x8000'0701u, command, std::format("command 0x{:x}: not bound", command));
    }
}

// sceSdRemoteCallbackInit(priority) (0x00512d48): the game never installs an interrupt handler, so the IOP never calls
// the EE back; the library's handler table is cleared and a thread id is reported.
void sdr_remote_callback_init(Context& c) {
    for (const u32 word : {0x0078'27A0u, 0x0078'27A4u, 0x0078'27A8u, 0x0078'27ACu, 0x0078'27B0u, 0x0078'27B4u,
                           0x0078'27B8u, 0x0078'27BCu, 0x0078'27C0u})
        wr32(word, 0);
    wr32(0x0078'27C4, 1);
    set_result(c, 1);
}

// W1 (0x0051db00) SKSOUND "set" (p0 unused, p1 = the operation, p2.. its values): master volume of core 1, mute,
// effect enable, effect mode and volume, SPDIF mode.
void sk_set(Context& c) {
    SoundState& s = sound();
    ++s.kit_calls;
    const u32 op = arg32(c, 1), p2 = arg32(c, 2), p3 = arg32(c, 3), p4 = arg32(c, 4);
    switch (op) {
    case 0x80: // master volume of core 1: 7-bit left and right to 15 bits
        s.params[0x981] = (p2 * 129) & 0x7FFF;
        s.params[0xA81] = (p3 * 129) & 0x7FFF;
        refresh_master(s, 1);
        break;
    case 0x81:
        s.mute = {p2 & 0xFFFF, p2 & 0xFFFF};
        audio().mixer.mute(now_samples(), !(p2 & 1));
        break;
    case 0x82:
        s.effect_enable = {p2 & 0xFFFF, p2 & 0xFFFF};
        refresh_effect(s);
        break;
    case 0x83: // effect mode on both cores
        if ((p2 & ~0x100u) != 0 && (p2 & ~0x100u) != 5)
            stop_iop(c, "SKSOUND effect", 0x8000'0701u, 0x90F0, std::format("effect mode 0x{:x} is unbound", p2));
        s.effect_mode = {p2, p2};
        s.effect_delay = {p3, p3};
        s.effect_feedback = {p4, p4};
        refresh_effect(s, (p2 & 0x100) != 0);
        break;
    case 0x84: { // effect volume: 7-bit to 15 bits
        const u32 left = static_cast<u32>(static_cast<u64>(p2) * 32767 / 127), right = static_cast<u32>(static_cast<u64>(p3) * 32767 / 127);
        s.params[0xB80] = s.params[0xB81] = left;
        s.params[0xC80] = s.params[0xC81] = right;
        refresh_effect(s);
        break;
    }
    case 0x8F: s.spdif_mode = p2 & 0xFFFF; break;
    default: stop_iop(c, "SKSOUND set", 0x8000'0701u, 0x90F0, std::format("operation 0x{:x}: not bound", op));
    }
    set_result(c, 0);
}

// W2 (0x0051dbc0) VoiceTrans: copies `size` bytes from the IOP address space to sound memory (a blocking transfer).
void sk_voice_trans(Context& c) {
    SoundState& s = sound();
    Services& services_ = services();
    ++s.kit_calls;
    const u32 iop = arg32(c, 1), spu2 = arg32(c, 2), size = arg32(c, 3);
    if (!services_.iop.contains(iop, size) || spu2 > kSpu2Size || size > kSpu2Size - spu2)
        stop_iop(c, "SKSOUND voice transfer", 0x8000'0701u, 0x90F0,
                 std::format("IOP 0x{:x} to sound memory 0x{:x}, {} bytes: out of range", iop, spu2, size));
    tick(); // render the preceding interval before replacing any samples
    audio().mixer.upload_sound(now_samples(), spu2, {services_.iop.data(iop), size});
    ++s.voice_trans_calls;
    s.voice_trans_bytes += size;
    set_result(c, static_cast<s32>(size));
}

// W3 (0x0051dc70) SKHSYNTH create(type, id, p2..p5): banks (HD, BD or both) and entries that instantiate a bank.
// The HD is in IOP memory (p2, p3); the BD is already in sound memory (at p2 for a BD alone, at p4 with the HD).
void hsyn_create(Context& c) {
    SoundState& s = sound();
    ++s.kit_calls;
    const u32 type = arg32(c, 0), id = arg32(c, 1), p2 = arg32(c, 2), p3 = arg32(c, 3), p4 = arg32(c, 4), p5 = arg32(c, 5);
    if (type >= 1 && type <= 3) {
        s32 index = allocate_request(id) ? first_free(s.banks, 3, 0) : static_cast<s32>(id);
        if (index < 0 || index >= static_cast<s32>(s.banks.size())) return set_result(c, kNoSlot);
        KitBank& bank = s.banks[static_cast<size_t>(index)];
        if (bank.flags & type) tick();
        audio::SoundKit& kit = audio().kit;
        if (type & 2) {
            const u32 address = type == 2 ? p2 : p4, size = type == 2 ? p3 : p5;
            if (address % audio::kVagBlockBytes || address > kSpu2Size || size > kSpu2Size - address)
                return set_result(c, kBadParameter);
        }
        if (type & 1) {
            std::string error;
            if (!kit.bank_hd(static_cast<u32>(index), iop_bytes(p2, p3), error)) {
                s.kit_error = "bank HD: " + error;
                return set_result(c, kBadParameter);
            }
            bank.hd_address = p2, bank.hd_size = p3;
            bank.flags |= 1;
        }
        if (type == 2) {
            bank.bd_address = p2, bank.bd_size = p3;
            bank.flags |= 2;
            kit.bank_bd(static_cast<u32>(index), p2, p3);
        } else if (type == 3) {
            bank.bd_address = p4, bank.bd_size = p5;
            bank.flags |= 2;
            kit.bank_bd(static_cast<u32>(index), p4, p5);
        }
        ++s.banks_created;
        return set_result(c, type == 2 ? 0 : index);
    }
    if (type == 5) { // an entry that plays a bank
        s32 track = allocate_request(id) ? first_free(s.tracks, 3, 0) : static_cast<s32>(id);
        if (track < 0 || track >= static_cast<s32>(s.tracks.size())) return set_result(c, kNoSlot);
        if (p2 >= s.banks.size()) return set_result(c, kNoSlot);
        if ((s.banks[p2].flags & 3) != 3) return set_result(c, kNotLoaded);
        if (p3 > 15) return set_result(c, kBadParameter);
        KitTrack& t = s.tracks[static_cast<size_t>(track)];
        t.flags |= 2;
        t.bank = p2;
        ++s.entries_created;
        return set_result(c, track);
    }
    set_result(c, kBadCommand);
}

// W4 (0x0051dd48) SKHSYNTH delete(type, id).
void hsyn_delete(Context& c) {
    SoundState& s = sound();
    ++s.kit_calls;
    const u32 type = arg32(c, 0), id = arg32(c, 1);
    if (type == 5) {
        if (id >= s.tracks.size()) return set_result(c, kNoSlot);
        if (!(s.tracks[id].flags & 2)) return set_result(c, kNotLoaded);
        tick();
        audio().kit.detach(id);
        s.tracks[id].flags &= ~2u;
        return set_result(c, 0);
    }
    if (type >= 1 && type <= 3) {
        if (id >= s.banks.size()) return set_result(c, kNoSlot);
        KitBank& bank = s.banks[id];
        tick();
        if (type & 1) bank.hd_address = bank.hd_size = 0;
        if (type & 2) bank.bd_address = bank.bd_size = 0;
        bank.flags &= ~type;
        audio().kit.bank_deleted(id, type);
        return set_result(c, 0);
    }
    set_result(c, kBadCommand);
}

// W5 (0x0051ddf0) SKSESQ create(type, id, p2, p3): sequence data (type 0) or a player on a track (type 5).
void sesq_create(Context& c) {
    SoundState& s = sound();
    ++s.kit_calls;
    const u32 type = arg32(c, 0), id = arg32(c, 1), p2 = arg32(c, 2), p3 = arg32(c, 3);
    if (type == 0) {
        s32 index = allocate_request(id) ? first_free(s.sequence_data, 1, 0) : static_cast<s32>(id);
        if (index < 0 || index >= static_cast<s32>(s.sequence_data.size())) return set_result(c, kNoSlot);
        if (s.sequence_data[static_cast<size_t>(index)].flags) tick();
        std::string error;
        if (!audio().kit.data_created(static_cast<u32>(index), iop_bytes(p2, p3), error)) {
            s.kit_error = "sequence data: " + error;
            return set_result(c, kBadParameter);
        }
        s.sequence_data[static_cast<size_t>(index)] = KitSequenceData{1, p2, p3};
        return set_result(c, index);
    }
    if (type == 5) {
        s32 track = allocate_request(id) ? first_free(s.tracks, 3, 0) : static_cast<s32>(id);
        if (track < 0 || track >= static_cast<s32>(s.tracks.size())) return set_result(c, kNoSlot);
        KitTrack& t = s.tracks[static_cast<size_t>(track)];
        if (t.flags & 1) return set_result(c, kInUse);
        if (p2 >= s.sequence_data.size()) return set_result(c, kNoSlot);
        if (!(s.sequence_data[p2].flags & 1)) return set_result(c, kNotLoaded);
        if (audio().kit.data(p2)->se_sets.empty()) return set_result(c, kNoSequences); // MIDI data is SKMIDI's
        t.flags |= 1;
        t.kind = 10;
        t.data = p2;
        ++s.players_created;
        return set_result(c, track);
    }
    set_result(c, kBadCommand);
}

// W6 (0x0051deb0) SKSESQ delete(type, id).
void sesq_delete(Context& c) {
    SoundState& s = sound();
    ++s.kit_calls;
    const u32 type = arg32(c, 0), id = arg32(c, 1);
    if (type == 0) {
        if (id >= s.sequence_data.size()) return set_result(c, kNoSlot);
        tick();
        s.sequence_data[id] = KitSequenceData{};
        audio().kit.data_deleted(id);
        return set_result(c, 0);
    }
    if (type == 5) {
        if (id >= s.tracks.size()) return set_result(c, kNoSlot);
        if (!(s.tracks[id].flags & 1)) return set_result(c, kNotLoaded);
        tick();
        audio().kit.detach(id);
        s.tracks[id].flags &= ~(kTrackStarted | 1);
        return set_result(c, 0);
    }
    set_result(c, kBadCommand);
}

// W7 (0x0051df58) SKSESQ control: 0 starts with automatic release, 7 retains the handle and 2 stops it.
void sesq_ctl(Context& c) {
    SoundState& s = sound();
    ++s.kit_calls;
    const u32 player = arg32(c, 0), op = arg32(c, 1), kind = arg32(c, 2);
    if (kind != 10) return set_result(c, 0);
    if (player >= s.tracks.size()) return set_result(c, kNoSlot);
    KitTrack& track = s.tracks[player];
    if ((track.flags & 3) != 3) return set_result(c, kNotLoaded);
    tick();
    if (op == 0 || op == 7) {
        if ((s.banks[track.bank].flags & 3) != 3 || !(s.sequence_data[track.data].flags & 1))
            return set_result(c, kNotLoaded);
        // The next handle of the player no sequence plays under; the counter moves on even when the start fails.
        audio::SoundKit& kit = audio().kit;
        const s32 handle = kit.free_handle(player, s.sequence_handle_counter);
        if (handle < 0) return set_result(c, kBadParameter);
        s.sequence_handle_counter = static_cast<u32>(handle) + 1;
        if (!kit.start(static_cast<u32>(handle), player, track.bank, track.data, arg32(c, 3) & 0xFF, arg32(c, 4) & 0xFF,
                       now_samples(), op == 7))
            return set_result(c, kBadParameter);
        track.flags |= kTrackStarted;
        ++s.sequences_started;
        return set_result(c, handle);
    }
    if (op == 2) {
        if (!(track.flags & kTrackStarted)) return set_result(c, kBadParameter);
        const s32 status = audio().kit.status(arg32(c, 3), player);
        if (!audio().kit.stop(arg32(c, 3), player, now_samples())) return set_result(c, kNotPlaying);
        ++s.sequences_stopped;
        return set_result(c, status & 0x100 ? kNotSelected : 0);
    }
    set_result(c, kBadCommand);
}

// W8 (0x0051e028) clears a packet and copies only player, selector and kind. SKSESQ therefore queries
// handle zero even if the caller supplied another argument. It translates MODSESQ's negative result to -299.
void sesq_query(Context& c) {
    SoundState& s = sound();
    ++s.kit_calls;
    const u32 player = arg32(c, 0), selector = arg32(c, 1), kind = arg32(c, 2);
    if (kind != 10) return set_result(c, 0);
    tick();
    if (selector != 0 && selector != 1 && selector != 3) return set_result(c, kBadCommand);
    if (player >= s.tracks.size() || !(s.tracks[player].flags & 1)) return set_result(c, kNoSlot);
    const s32 status = audio().kit.status(0, player);
    if (status < 0) return set_result(c, -299);
    set_result(c, selector == 0 ? (status >> 1) & 1 : selector == 1 ? (status >> 2) & 1 : status);
}

} // namespace natives

} // namespace p3fes::system
