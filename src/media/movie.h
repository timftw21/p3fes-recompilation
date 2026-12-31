#pragma once
// Sofdec movies on FFmpeg (DESIGN.txt sections 3 and 5): an SFD file is an MPEG program stream with MPEG-1 or MPEG-2
// video and ADX sound. FFmpeg demuxes the stream and reconstructs the pictures.
// The worker decodes stereo samples using CRI's predictor. The native player API
// in system/movie.cpp consumes both streams in presentation order.

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "common/bytes.h"

namespace p3fes::media {

// Stereo, type 3 ADX with a version 4 header. Each group produces at most 32
// interleaved sample frames, including the trimmed final group.
class AdxDecoder {
public:
    static constexpr u32 kBytes = 36, kFrames = 32;
    explicit AdxDecoder(std::span<const u8> header);
    u32 decode(std::span<const u8, kBytes> group, std::span<s16, kFrames * 2> pcm);
    u32 header_bytes() const { return header_bytes_; }
    u32 rate() const { return rate_; }
    u32 length() const { return length_; }
    u32 position() const { return position_; }

private:
    u32 header_bytes_, rate_, length_, position_ = 0;
    s32 coef0_, coef1_, recent_[2], older_[2];
};

// Positional reads on the decode worker. A short read is allowed. Zero before EOF is an error.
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
    u32 fps_num = 30000, fps_den = 1001; // nominal NTSC default, replaced by the stream rate before publication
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

    // start() launches the worker. Read info() after ready() or a successful
    // wait_ready(). open() is the synchronous convenience for offline decoding.
    bool start(std::string& error);
    bool ready() const { std::lock_guard lock(mutex_); return info_ready_; }
    bool wait_ready(std::string& error);
    bool open(std::string& error) { return start(error) && wait_ready(error); }
    void cancel();
    const MovieInfo& info() const { return info_; }

    // Drop earlier pictures and optionally wait for the requested index. False if it is
    // unavailable, including while a nonblocking request is still being decoded.
    bool frame(u64 index, VideoFrame& out, bool wait = true) { return reach_frame(index, &out, wait); }
    bool discard_before(u64 index, bool wait = true) { return reach_frame(index, nullptr, wait); }
    // Offline, wait for the requested time, a finished worker or a full extended
    // picture queue. With wait=false, poll without waiting for I/O. The result
    // is decoded audio time, including when there is no sink. When a sink is
    // present it has received every block starting before the returned time.
    double audio_reached(double seconds, bool wait = true);
    // A finished worker may have failed or been cancelled. Only uninterrupted
    // completion with an empty error gives the full length. Pictures may still be queued.
    bool finished() const { return finished_.load(); }
    u64 frames_total() const { return total_.load(); }
    u64 frames_decoded() const { return decoded_.load(); }
    u64 audio_samples() const { return audio_samples_.load(); } // decoded sample frames, even with no sink
    std::string error() const { std::lock_guard lock(mutex_); return error_; }

private:
    struct Impl;
    bool prepare(Impl& m, std::string& error);
    void run(Impl& m);
    bool reach_frame(u64 index, VideoFrame* out, bool wait);

    ReadAt read_;
    u64 size_ = 0;
    u32 audio_stream_ = 0;
    size_t ahead_ = 6;
    MovieInfo info_;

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
