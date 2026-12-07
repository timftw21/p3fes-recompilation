// The game's Sofdec player (CRI's mwPly layer over its SFD library) bound at the API the game calls (DESIGN.txt section 3,
// "CRI"). CRI's MPV and M2V decoders, which drive the IPU, are never reached: the player's create, start, status, current
// frame and destroy are natives, media/movie.h decodes the SFD file from the disc image with FFmpeg on a worker thread, and
// each decoded picture reaches the game in the buffer and pixel format it asked for (RGBA8 in the work area it gave the
// player). Frames follow the movie's frame rate on the virtual clock. The game's own movie draw (its upload of the frame to
// a RenderWare raster and its Im2D quad) then shows them through the renderer. knowledge/movies.md has the rules.

#include <algorithm>
#include <cctype>
#include <cstring>
#include <cmath>
#include <deque>
#include <mutex>
#include <vector>

#include "system/guest_memory.h"
#include "system/natives.h"
#include "system/services.h"

namespace p3fes::system {

void MovieAudioQueue::submit(const s16* pcm, u32 frames, u32 rate, u32 channels, double time) {
    Block block{time, rate, channels, {pcm, pcm + size_t{frames} * channels}};
    std::lock_guard lock(mutex_);
    blocks_.push_back(std::move(block));
}

void MovieAudioQueue::drain(audio::Mixer& mixer, u32 slot, double from, double until) {
    for (;;) {
        Block block;
        {
            std::lock_guard lock(mutex_);
            if (blocks_.empty() || blocks_.front().time >= until) return;
            block = std::move(blocks_.front());
            blocks_.pop_front();
        }
        const u32 frames = static_cast<u32>(block.samples.size() / block.channels);
        const double late = std::clamp((from - block.time) * block.rate, 0.0, static_cast<double>(frames));
        const u32 skip = static_cast<u32>(std::llround(late));
        if (skip < frames)
            mixer.queue_pcm(slot, block.channels, block.rate, block.samples.data() + size_t{skip} * block.channels,
                            frames - skip);
    }
}

namespace {
void record_progress(MovieRecord& r, const MoviePlayer& p) {
    r.frames_delivered = p.frames_delivered;
    r.frames_skipped = p.frames_skipped;
    if (p.decoder) {
        r.frames_total = p.previous_frames + p.decoder->frames_decoded();
        r.audio_samples = p.previous_samples + p.decoder->audio_samples();
    }
}
} // namespace

namespace natives {

using cpu::Context;

namespace {

// MWE_PLY_STAT as the game reads it (0x0010a860 stops at 3 and 4): knowledge/movies.md M-STATUS.
enum State : u32 { kStopped = 0, kPreparing = 1, kPlaying = 2, kPlayEnd = 3, kError = 4 };

// The player waits this long between the start call and the first frame (UNVERIFIED, own choice: the library fills its
// buffers from the disc first).
constexpr u64 kPrepareCycles = kEeHz / 10;

MovieState& movies() { return services().movie; }

// The movies' audio (DESIGN.txt section 5). The decoder hands each block of samples to this queue on its own thread; the
// EE thread moves the blocks the video has reached into the mixer's movie slot (mwPlyGetCurFrm), so the samples reach
// the mixer at the same virtual times in every run and start with the movie's first picture.
// How far ahead of the picture just given the audio is moved into the mixer (seconds): the mixer's stream ring holds
// more than a second, so this only keeps it from running dry between two frames.
constexpr double kAudioLead = 0.25;

// Ends the movie slot's stream and forgets what the decoder queued (the decoder is gone or about to be replaced).
void stop_audio(Services& s, MoviePlayer& p) {
    p.decoder.reset();
    p.audio.reset();
    if (s.audio) s.audio->mixer.close_pcm(p.audio_slot);
}

MoviePlayer* player_of(u32 handle) {
    for (MoviePlayer& p : movies().players)
        if (p.used && p.handle == handle) return &p;
    return nullptr;
}

// The CVM archives' volumes: DATA.CVM, BTL.CVM and BGM.CVM, as CRI's ROFS sees them (a CVMH header, a ZONE chunk, the ISO
// volume at 0x1800).
void open_volumes(Services& s) {
    MovieState& m = s.movie;
    if (m.volumes_open || !s.root) return;
    m.volumes_open = true;
    for (const char* name : {"DATA.CVM", "BTL.CVM", "BGM.CVM"}) {
        const IsoEntry* entry = s.root->find(name);
        if (!entry || entry->size <= 0x1800) continue;
        m.volumes.push_back(std::make_unique<IsoVolume>(s.disc->file(), s.root->file_offset(*entry) + 0x1800,
                                                        entry->size - 0x1800, name));
    }
}

// The game's path ("SFD\GAME_START.SFD" style, perhaps with a device prefix and a version suffix) as a volume's path.
std::string normalise(std::string path) {
    if (const size_t colon = path.find(':'); colon != std::string::npos) path.erase(0, colon + 1);
    if (const size_t semi = path.find(';'); semi != std::string::npos) path.erase(semi);
    std::ranges::replace(path, '\\', '/');
    while (!path.empty() && path.front() == '/') path.erase(0, 1);
    return path;
}

struct Found {
    const IsoVolume* volume = nullptr;
    const IsoEntry* entry = nullptr;
};

std::string upper_base(const std::string& path) {
    const size_t slash = path.find_last_of("/\\:");
    std::string base = path.substr(slash == std::string::npos ? 0 : slash + 1);
    if (const size_t semi = base.find(';'); semi != std::string::npos) base.erase(semi);
    for (char& ch : base) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    return base;
}

Found find_file(Services& s, const std::string& raw) {
    open_volumes(s);
    // The directory comes from the path the game's start wrapper was given (M-PATH): the wrapper splits it, makes the
    // directory CRI's current one (0x00101520) and starts the player with the name alone. Two movies share a name
    // (SFD/P3CT003.SFD, 640 x 368, and SOUND/P3CT003.SFD, 512 x 448), so the name alone is not enough.
    if (const std::string& full = s.movie.requested_path; !full.empty() && upper_base(full) == upper_base(raw)) {
        const std::string path = normalise(full);
        for (const auto& v : s.movie.volumes)
            if (const IsoEntry* e = v->find(path)) return {v.get(), e};
    }
    const std::string path = normalise(raw);
    for (const auto& v : s.movie.volumes)
        if (const IsoEntry* e = v->find(path)) return {v.get(), e};
    // The game names its movies on a device ("VOL:P3CTOP.SFD") whose default directory CRI keeps: the file of that name.
    const size_t slash = path.find_last_of('/');
    std::string base = path.substr(slash == std::string::npos ? 0 : slash + 1);
    for (char& ch : base) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    for (const auto& v : s.movie.volumes)
        for (const IsoEntry& e : v->files()) {
            std::string name = e.path.substr(e.path.find_last_of('/') == std::string::npos ? 0 : e.path.find_last_of('/') + 1);
            for (char& ch : name) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
            if (name == base) return {v.get(), &e};
        }
    return {};
}

u64 cycles_per_frame_num(const media::MovieInfo& i) { return kEeHz * i.fps_den; } // divided by fps_num

// The movie's frame at virtual time `now`: floor((now - start) * fps / EE clock).
s64 index_at(const MoviePlayer& p, u64 now) {
    if (now < p.play_cycle || !p.decoder) return -1;
    const media::MovieInfo& i = p.decoder->info();
    return static_cast<s64>((now - p.play_cycle) * i.fps_num / cycles_per_frame_num(i));
}

// Opens the decoder for the player's path. False with the reason recorded in the movie's record.
bool open_decoder(Services& s, MoviePlayer& p, MovieRecord& record) {
    const Found f = find_file(s, p.path);
    if (!f.entry) {
        record.error = "the file is not in any CVM archive";
        return false;
    }
    const IsoVolume* volume = f.volume;
    const IsoEntry entry = *f.entry;
    media::ReadAt read = [volume, entry](u64 offset, u8* out, size_t size) -> size_t {
        if (offset >= entry.size) return 0;
        const size_t n = static_cast<size_t>(std::min<u64>(size, entry.size - offset));
        volume->read(entry, offset, std::span<u8>(out, n));
        return n;
    };
    p.audio = std::make_unique<MovieAudioQueue>();
    auto decoder = std::make_unique<media::MovieDecoder>(std::move(read), entry.size, 0, 12, p.audio.get());
    if (std::string why; !decoder->open(why)) {
        record.error = why;
        return false;
    }
    p.decoder = std::move(decoder);
    const media::MovieInfo& info = p.decoder->info();
    record.width = info.width, record.height = info.height, record.fps_num = info.fps_num, record.fps_den = info.fps_den;
    record.audio_streams = info.audio_streams;
    return true;
}

void finish_record(MoviePlayer& p) {
    MovieState& m = movies();
    if (p.record >= m.played.size()) return;
    record_progress(m.played[p.record], p);
}

// The state the library would report at `now`: the preparation ends, and the movie ends when its last frame's time has
// passed (a looping movie starts again).
void update(Services& s, MoviePlayer& p) {
    const u64 now = s.kernel.now();
    if (p.state == kPreparing && p.decoder && now >= p.play_cycle) p.state = kPlaying;
    if (p.state != kPlaying || !p.decoder) return;
    if (!p.decoder->finished()) return;
    if (const auto error = p.decoder->error(); !error.empty()) {
        movies().played[p.record].error = error;
        finish_record(p);
        stop_audio(s, p);
        p.state = kError;
        return;
    }
    const s64 index = index_at(p, now);
    if (index < static_cast<s64>(p.decoder->frames_total())) return;
    if (p.loop) {
        const media::MovieInfo info = p.decoder->info();
        const u64 length = p.decoder->frames_total() * cycles_per_frame_num(info) / info.fps_num;
        finish_record(p);
        MovieRecord record = movies().played[p.record];
        p.previous_frames = record.frames_total;
        p.previous_samples = record.audio_samples;
        p.decoder.reset();
        if (s.audio) p.audio->drain(s.audio->mixer, p.audio_slot, static_cast<double>(now - p.play_cycle) / kEeHz,
                                    std::numeric_limits<double>::infinity());
        if (!open_decoder(s, p, record)) {
            p.state = kError;
            movies().played[p.record].error = record.error;
            return;
        }
        p.play_cycle += length;
        p.last_index = -1;
        return;
    }
    if (s.audio) p.audio->drain(s.audio->mixer, p.audio_slot, static_cast<double>(now - p.play_cycle) / kEeHz,
                                    std::numeric_limits<double>::infinity());
    finish_record(p);
    p.state = kPlayEnd;
}

} // namespace

// mwPlyCreate-through-Sofdec (0x0057d5d8, called by the game's player at 0x0010ac54): (cprm) -> the player's handle, or 0.
// cprm is the game's MWS_PLY_CPRM_SFD, 0x30 bytes: [0] 1, [4] the maximum bit rate, [8] and [0xc] the maximum width and
// height, [0x18] the work area the game allocated, [0x1c] its size (mwPlyCalcWorkCprmSfd, which stays translated, sized
// it). The original builds the SFD library's handle, its stream, the MPV decoder and the IPU around it. The native keeps
// the work area for the frame buffers: two pictures of the maximum size, in RGBA8.
void mwply_create(Context& c) {
    Services& s = services();
    const u32 cprm = arg32(c, 0);
    if (!cprm) return set_result(c, 0);
    const u32 work = rd32(cprm + 0x18), work_size = rd32(cprm + 0x1C), w = rd32(cprm + 8), h = rd32(cprm + 0xC);
    MoviePlayer* slot = nullptr;
    for (MoviePlayer& p : s.movie.players)
        if (!p.used) {
            slot = &p;
            break;
        }
    if (u64{w} * h > work_size / 8 || u64{work} + work_size > (u64{1} << 32)) return set_result(c, 0);
    const u64 frame_bytes = (u64{w} * h * 4 + 255) & ~u64{255};
    if (!slot || !work || w == 0 || h == 0 || 2 * frame_bytes > work_size) {
        std::fputs(std::format("mwPlyCreate: no player (work 0x{:08x}, {} bytes, maximum {} x {}, 2 frames need {})\n", work,
                               work_size, w, h, 2 * frame_bytes)
                       .c_str(),
                   stderr);
        return set_result(c, 0);
    }
    *slot = MoviePlayer{};
    slot->used = true;
    slot->audio_slot = audio::kMovieSlot + static_cast<u32>(slot - s.movie.players.data());
    slot->handle = work;
    slot->work = work, slot->work_size = work_size, slot->max_width = w, slot->max_height = h;
    slot->state = kStopped;
    ++s.movie.creates;
    set_result(c, static_cast<s32>(work));
}

// mwPlyDestroy (0x0057db58): (ply). Stops the movie and releases the player.
void mwply_destroy(Context& c) {
    MoviePlayer* p = player_of(arg32(c, 0));
    if (!p) return;
    finish_record(*p);
    stop_audio(services(), *p);
    *p = MoviePlayer{};
    ++movies().destroys;
}

namespace {
void start_movie(Context& c, bool loop) {
    Services& s = services();
    MoviePlayer* p = player_of(arg32(c, 0));
    if (!p) return;
    p->path = guest_string(arg32(c, 1));
    p->loop = loop;
    finish_record(*p);
    stop_audio(s, *p);
    p->previous_frames = p->previous_samples = p->frames_delivered = p->frames_skipped = 0;
    MovieRecord record;
    record.path = p->path;
    if (upper_base(s.movie.requested_path) == upper_base(p->path)) record.requested = s.movie.requested_path;
    record.started_cycle = s.kernel.now();
    ++s.movie.starts;
    if (!open_decoder(s, *p, record)) {
        p->state = kError;
        std::fputs(std::format("mwPlyStartFname: {}: {}\n", p->path, record.error).c_str(), stderr);
    } else {
        p->state = kPreparing;
        p->play_cycle = s.kernel.now() + kPrepareCycles;
        p->last_index = -1;
        p->holding = false;
        p->misfit_reported = false;
        p->slot = 0;
    }
    p->record = s.movie.played.size();
    s.movie.played.push_back(std::move(record));
}
} // namespace

// mwPlyStartFname (0x00580378): (ply, path). The path names a file in a CVM archive.
void mwply_start(Context& c) { start_movie(c, false); }
// mwPlyStartFnameLp (0x00584290): the same, and the movie starts again when it ends.
void mwply_start_loop(Context& c) { start_movie(c, true); }

// mwPlyGetStat (0x00581840): (ply) -> the state.
void mwply_get_stat(Context& c) {
    MoviePlayer* p = player_of(arg32(c, 0));
    if (!p) return set_result(c, kError);
    update(services(), *p);
    set_result(c, static_cast<s32>(p->state));
}

// mwPlySetFrmSync (0x0057e378): (ply, mode). The frame clock is the virtual clock whatever the mode.
void mwply_set_frm_sync(Context& c) {
    if (MoviePlayer* p = player_of(arg32(c, 0))) p->frame_sync = arg32(c, 1);
}

// mwPlyGetCurFrm (0x0057e530): (ply, MWS_PLY_FRM_OBJ*). The object is 0x90 bytes; the game reads [0] the picture (0: no
// new frame), [0xc] and [0x10] its width and height, [0x14] and [0x18] the same in macroblocks, [0x24] the frame number
// (UNVERIFIED beyond what 0x0010a860 reads). A frame is given once, when the movie's clock reaches it; frames the game
// was too slow to ask for are skipped.
void mwply_get_cur_frm(Context& c) {
    Services& s = services();
    const u32 out = arg32(c, 1);
    std::memset(guest_ptr(out), 0, 0x90);
    MoviePlayer* p = player_of(arg32(c, 0));
    if (!p) return;
    update(s, *p);
    ++s.movie.get_frames;
    if (p->state != kPlaying || p->holding) return;
    const s64 index = index_at(*p, s.kernel.now());
    if (index <= p->last_index) return;
    media::VideoFrame frame;
    if (!p->decoder->frame(static_cast<u64>(index), frame)) return; // the movie ended before this time
    // The work area holds two pictures of the maximum size (M-HANDLE); a picture fits when its pixels do (M-FIT), not
    // its width and height one by one. Reported once per movie, never per frame.
    const u64 frame_bytes = (u64{p->max_width} * p->max_height * 4 + 255) & ~u64{255};
    if (u64{frame.width} * frame.height * 4 > frame_bytes) {
        ++s.movie.frames_too_large;
        if (!p->misfit_reported) {
            p->misfit_reported = true;
            std::fputs(std::format("mwPlyGetCurFrm: {}: a {} x {} picture does not fit the work area of a {} x {} player\n",
                                   p->path, frame.width, frame.height, p->max_width, p->max_height)
                           .c_str(),
                       stderr);
        }
        return;
    }
    const u32 buffer = p->work + p->slot * static_cast<u32>(frame_bytes);
    std::memcpy(guest_ptr(buffer), frame.rgba.data(), frame.rgba.size());
    p->slot ^= 1;
    p->frames_skipped += static_cast<u64>(index - (p->last_index + 1));
    p->last_index = static_cast<s64>(frame.index);
    p->holding = true;
    ++p->frames_delivered;
    ++s.movie.frames_given;
    if (s.audio) {
        const media::MovieInfo& info = p->decoder->info();
        const double shown = static_cast<double>(frame.index) * info.fps_den / info.fps_num;
        // Never "whatever the decoder thread has reached by now", which depends on thread timing and would make the
        // mixer's input differ between runs: audio_reached() stops at a point fixed by the file and the frames taken.
        const double until = shown + kAudioLead;
        p->audio->drain(s.audio->mixer, p->audio_slot, static_cast<double>(s.kernel.now() - p->play_cycle) / kEeHz,
                        std::min(until, p->decoder->audio_reached(until)));
    }
    wr32(out + 0x00, buffer);
    wr32(out + 0x04, static_cast<u32>(frame.index));
    wr32(out + 0x08, 1);
    wr32(out + 0x0C, frame.width);
    wr32(out + 0x10, frame.height);
    wr32(out + 0x14, frame.width / 16);
    wr32(out + 0x18, frame.height / 16);
    wr32(out + 0x20, static_cast<u32>(frame.index + 1));
    wr32(out + 0x24, static_cast<u32>(frame.index));
}

// mwPlyRelCurFrm (0x0057ee50): (ply). The picture may be reused.
void mwply_rel_cur_frm(Context& c) {
    if (MoviePlayer* p = player_of(arg32(c, 0))) p->holding = false;
}

// The game's movie start wrapper (0x001023f0: (ply, path, loop)), observed: it splits the path into a directory and a
// name, makes the directory CRI's current one and starts the player with the name. The native keeps the whole path for
// the start that follows (M-PATH).
void movie_start_observe(Context& c) {
    const u32 path = arg32(c, 1);
    services().movie.requested_path = path ? guest_string(path) : std::string();
}

// 0x00584338, called before the destroy of a looping movie: clears the loop flag (mwPlySetLpFlg(ply, 0)) and unlinks the
// stream.
void mwply_stop_loop(Context& c) {
    if (MoviePlayer* p = player_of(arg32(c, 0))) p->loop = false;
}

} // namespace natives

void write_movie_report(JsonWriter& out, const MovieState& m) {
    out.begin_object();
    out.field("creates", m.creates).field("destroys", m.destroys).field("starts", m.starts);
    out.field("get_frame_calls", m.get_frames).field("frames_given", m.frames_given);
    out.field("frames_too_large", m.frames_too_large);
    out.key("played").begin_array();
    for (size_t i = 0; i < m.played.size(); ++i) {
        MovieRecord r = m.played[i];
        for (const MoviePlayer& p : m.players)
            if (p.used && p.record == i) record_progress(r, p);
        out.begin_object().field("path", r.path).field("width", r.width).field("height", r.height);
        if (!r.requested.empty()) out.field("requested", r.requested);
        out.field("fps", r.fps_den ? static_cast<double>(r.fps_num) / r.fps_den : 0.0);
        out.field("audio_streams", r.audio_streams).field("frames_delivered", r.frames_delivered);
        out.field("frames_skipped", r.frames_skipped).field("frames_decoded", r.frames_total);
        out.field("audio_sample_frames", r.audio_samples).field("started_cycle", r.started_cycle);
        if (!r.error.empty()) out.field("error", r.error);
        out.end_object();
    }
    out.end_array();
    out.end_object();
}

} // namespace p3fes::system
