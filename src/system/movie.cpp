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
#include <utility>
#include <vector>

#include "system/guest_memory.h"
#include "system/natives.h"
#include "system/services.h"

namespace p3fes::system {

bool take_skip_opening() {
    Services* s = running_services();
    return s && std::exchange(s->options.skip_opening, false);
}

void MovieAudioQueue::submit(const s16* pcm, u32 frames, u32 rate, u32 channels, double time) {
    Block block{time, rate, channels, frames, {}};
    if (size_t{frames} * channels > block.samples.size()) fail("oversized movie audio block");
    std::copy_n(pcm, size_t{frames} * channels, block.samples.begin());
    std::lock_guard lock(mutex_);
    blocks_.push_back(block);
}

void MovieAudioQueue::drain(audio::Mixer& mixer, u32 slot, u64 at, double from, double until, u64 limit) {
    for (;;) {
        Block block;
        {
            std::lock_guard lock(mutex_);
            if (blocks_.empty() || blocks_.front().time >= until) return;
            block = blocks_.front();
            blocks_.pop_front();
        }
        const u64 first = std::llround(block.time * block.rate);
        const u64 start = std::max<u64>(first, std::llround(from * block.rate));
        const u64 end = std::min(first + block.frames, limit);
        if (start < end)
            mixer.queue_pcm(slot, block.channels, block.rate, block.samples.data() + (start - first) * block.channels,
                            static_cast<u32>(end - start), at);
        queued = end;
    }
}

// Index CVM paths during service construction, before the EE starts issuing player calls.
void open_movie_volumes(Services& s) {
    for (const char* name : {"DATA.CVM", "BTL.CVM", "BGM.CVM"}) {
        const IsoEntry* entry = s.root->find(name);
        if (!entry || entry->size <= 0x1800) continue;
        s.movie.volumes.push_back(std::make_unique<IsoVolume>(s.disc->file(), s.root->file_offset(*entry) + 0x1800,
                                                             entry->size - 0x1800, name));
    }
}

namespace {
void record_progress(MovieRecord& r, const MoviePlayer& p) {
    r.frames_delivered = p.frames_delivered;
    r.frames_skipped = p.frames_skipped;
    if (const auto& decoder = p.current.decoder) {
        r.decoded_to_end = decoder->finished() && decoder->error().empty();
        r.frames_total = p.previous_frames + decoder->frames_decoded();
        r.audio_samples = p.previous_samples + decoder->audio_samples();
        if (decoder->ready()) {
            const auto& info = decoder->info();
            r.width = info.width, r.height = info.height;
            r.fps_num = info.fps_num, r.fps_den = info.fps_den;
            r.audio_streams = info.audio_streams;
        }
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
// EE thread moves the blocks the video has reached into the mixer's movie slot when the player's clock advances, so the samples reach
// the mixer at the same virtual times in every run and start with the movie's first picture.
// How far ahead of the picture just given the audio is moved into the mixer (seconds): the mixer's stream ring holds
// more than a second, so this only keeps it from running dry between two frames.
constexpr double kAudioLead = 0.25;

// A cancelled worker can still be in a disc read. Keep its sink and reader alive
// until it has released its codecs. Only shutdown waits for outstanding reads.
void retire(MovieState& m, MovieStream& stream) {
    if (!stream.decoder) return;
    std::erase_if(m.retired, [](const MovieStream& old) { return old.decoder->finished(); });
    stream.decoder->cancel();
    m.retired.push_back(std::move(stream));
}

void stop_audio(Services& s, MoviePlayer& p) {
    retire(s.movie, p.current);
    retire(s.movie, p.next);
    if (s.audio) s.audio->mixer.close_pcm(p.audio_slot, audio::Mixer::samples_at(s.kernel.now()));
}

MoviePlayer* player_of(u32 handle) {
    for (MoviePlayer& p : movies().players)
        if (p.used && p.handle == handle) return &p;
    return nullptr;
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

Found find_file(Services& s, const std::string& raw, const std::string& requested) {
    // The directory comes from the path the game's start wrapper was given (M-PATH): the wrapper splits it, makes the
    // directory CRI's current one (0x00101520) and starts the player with the name alone. Two movies share a name
    // (SFD/P3CT003.SFD, 640 x 368, and SOUND/P3CT003.SFD, 512 x 448), so the name alone is not enough.
    const auto colon = raw.find(':');
    const std::string device = colon == std::string::npos ? "" : lower(raw.substr(0, colon));
    const std::string archive = device == "vol" ? "DATA.CVM" : device == "btl" ? "BTL.CVM" : device == "bgm" ? "BGM.CVM" : "";
    if (!device.empty() && archive.empty()) return {};
    const std::string path = normalise(requested.empty() ? raw : requested);
    Found match;
    for (const auto& v : s.movie.volumes) {
        if (!archive.empty() && v->name() != archive) continue;
        if (const auto* entry = v->find(path)) return {v.get(), entry};
        if (path.find('/') != std::string::npos) continue;
        for (const IsoEntry& entry : v->files()) {
            if (upper_base(entry.path) != upper_base(path)) continue;
            if (match.entry) return {};
            match = {v.get(), &entry};
        }
    }
    return match;
}

// The movie's frame at virtual time `now`: floor((now - start) * fps / EE clock).
s64 index_at(const MoviePlayer& p, u64 now) {
    if (now < p.play_cycle || !p.current.decoder) return -1;
    return p.current.decoder->info().frame_at(now - p.origin, kEeHz) - static_cast<s64>(p.previous_frames);
}

// Both the main stream and a loop's lookahead open on their own worker.
bool open_decoder(Services& s, MoviePlayer& p, MovieStream& stream, MovieRecord& record) {
    const Found f = find_file(s, p.path, record.requested);
    if (!f.entry) {
        record.error = "the movie path is missing or ambiguous on the selected device";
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
    stream.audio = std::make_unique<MovieAudioQueue>();
    stream.decoder = std::make_unique<media::MovieDecoder>(std::move(read), entry.size, 0, 12,
                                                           s.audio ? stream.audio.get() : nullptr);
    return stream.decoder->start(record.error);
}

void finish_record(MoviePlayer& p, std::string_view reason) {
    MovieState& m = movies();
    if (p.record >= m.played.size()) return;
    auto& r = m.played[p.record];
    if (r.ended_cycle) return;
    record_progress(r, p);
    r.ended_by = reason;
    r.ended_cycle = services().kernel.now();
}

// In play, a slow read keeps the player preparing or the previous picture on screen.
// Offline runs wait at the same virtual instant so results are independent of host speed.
bool prepared(MovieStream& stream, bool wait, std::string& error) {
    if (stream.decoder->ready()) return true;
    if (wait) return stream.decoder->wait_ready(error);
    if (stream.decoder->finished()) error = stream.decoder->error();
    return false;
}

void update(Services& s, MoviePlayer& p) {
    if ((p.state != kPreparing && p.state != kPlaying) || !p.current.decoder) return;
    auto& record = s.movie.played[p.record];
    const auto failed = [&] {
        finish_record(p, "error");
        stop_audio(s, p);
        p.state = kError;
    };
    const bool wait = !s.options.live_audio;
    const u64 now = s.kernel.now();
    if (now < p.play_cycle) return;
    bool starting = p.state == kPreparing;
    if (starting) {
        if (!prepared(p.current, wait, record.error)) {
            if (!record.error.empty()) return failed();
            p.delayed = true;
            return;
        }
        if (p.delayed) p.origin = p.play_cycle = now;
        p.state = kPlaying;
    }
    // The first query can be nearly a frame late. Queue sample zero on the
    // same clock as picture zero, before the mixer advances over that time.
    for (;;) {
        const u64 at = audio::Mixer::samples_at(starting ? p.play_cycle : now);
        auto& decoder = *p.current.decoder;
        const auto& info = decoder.info();
        const s64 index = index_at(p, now);
        if (index > p.clock_index && decoder.discard_before(static_cast<u64>(index), wait))
            p.clock_index = index;
        const double elapsed = static_cast<double>(now - p.play_cycle) / kEeHz;
        const double until = static_cast<double>(index) * info.fps_den / info.fps_num + kAudioLead;
        const double reached = s.audio ? decoder.audio_reached(until, wait) : 0;
        const bool done = decoder.finished();
        if (done) {
            record.error = decoder.error();
            if (!record.error.empty()) return failed();
        }
        const u64 frames = decoder.frames_total();
        const bool repeat = p.loop && done && frames;
        if (repeat && !p.next.decoder) {
            p.next_cycle = p.origin + info.duration_ticks(p.previous_frames + frames, kEeHz);
            if (!open_decoder(s, p, p.next, record)) return failed();
        }

        if (s.audio && info.audio_rate && !p.audio_ended) {
            auto& mixer = s.audio->mixer;
            auto& queue = *p.current.audio;
            // Align the next track to the same sample boundary as the next picture. A few
            // files end early, others have a handful of samples beyond that boundary.
            const u64 limit = !repeat ? UINT64_MAX : info.audio_rate == audio::kSampleRate
                ? audio::Mixer::samples_at(p.next_cycle) - audio::Mixer::samples_at(p.play_cycle)
                : std::llround(static_cast<double>(p.next_cycle - p.play_cycle) * info.audio_rate / kEeHz);
            queue.drain(mixer, p.audio_slot, at, starting ? 0 : elapsed, std::min(until, reached), limit);
            if (!record.first_audio_sample && queue.queued) record.first_audio_sample = at;
            if (done && queue.empty()) {
                if (!repeat) {
                    mixer.end_pcm(p.audio_slot, at);
                    p.audio_ended = true;
                } else if (until * info.audio_rate >= limit) {
                    // Pad a short final track to the picture boundary. Decode the next
                    // iteration ahead, but keep it out of the mixer until the boundary
                    // so that stopping the loop can still cancel it.
                    constexpr std::array<s16, 512> silence{};
                    while (queue.queued < limit) {
                        const u32 n = static_cast<u32>(std::min<u64>(limit - queue.queued, silence.size() / 2));
                        mixer.queue_pcm(p.audio_slot, 2, info.audio_rate, silence.data(), n, at);
                        queue.queued += n;
                    }
                    const double lead = until - static_cast<double>(limit) / info.audio_rate;
                    if (prepared(p.next, wait, record.error)) p.next.decoder->audio_reached(lead, wait);
                    else if (!record.error.empty()) return failed();
                }
            }
        }
        if (!done || index < static_cast<s64>(frames)) return;
        if (!repeat) {
            finish_record(p, "end");
            p.state = kPlayEnd;
            return;
        }
        if (!prepared(p.next, wait, record.error)) {
            if (!record.error.empty()) return failed();
            return;
        }
        p.previous_frames += frames;
        p.previous_samples += decoder.audio_samples();
        ++record.loops;
        retire(s.movie, p.current);
        p.current = std::move(p.next);
        p.play_cycle = std::exchange(p.next_cycle, 0);
        starting = true;
        p.clock_index = p.last_index = -1;
        // Give the new picture and its audio in this very request.
    }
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
    u32 offset = 0;
    if (!layout::ram_offset(work, offset) || !guest_ram_range(work, work_size)) return set_result(c, 0);
    for (const MoviePlayer& other : s.movie.players) {
        u32 other_offset;
        if (other.used && layout::ram_offset(other.work, other_offset) &&
            offset < other_offset + other.work_size && other_offset < offset + work_size) return set_result(c, 0);
    }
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
    finish_record(*p, "destroy");
    const u32 link = static_cast<u32>(c.gpr[31].lo);
    if (p->record < movies().played.size() && link >= 8) movies().played[p->record].destroy_caller = link - 8;
    stop_audio(services(), *p);
    *p = MoviePlayer{};
    ++movies().destroys;
}

namespace {
void start_movie(Context& c, bool loop) {
    Services& s = services();
    MoviePlayer* p = player_of(arg32(c, 0));
    if (!p) return;
    finish_record(*p, "restart");
    stop_audio(s, *p);
    p->path = guest_string(arg32(c, 1));
    p->loop = loop;
    p->next_cycle = 0;
    p->audio_ended = p->delayed = false;
    p->previous_frames = p->previous_samples = p->frames_delivered = p->frames_skipped = 0;
    MovieRecord record;
    record.path = p->path;
    if (upper_base(s.movie.requested_path) == upper_base(p->path)) record.requested = s.movie.requested_path;
    s.movie.requested_path.clear();
    record.started_cycle = s.kernel.now();
    ++s.movie.starts;
    record.looping = loop;
    if (!open_decoder(s, *p, p->current, record)) {
        stop_audio(s, *p);
        p->state = kError;
        std::fputs(std::format("mwPlyStartFname: {}: {}\n", p->path, record.error).c_str(), stderr);
    } else {
        p->state = kPreparing;
        p->origin = p->play_cycle = record.started_cycle + kPrepareCycles;
        p->clock_index = p->last_index = -1;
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
    if (!p->current.decoder->frame(static_cast<u64>(index), frame, !s.options.live_audio)) return;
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
    auto& record = s.movie.played[p->record];
    if (!p->frames_delivered) record.first_picture_cycle = s.kernel.now();
    record.last_picture_cycle = s.kernel.now();
    ++p->frames_delivered;
    ++s.movie.frames_given;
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
    if (MoviePlayer* p = player_of(arg32(c, 0)); p && p->loop) {
        p->loop = false;
        p->next_cycle = 0;
        movies().played[p->record].loop_disabled_cycle = services().kernel.now();
        retire(movies(), p->next);
    }
}

} // namespace natives

void Services::advance_audio() {
    const u64 now = kernel.now();
    for (auto& p : movie.players)
        if ((p.state == natives::kPreparing && p.play_cycle <= now) || (p.next_cycle && p.next_cycle <= now))
            natives::update(*this, p);
    audio->advance(now);
}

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
        out.field("loop_requested", r.looping).field("loops", r.loops);
        if (r.destroy_caller) out.field("destroy_caller", std::format("0x{:08x}", r.destroy_caller));
        if (r.loop_disabled_cycle) out.field("loop_disabled_cycle", r.loop_disabled_cycle);
        if (r.first_picture_cycle)
            out.field("first_picture_cycle", r.first_picture_cycle).field("last_picture_cycle", r.last_picture_cycle);
        if (r.first_audio_sample) out.field("first_audio_mixer_sample", r.first_audio_sample);
        out.field("decoded_to_end", r.decoded_to_end);
        if (r.ended_cycle) {
            out.field("ended_cycle", r.ended_cycle).field("ended_by", r.ended_by);
            if (r.decoded_to_end)
                out.field("undelivered_tail", r.frames_total - r.frames_delivered - r.frames_skipped);
        }
        if (!r.error.empty()) out.field("error", r.error);
        out.end_object();
    }
    out.end_array();
    out.end_object();
}

} // namespace p3fes::system
