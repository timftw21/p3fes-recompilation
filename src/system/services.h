#pragma once
// The native services that stand in for the IOP's modules (DESIGN.txt section 3, "SIF", "cdvd", "mc", "pad",
// "sound", "CRI"). Nothing here emulates the IOP: no module is loaded or run, no SIF packet or DMA chain is built or
// parsed. Each service is bound at the library function the game calls (knowledge/platform-bindings.tsv names the
// functions and the natives that stand in for them) and keeps the state the library's meaning needs: an IOP heap
// whose handles only native code resolves, the disc, a file table, the pad ports, the memory cards, the sound
// state. knowledge/iop_services.md records each service's rules, their sources and which are UNVERIFIED.
//
// Only the EE thread updates guest state. The disc reader publishes completions (cdvd.cpp)
// and the movie workers queue decoded pictures and audio for that thread (movie.cpp).

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#include "audio/audio_system.h"
#include "common/file.h"
#include "common/json.h"
#include "install/iso9660.h"
#include "media/movie.h"
#include "mods/mods.h"
#include "system/graphics.h"
#include "system/frame_rate.h"
#include "system/input_script.h"
#include "system/kernel.h"
#include "system/live_pad.h"
#include "system/pacer.h"

namespace p3fes::system {

struct ServiceOptions {
    fs::path iso;            // the verified disc image (read-only)
    const mods::Result* packages = nullptr; // owned by the caller for the lifetime of the run
    fs::path card_directory; // the scratch memory cards' parent folder, made fresh for the run
    // A folder of saves (one folder each, as data/user/memcards/slot1 holds them) copied into the scratch card's slot 1
    // when the run starts (run --card-seed): a run can load a save without touching the original.
    fs::path card_seed;
    bool skip_opening = false; // consumed once, when the title task starts after the memory card check
    // A fixed virtual latency per disc request (headless runs; `run --disc-timing` models the drive later).
    u64 disc_latency_cycles = kEeHz / 1000;
    fs::path knowledge;      // where knowledge/vu_code.tsv is (the microprogram uploads the graphics bindings recognise)
    u64 frame_limit = 0;     // end the run after this many presents (run --frames), 0: none
    u64 tick_limit = 0;      // original game ticks, independent of output rate
    bool trace_calls = false; // count the targets of indirect calls (run --trace-calls)
    cpu::CallTraceHandler call_observer = nullptr;
    cpu::StoreHook store_observer = nullptr;
    u64 audit_from = 0;
    u32 fps_millihz = 0;
    u64 fps_from = 1;
    const std::atomic<u32>* live_fps = nullptr;
    fs::path audio_capture; // write what the mixer produced to this WAV file at the end of the run
                            // (run --audio-capture)
    // The renderer (src/render/): run --headless draws the frames offscreen; the selftests of the services do not.
    bool render = false;
    bool render_warp = false, render_debug = false; // run --warp, run --d3d-debug
    u32 render_scale = 1; // the internal resolution scale (run --scale; play: the enhancement), 1 the reference
    render::Filters render_filters;
    bool render_widescreen = false; // widescreen 16:9 (run --widescreen; play: the enhancement), off the reference
    fs::path screenshot_dir;                        // where run --screenshots writes PNGs of the display buffer
    std::vector<u64> screenshot_frames;              // the presents to write (run --screenshots 1,10,300)
    u64 screenshot_every = 0;                        // and every Nth present (run --screenshot-every N)
    bool screenshot_last = false;                    // and the last one presented, when the run ends
    std::vector<u64> hash_frames;                    // the presents whose image the renderer hashes (the fingerprint)
    bool stop_on_opaque = false;                     // an opaque transfer ends the run (run --stop-on-opaque)
    std::function<void(u32, u32, u32, u32)> transfer_observer; // p3fes-tool only: GraphicsOptions::transfer_observer
    std::function<void(const graphics::DrawList&)> present_observer; // p3fes-tool only: GraphicsOptions::present_observer
    std::string input_script;                        // the text of run --input's file: port 1's scripted buttons

    // ---- play (the p3fes executable; src/play.cpp). Headless runs leave all of this off. ----
    render::FrameSink* render_sink = nullptr; // the presenter: shows each presented frame in the window
    void* render_device = nullptr;            // play, after a restart: the window's ID3D11Device (RendererOptions::device)
    LivePad* live_pad = nullptr;              // port 1 follows the keyboard and gamepad instead of the script
    bool live_audio = false;                  // the audio device pulls the mixer (system/audio_source.h)
    bool persistent_cards = false;            // card_directory holds slot1 and slot2 for good (data/user/memcards)
    bool host_clock = false;                  // memory card entries carry the host's local time
    int clock_offset_minutes = 0;             // ... in this time zone (minutes east of UTC)
};

// A stop for a library function or SIF call nothing is bound to (IopReached), naming the server id and function
// number where they are known. The link register is recorded separately from a known instruction address.
[[noreturn]] void stop_iop(const cpu::Context& c, const char* name, u32 server, u32 function, std::string_view what = {});

// ---- the IOP heap and the IOP address space ----
// The IOP's memory is handles for native code: an allocation returns an address in a 16 MiB space that only native
// services resolve (SIF DMA destinations, the sound and CRI natives), never an EE address.
class IopMemory {
public:
    static constexpr u32 kSize = 16u << 20;
    static constexpr u32 kHeapBase = 0x0010'0000;
    IopMemory();
    void reset();                       // the IOP was rebooted: the heap is empty, the memory is zero
    u32 allocate(u32 size);             // 64-byte aligned; 0 when the space is exhausted
    bool release(u32 address);          // false for an address that is not an allocation
    u32 block_size(u32 address) const;  // 0 for an address that is not an allocation's start
    bool contains(u32 address, u32 size) const { return address < kSize && size <= kSize - address; }
    u8* data(u32 address) { return bytes_.data() + address; }
    u64 allocated_bytes() const { return allocated_; }
    u32 allocations() const { return static_cast<u32>(blocks_.size()); }
    u64 total_allocations = 0, total_frees = 0, peak_bytes = 0;

private:
    std::vector<u8> bytes_;
    std::map<u32, u32> blocks_; // address -> size
    u64 allocated_ = 0;
};

// ---- the disc ----
// One request: the I/O thread reads sectors into `data`; the EE thread collects them at the completion time.
struct DiscRequest {
    u32 lsn = 0, sectors = 0;
    std::vector<u8> data;
    bool done = false, failed = false;
    u32 error = 0; // sceCdGetError code, independent of how many sectors were delivered
};

class DiscReader {
public:
    explicit DiscReader(const fs::path& iso, std::shared_ptr<const FileSource> modded = {});
    ~DiscReader();
    DiscReader(const DiscReader&) = delete;
    DiscReader& operator=(const DiscReader&) = delete;
    const FileSource& file() const { return *file_; }
    u32 sectors() const { return static_cast<u32>(file_->size() / kSectorSize); }
    // Queues a read on the I/O thread (positional, read-only) and returns at once.
    std::shared_ptr<DiscRequest> submit(u32 lsn, u32 sectors);
    // Waits until the I/O thread has finished the request (the EE thread waits when it is not done by the
    // virtual time the completion is due).
    void wait(DiscRequest& request);
    void abandon(const std::shared_ptr<DiscRequest>& request);
    u64 host_waits = 0; // completions the EE thread had to wait for (a host timing, not part of the guest's view)

private:
    void run();
    std::shared_ptr<const FileSource> file_;
    std::mutex mutex_;
    std::condition_variable wake_, finished_;
    std::deque<std::shared_ptr<DiscRequest>> queue_;
    bool stopping_ = false;
    std::thread thread_;
};

// ---- libkernl's SIF layer: IOP boot, module loads, heap, DMA ----
struct ModuleRecord {
    u32 id = 0;
    std::string path, name, args;
    u32 size = 0;
};

struct SifState {
    u32 reboots = 0;
    u32 dma_transfers = 0;
    u64 dma_bytes = 0;
    u32 next_dma_id = 1;
    u32 next_module_id = 1;
    bool heap_initialised = false;
    bool command_layer_up = false, rpc_layer_up = false;
};

// ---- fileio ("cdrom0:" through the disc's directory, "rom0:ROMVER") ----
struct FileEntry {
    bool used = false;
    bool directory = false;
    std::string path;
    std::vector<u8> content; // a whole small file (ROMVER)
    u32 lba = 0, size = 0;   // a disc file
    bool on_disc = false;
    u64 position = 0;
    size_t entry_index = 0; // directory listing position
};

struct FileIoState {
    std::array<FileEntry, 32> files;
    u64 opens = 0, reads = 0, bytes_read = 0, directory_reads = 0;
};

// ---- libcdvd ----
struct CdvdState {
    bool initialised = false;
    u32 media_mode = 0;
    bool busy = false;              // a read has been accepted and its completion is not yet delivered
    u32 error = 0;                  // sceCdGetError's value
    std::shared_ptr<DiscRequest> pending;
    u32 pending_buffer = 0;
    u64 completion_time = 0;
    u64 generation = 0;             // invalidates the completion of a read that sceCdBreak aborted
    u64 inits = 0, reads = 0, sectors_read = 0, searches = 0, breaks = 0, syncs = 0, failed_reads = 0;
    u64 sync_waits = 0;
};

// ---- libpad ----
struct PadSlot {
    bool open = false;
    u32 area = 0;
    u64 opened_at_vblank = 0;
    bool connected = false;      // a DualShock 2 is attached
    u32 id = 0x41;               // 0x41 digital, 0x73 analog
    bool lock = false;
    u8 align[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    bool request_pending = false;
    u64 request_done_at = 0;     // vblank at which the pending request completes
    u32 request_mode = 0;        // for SetMainMode: the id to switch to when it completes
    bool request_is_mode = false;
    u8 actuator[6] = {};
    bool actuator_changed = false;
    u64 reads = 0, rumble_updates = 0;
};

struct PadState {
    bool initialised = false;
    std::array<std::array<PadSlot, 4>, 2> slots;
    InputScript script; // port 1's scripted input (empty: no buttons)
    LivePad* live = nullptr; // play: port 1's keyboard and gamepad (set from ServiceOptions::live_pad)
    u64 scripted_reads = 0;
    u64 mode_requests = 0, align_requests = 0;
};

// ---- libmc2 and the memory cards ----
// libmc2 is a whole memory-card file system on the EE over raw page I/O (libdbc), so it is bound at its public
// functions (the game calls ten). Slot 1 is a formatted, empty 8 MB card in a folder made fresh for the run; slot 2
// holds no card. A card is a folder: "/DIR/FILE" maps to <card folder>/DIR/FILE, and the free space is counted in
// 1,024-byte clusters from what the folder holds.
struct Mc2Socket {
    bool valid = false;
    u32 slot = 0;                // the card slot (0: slot 1)
    bool needs_revalidation = true; // the first GetInfo after CreateSocket (or a card change) answers "media changed"
    bool found_carry_over = false;  // one scan of The Journey's transfer screen
};

struct Mc2Command {
    s32 socket = -1, code = 0;   // 0: nothing outstanding
    u32 a = 0, b = 0, c = 0, d = 0; // pointers and numbers the call was given (buffer, offset, size)
    std::string path;
    u64 issued_at_vblank = 0;
    bool done = false;
    s32 result = 0;
};

struct Mc2State {
    bool initialised = false;
    bool owns_scratch = false;
    std::array<Mc2Socket, 2> sockets;
    Mc2Command command;
    std::array<bool, 2> present = {true, false}, formatted = {true, false};
    std::array<fs::path, 2> folder;
    u64 issued = 0, completed = 0, bytes_read = 0, bytes_written = 0, busy_refusals = 0;
    std::array<u64, 16> by_command{};
};

// ---- libsdr, the sound kit and the SPU2 ----
// The game's sound path is sceSdRemote (one RPC server, three function numbers) with the Standard Kit's packets
// behind eight wrapper functions. The state here is what a synthesizer driven at those calls keeps: the core
// parameters the game sets, the 2 MiB of sound memory the banks are copied into, the kit's banks, tracks, sequence
// data and players with the ids and error codes the kit returns. There is no SPU2: no voice register, no DMA, no IRQ.
// The sound itself is audio/ (the sequencer in sound_kit.cpp, the voices and the mixer): knowledge/audio_rules.md.
struct KitBank {
    u32 flags = 0; // bit 0 HD loaded, bit 1 BD loaded
    u32 hd_address = 0, bd_address = 0, hd_size = 0, bd_size = 0;
};
struct KitTrack {
    u32 flags = 0; // bit 0 sequence player attached, bit 1 hardware-synth entry attached
    u32 bank = 0, kind = 0;
    u32 data = 0; // the sequence data the player plays
};
struct KitSequenceData {
    u32 flags = 0;
    u32 address = 0, size = 0;
};
struct SoundState {
    bool remote_up = false;
    std::map<u32, u32> params;           // sceSdSetParam entry -> value (MMIX, master and effect volumes)
    std::vector<u8> spu2_ram;                           // 2 MiB of encoded bank data
    u32 spdif_mode = 0;
    std::array<u32, 2> effect_enable{}, effect_mode{}, effect_delay{}, effect_feedback{}, mute{};
    std::array<KitBank, 8> banks;
    std::array<KitTrack, 8> tracks;
    std::array<KitSequenceData, 16> sequence_data;
    u32 sequence_handle_counter = 0;
    std::string kit_error;               // the last bank or sequence data the kit could not parse
    u64 remote_calls = 0, kit_calls = 0, voice_trans_calls = 0, voice_trans_bytes = 0, sequences_started = 0,
        sequences_stopped = 0, banks_created = 0, entries_created = 0, players_created = 0;
};

// ---- CRI's PS2RNA (ADX's output layer) ----
// The ADX decoder stays translated and writes 16-bit PCM into one ring buffer (an SJRBF) per channel. PS2RNA moves it
// to the IOP's output rings and the IOP consumes it at the stream's sample rate; the game polls how much is queued.
// The native keeps one ring per voice (8,192 samples) and a consumption counter driven by the virtual clock, updated
// when ExecServer runs (once per frame), so the position the ADXT computes advances at the sample rate exactly.
struct RnaChannel {
    std::vector<s16> ring;       // 8,192 samples
    u32 write = 0, read = 0, fill = 0;
    bool running = false;        // the transfer from the source ring is running (the DTR's run flag)
    u32 pending_free = 0;        // bytes of the source ring the last transfer took, freed at the next tick
    u32 source = 0;              // the source SJRBF (guest address)
};
struct RnaHandle {
    bool used = false;
    u32 guest = 0;
    u32 channels = 0;
    std::array<RnaChannel, 2> ch;
    std::array<s32, 2> voice{-1, -1};
    bool playing = false;
    u32 sfreq = 0;
    s32 volume = 0, pan[2] = {0, 0};
    u8 shadow_flush = 0;
    u64 last_cycle = 0, accumulator = 0;
    u64 consumed = 0, underrun = 0;
    // What the mixer was last told (audio/mixer.h): a change is posted at the next ExecServer.
    u32 posted_rate = 0, posted_channels = 0;
    s32 posted_volume = 1, posted_pan0 = 99, posted_pan1 = 99;
};
struct CriState {
    u32 references = 0;
    u32 voice_count = 0;
    std::array<bool, 32> voice_used{};
    std::array<RnaHandle, 16> handles;
    u64 exec_calls = 0, samples_transferred = 0, samples_consumed = 0, samples_underrun = 0, creates = 0, destroys = 0;
};

// ---- Sofdec's movie player (mwPly) ----
// The game's Sofdec calls (create, start, status, the current frame and its release, destroy) are bound at the player
// API (system/movie.cpp, knowledge/movies.md); media/movie.h decodes with FFmpeg on a worker thread. One player is a
// handle (the work buffer's address, which the game only stores and passes back), a state as the library reports it
// (0 stopped, 1 preparing, 2 playing, 3 play ended, 4 error), and the frame clock: frame k is the current frame from
// play_cycle + k frames of the movie's rate on the virtual clock.
class MovieAudioQueue final : public media::AudioSink {
public:
    void submit(const s16* interleaved, u32 frames, u32 rate, u32 channels, double time) override;
    void drain(audio::Mixer& mixer, u32 slot, u64 at, double from, double until, u64 limit = UINT64_MAX);
    u64 queued = 0; // source sample reached, including the part omitted on a late start
    bool empty() {
        std::lock_guard lock(mutex_);
        return blocks_.empty();
    }
private:
    struct Block {
        double time;
        u32 rate, channels;
        u32 frames;
        std::array<s16, 2 * media::AdxDecoder::kFrames> samples;
    };
    std::mutex mutex_;
    std::deque<Block> blocks_;
};

struct MovieStream {
    std::unique_ptr<MovieAudioQueue> audio; // must outlive its worker
    std::unique_ptr<media::MovieDecoder> decoder;
};

struct MoviePlayer {
    bool used = false;
    u32 handle = 0;
    u32 work = 0, work_size = 0, max_width = 0, max_height = 0;
    u32 state = 0;
    u32 frame_sync = 0;
    bool loop = false;
    std::string path;
    u32 audio_slot = 0;
    MovieStream current, next;
    bool audio_ended = false; // the mixer was told the movie's audio is all queued (Mixer::end_pcm)
    bool delayed = false;
    u64 origin = 0;       // first iteration, kept for rounding only once across repeats
    u64 play_cycle = 0;   // the virtual time of frame 0 (the start of the movie)
    u64 next_cycle = 0;   // start of a prepared repeat, still cancellable up to that sample
    s64 clock_index = -1; // last frame reached by a status or picture request
    s64 last_index = -1;  // the last frame handed to the game
    u32 slot = 0;         // which of the two frame buffers in the work area the next frame goes to
    bool holding = false; // between GetCurFrm and RelCurFrm
    bool misfit_reported = false; // a picture larger than the work area was reported once for this movie
    u64 frames_delivered = 0, frames_skipped = 0;
    u64 previous_frames = 0, previous_samples = 0;
    size_t record = SIZE_MAX; // index of this movie in MovieState::played
};
struct MovieRecord {
    std::string path;
    std::string requested; // the full path the game's start wrapper 0x001023f0 was given (directory included)
    u32 width = 0, height = 0, fps_num = 0, fps_den = 0, audio_streams = 0;
    u64 frames_delivered = 0, frames_skipped = 0, frames_total = 0, audio_samples = 0;
    u64 started_cycle = 0;
    u64 first_picture_cycle = 0, last_picture_cycle = 0, first_audio_sample = 0;
    u64 ended_cycle = 0, loop_disabled_cycle = 0, loops = 0;
    u32 destroy_caller = 0;
    bool looping = false, decoded_to_end = false;
    std::string ended_by;
    std::string error;
};
struct MovieState {
    std::vector<std::unique_ptr<IsoVolume>> volumes; // indexed before the guest starts
    std::array<MoviePlayer, 4> players; // decoders join before their volumes are destroyed
    std::vector<MovieStream> retired; // cancelled workers release their resources off the playback path
    std::string requested_path; // the last path given to the game's movie start wrapper 0x001023f0 (M-PATH)
    u64 creates = 0, destroys = 0, starts = 0, get_frames = 0, frames_given = 0, frames_too_large = 0;
    std::vector<MovieRecord> played; // one per started movie
};

// ---- the services as a whole ----
class Services {
public:
    Services(Kernel& kernel, const ServiceOptions& options);
    ~Services();
    Services(const Services&) = delete;
    Services& operator=(const Services&) = delete;

    Kernel& kernel;
    ServiceOptions options;
    IopMemory iop;
    std::unique_ptr<DiscReader> disc;
    std::unique_ptr<IsoVolume> root; // the disc's root volume (CVM archives are the game's own business)
    std::vector<ModuleRecord> modules;
    SifState sif;
    FileIoState fileio;
    CdvdState cdvd;
    PadState pad;
    Mc2State mc2;
    SoundState sound;
    CriState cri;
    MovieState movie;
    GraphicsState graphics;
    FrameRate frame_rate;
    std::unique_ptr<audio::AudioSystem> audio; // the mixer and the sound kit's sequencer (audio/audio_system.h)

    // Which IOP modules are accepted: a module only loads when every service of it the game uses is bound.
    static u32 bound_service_mask();

    // What a thread waits for in a native sync: signalled when the cdvd completion is delivered.
    static constexpr u32 kCdvdEvent = 1;
    void signal_event(u32 id);

    // Connect the device when real-time pacing begins, including after a fast restart.
    void start_live_audio();
    void advance_audio(); // prime due movie streams before publishing or rendering the interval

    // The end of the run: brings the audio to the final virtual time and writes the capture if one was asked for.
    void finish();

    // Delivery follows the guest clock offline. Background work completed before cancellation can vary.
    void write_report(JsonWriter& out) const;

    // Reads the file at `lba` for `size` bytes straight from the disc image (the services' own use: ISO lookups
    // happen on the EE thread through the same positional reader the I/O thread uses).
    void read_disc(u32 lba, u64 offset, std::span<u8> out) const;
};

void open_movie_volumes(Services& s);
void write_movie_report(JsonWriter& out, const MovieState& movie); // system/movie.cpp

Services* running_services();
Services& services(); // stops the run when no services are attached

// The scratch memory cards (mc2.cpp): slot 1 an empty formatted card in a new folder, slot 2 no card; removed at the
// end of the run. The folder is per process, so runs in parallel do not share a card.
void mc2_open_cards(Services& services);
void mc2_close_cards(Services& services);
fs::path scratch_card_directory(const fs::path& local);

// The natives of each service (natives.h lists them; each file defines its own).
void cdvd_abort(Services& services);
void cdvd_complete(u64 generation, u64 unused); // the virtual-time completion event (cdvd.cpp)

} // namespace p3fes::system
