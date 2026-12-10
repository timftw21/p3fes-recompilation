#pragma once
// Sofdec movies on FFmpeg (DESIGN.txt sections 3 and 5): an SFD file is an MPEG program stream with MPEG-1 or MPEG-2
// video and ADX audio. FFmpeg (libavformat's mpegps demuxer, the mpeg1video and mpeg2video decoders, adpcm_adx) reads
// the bytes through a custom AVIOContext from a positional reader (the disc image through the CVM volume), a worker
// thread decodes ahead, and the frames reach the game as RGBA8 in the order they are shown. Nothing here is the IPU,
// CRI's MPV or M2V decoders, or any other hardware: the game's player API is bound natively on top of this
// (system/movie.cpp).

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/bytes.h"

namespace p3fes::media {

// Positional read of the file's bytes; returns the bytes read (fewer at the end of the file). Called from the decode
// thread and from the thread that opens the movie, so it must be thread-safe (the disc image's reader is).
using ReadAt = std::function<size_t(u64 offset, u8* out, size_t size)>;

// One decoded picture: width x height pixels of R, G, B, A bytes (A = 0x80, the GS's 1.0). The colours follow the
// IPU conversion described in the EE User's Manual, section 8.6.1.
struct VideoFrame {
    u32 width = 0, height = 0;
    u64 index = 0; // the number of the frame in display order, from 0
    std::vector<u8> rgba;
};

// Where a movie's audio goes. Each native player queues samples for its mixer slot: `interleaved` holds `frames`
// sample frames of `channels` signed 16-bit samples, `time_seconds` is the movie time of the first one. Called on the
// decode thread, a little ahead of the video frame of the same time; an implementation must not block for long.
class AudioSink {
public:
    virtual ~AudioSink() = default;
    virtual void submit(const s16* interleaved, u32 frames, u32 sample_rate, u32 channels, double time_seconds) = 0;
};

struct MovieInfo {
    u32 width = 0, height = 0;
    u32 fps_num = 30000, fps_den = 1001; // the frame rate (the video stream's, 29.97 when it names none)
    s64 frame_at(u64 ticks, u32 clock_hz) const;
    u64 duration_ticks(u64 frames, u32 clock_hz) const;
    bool mpeg2 = false;
    u32 audio_streams = 0;               // how many audio streams the file holds
    u32 audio_rate = 0, audio_channels = 0; // of the stream played
};

class MovieDecoder {
public:
    // `audio_stream` is the index among the file's audio streams that is decoded and sent to the sink; `ahead` is how
    // many decoded frames the worker keeps.
    MovieDecoder(ReadAt read, u64 size, u32 audio_stream = 0, size_t ahead = 12, AudioSink* sink = nullptr);
    ~MovieDecoder();
    MovieDecoder(const MovieDecoder&) = delete;
    MovieDecoder& operator=(const MovieDecoder&) = delete;

    // Opens the container, finds the streams and starts the worker. False with `error` set when the file is not a
    // movie this build can decode.
    bool open(std::string& error);
    const MovieInfo& info() const { return info_; }

    // The frame with display index `index`: waits for the worker; frames before it are dropped. False when the movie
    // ends first, or when that index has already been consumed. At EOF frames_total() is known.
    bool frame(u64 index, VideoFrame& out) { return reach_frame(index, &out); }
    void discard_before(u64 index) { reach_frame(index, nullptr); }
    // Waits until the audio sent to the sink reaches `seconds` of movie time, the movie ends, or the worker waits for room
    // for its next picture with kMaxAhead queued (past `ahead`, it decodes on until the audio reaches `seconds`), and
    // returns how far the audio reached (seconds; every block that starts earlier has been submitted). Each of the three
    // is a point in the file's order and the frames taken so far, never in thread timing, so a caller that moves only
    // the audio before min(`seconds`, the answer) does the same in every run.
    double audio_reached(double seconds);
    // True once the worker has decoded the last frame (frames_total() is then the frame count).
    bool finished() const { return finished_.load(); }
    u64 frames_total() const { return total_.load(); }
    u64 frames_decoded() const { return decoded_.load(); }
    u64 audio_samples() const { return audio_samples_.load(); } // sample frames sent to the sink
    std::string error() const { std::lock_guard lock(mutex_); return error_; }

private:
    struct Impl;
    void run();
    bool reach_frame(u64 index, VideoFrame* out);

    ReadAt read_;
    u64 size_ = 0;
    u32 audio_stream_ = 0;
    size_t ahead_ = 6;
    MovieInfo info_;
    std::unique_ptr<Impl> impl_;

    AudioSink* sink_; // owned by the caller until the decoder joins its worker
    mutable std::mutex mutex_;
    std::condition_variable wake_worker_, wake_consumer_;
    std::deque<VideoFrame> ready_;
    bool stopping_ = false, info_ready_ = false;
    bool worker_full_ = false;  // the worker waits for room in `ready_`
    double audio_seconds_ = 0;  // movie time the audio sent to the sink has reached
    double audio_wanted_ = 0;   // the furthest movie time audio_reached() has asked for
    // While the audio is short of what was asked for, the worker queues up to this many pictures instead of `ahead_`: a
    // file whose audio is muxed behind its pictures otherwise stops the audio short and the movie's sound starves.
    static constexpr size_t kMaxAhead = 90;
    size_t limit() const { return audio_seconds_ < audio_wanted_ ? std::max(ahead_, kMaxAhead) : ahead_; }
    std::atomic<bool> finished_{false};
    std::atomic<u64> total_{0}, decoded_{0}, audio_samples_{0};
    std::string error_;
    std::thread thread_;
};

// Planar 4:2:0 to RGBA using the fixed-point conversion from EE User's Manual 8.6.1.
void yuv420_to_rgba(const u8* y, int y_stride, const u8* u, int u_stride, const u8* v, int v_stride, u32 width, u32 height,
                    u8* rgba);

} // namespace p3fes::media
