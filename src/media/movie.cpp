// Sofdec movies on FFmpeg: see movie.h.

#include "media/movie.h"

#include <immintrin.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/log.h>
#include <libavutil/mathematics.h>
#include <libavutil/rational.h>
}

namespace p3fes::media {

s64 MovieInfo::frame_at(u64 ticks, u32 clock_hz) const {
    return av_rescale_rnd(static_cast<s64>(std::min<u64>(ticks, INT64_MAX)), fps_num, s64{clock_hz} * fps_den, AV_ROUND_DOWN);
}

u64 MovieInfo::duration_ticks(u64 frames, u32 clock_hz) const {
    return static_cast<u64>(av_rescale_rnd(static_cast<s64>(frames), s64{clock_hz} * fps_den, fps_num, AV_ROUND_UP));
}

namespace {

struct ReadContext {
    const ReadAt* read = nullptr;
    u64 size = 0, position = 0;
};

int read_packet(void* opaque, uint8_t* buf, int size) {
    auto* c = static_cast<ReadContext*>(opaque);
    if (size <= 0) return AVERROR(EINVAL);
    if (c->position >= c->size) return AVERROR_EOF;
    const size_t want = static_cast<size_t>(std::min<u64>(static_cast<u64>(size), c->size - c->position));
    size_t got;
    try { got = (*c->read)(c->position, buf, want); }
    catch (...) { return AVERROR(EIO); }
    if (got == 0 || got > want) return AVERROR(EIO);
    c->position += got;
    return static_cast<int>(got);
}

int64_t seek_packet(void* opaque, int64_t offset, int whence) {
    auto* c = static_cast<ReadContext*>(opaque);
    int64_t base = 0;
    switch (whence & ~AVSEEK_FORCE) {
    case AVSEEK_SIZE: return static_cast<int64_t>(c->size);
    case SEEK_SET: break;
    case SEEK_CUR: base = static_cast<int64_t>(c->position); break;
    case SEEK_END: base = static_cast<int64_t>(c->size); break;
    default: return AVERROR(EINVAL);
    }
    int64_t position;
    if (__builtin_add_overflow(base, offset, &position) || position < 0) return AVERROR(EINVAL);
    c->position = static_cast<u64>(position);
    return position;
}

u8 clamp8(int v) { return static_cast<u8>(v < 0 ? 0 : v > 255 ? 255 : v); }

} // namespace

// RAW8 to RGB32, EE User's Manual 8.6.1. Each product loses six bits before the channel sums.
void yuv420_to_rgba(const u8* y, int y_stride, const u8* u, int u_stride, const u8* v, int v_stride, u32 width, u32 height,
                    u8* rgba) {
    for (u32 row = 0; row < height; ++row) {
        const u8* yr = y + ptrdiff_t(row) * y_stride;
        const u8* ur = u + ptrdiff_t(row / 2) * u_stride;
        const u8* vr = v + ptrdiff_t(row / 2) * v_stride;
        u8* out = rgba + size_t(row) * width * 4;
        u32 col = 0;
        // Eight luma samples share four chroma pairs. Keep signed products separate through the
        // six-bit shifts, including negative chroma, before rounding and packing RGBA.
        for (; col + 8 <= width; col += 8, out += 32) {
            const auto chroma = [](const u8* p) {
                const __m128i c = _mm_loadu_si32(p);
                return _mm256_cvtepi8_epi32(_mm_xor_si128(_mm_unpacklo_epi8(c, c), _mm_set1_epi8(-128)));
            };
            const auto product = [](__m256i x, int coefficient) {
                return _mm256_srai_epi32(_mm256_mullo_epi32(x, _mm256_set1_epi32(coefficient)), 6);
            };
            const __m128i y8 = _mm_subs_epu8(_mm_loadu_si64(yr + col), _mm_set1_epi8(16));
            const __m256i yy = _mm256_add_epi32(product(_mm256_cvtepu8_epi32(y8), 0x95), _mm256_set1_epi32(1));
            const __m256i cb = chroma(ur + col / 2), cr = chroma(vr + col / 2);
            const auto channel = [&](__m256i delta) {
                const __m256i value = _mm256_srai_epi32(_mm256_add_epi32(yy, delta), 1);
                return _mm256_min_epi32(_mm256_max_epi32(value, _mm256_setzero_si256()), _mm256_set1_epi32(255));
            };
            const __m256i red = channel(product(cr, 0xCC));
            const __m256i green = channel(_mm256_sub_epi32(_mm256_setzero_si256(),
                                                           _mm256_add_epi32(product(cb, 0x32), product(cr, 0x68))));
            const __m256i blue = channel(product(cb, 0x102));
            const __m256i rg = _mm256_or_si256(red, _mm256_slli_epi32(green, 8));
            const __m256i ba = _mm256_or_si256(_mm256_slli_epi32(blue, 16), _mm256_set1_epi32(INT32_MIN));
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(out), _mm256_or_si256(rg, ba));
        }
        for (; col < width; ++col) {
            const int yy = (0x95 * std::max(0, int(yr[col]) - 16)) >> 6;
            const int cb = int(ur[col / 2]) - 128, cr = int(vr[col / 2]) - 128;
            out[0] = clamp8((yy + ((0xCC * cr) >> 6) + 1) >> 1);
            out[1] = clamp8((yy - ((0x32 * cb) >> 6) - ((0x68 * cr) >> 6) + 1) >> 1);
            out[2] = clamp8((yy + ((0x102 * cb) >> 6) + 1) >> 1);
            out[3] = 0x80;
            out += 4;
        }
    }
}

struct MovieDecoder::Impl {
    ReadContext read_context;
    AVIOContext* io = nullptr;
    AVFormatContext* format = nullptr;
    AVCodecContext* video = nullptr;
    AVCodecContext* audio = nullptr;
    int video_index = -1, audio_index = -1;
    AVPacket* packet = nullptr;
    AVFrame* frame = nullptr;
    AVCodecParserContext* parser = nullptr;
    u64 audio_sent = 0;
    std::optional<u32> adx_length;
    ~Impl() {
        if (parser) av_parser_close(parser);
        if (packet) av_packet_free(&packet);
        if (frame) av_frame_free(&frame);
        if (video) avcodec_free_context(&video);
        if (audio) avcodec_free_context(&audio);
        if (format) avformat_close_input(&format);
        if (io) {
            av_freep(&io->buffer);
            avio_context_free(&io);
        }
    }
};

MovieDecoder::MovieDecoder(ReadAt read, u64 size, u32 audio_stream, size_t ahead, AudioSink* sink)
    : read_(std::move(read)), size_(size), audio_stream_(audio_stream), ahead_(std::max<size_t>(ahead, 1)), sink_(sink) {}

MovieDecoder::~MovieDecoder() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    wake_worker_.notify_all();
    wake_consumer_.notify_all();
    if (thread_.joinable()) thread_.join();
}

bool MovieDecoder::open(std::string& error) {
    if (thread_.joinable() || !read_ || !size_ || size_ > INT64_MAX) {
        error = "movie already opened or invalid input";
        return false;
    }
    error.clear();
    info_ = {};
    static std::once_flag logging;
    std::call_once(logging, [] { av_log_set_level(AV_LOG_QUIET); });
    impl_ = std::make_unique<Impl>();
    Impl& m = *impl_;
    m.read_context.read = &read_;
    m.read_context.size = size_;
    constexpr int kBuffer = 1 << 17;
    auto* buffer = static_cast<unsigned char*>(av_malloc(kBuffer));
    if (!buffer) { error = "FFmpeg could not allocate its input buffer"; return false; }
    m.io = avio_alloc_context(buffer, kBuffer, 0, &m.read_context, &read_packet, nullptr, &seek_packet);
    if (!m.io) {
        av_free(buffer);
        error = "FFmpeg could not allocate its reader";
        return false;
    }
    m.format = avformat_alloc_context();
    if (!m.format) { error = "FFmpeg could not allocate its demuxer"; return false; }
    m.format->pb = m.io;
    m.format->flags |= AVFMT_FLAG_CUSTOM_IO;
    // The demuxer gives Sofdec's video no codec id, so the stream probe would spend its whole default budget (5 MB, 5 s
    // of movie) looking for one: 0.58 s on the EE thread at every movie start in play. The first packs name both streams
    // (every movie on the disc gives the same streams, sizes, rates and frame counts with this budget).
    m.format->probesize = 256 * 1024;
    m.format->max_analyze_duration = AV_TIME_BASE / 2;
    const AVInputFormat* mpeg = av_find_input_format("mpeg");
    if (!mpeg) {
        error = "this FFmpeg build has no MPEG program stream demuxer";
        return false;
    }
    int rc = avformat_open_input(&m.format, "", mpeg, nullptr);
    if (rc < 0) {
        error = std::format("avformat_open_input failed ({})", rc);
        return false;
    }
    rc = avformat_find_stream_info(m.format, nullptr);
    if (rc < 0) {
        error = std::format("avformat_find_stream_info failed ({})", rc);
        return false;
    }
    u32 audio_seen = 0;
    for (unsigned i = 0; i < m.format->nb_streams; ++i) {
        AVStream* s = m.format->streams[i];
        if (s->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && m.video_index < 0) m.video_index = static_cast<int>(i);
        if (s->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            if (audio_seen == audio_stream_) m.audio_index = static_cast<int>(i);
            ++audio_seen;
        }
    }
    info_.audio_streams = audio_seen;
    if (m.audio_index < 0 && (audio_seen || audio_stream_)) {
        error = "the selected audio stream does not exist";
        return false;
    }
    if (m.video_index < 0) {
        error = "the file has no video stream";
        return false;
    }
    const auto open_codec = [&](int index, AVCodecContext*& out) {
        AVStream* s = m.format->streams[index];
        if (s->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && s->codecpar->codec_id == AV_CODEC_ID_NONE)
            s->codecpar->codec_id = AV_CODEC_ID_MPEG2VIDEO; // the demuxer leaves Sofdec video without a codec id
        const AVCodec* codec = avcodec_find_decoder(s->codecpar->codec_id);
        if (!codec) {
            error = std::format("no decoder for codec id {}", static_cast<int>(s->codecpar->codec_id));
            return false;
        }
        out = avcodec_alloc_context3(codec);
        if (!out || avcodec_parameters_to_context(out, s->codecpar) < 0) {
            error = "FFmpeg could not initialize decoder parameters";
            return false;
        }
        out->thread_count = 1;
        if (avcodec_open2(out, codec, nullptr) < 0) {
            error = std::format("could not open the {} decoder", codec->name);
            return false;
        }
        return true;
    };
    if (!open_codec(m.video_index, m.video)) return false;
    if (m.audio_index >= 0 && !open_codec(m.audio_index, m.audio)) return false;
    const AVStream* vs = m.format->streams[m.video_index];
    m.parser = av_parser_init(m.video->codec_id);
    if (!m.parser) {
        error = "no parser for the video";
        return false;
    }
    AVRational rate = vs->avg_frame_rate.num > 0 ? vs->avg_frame_rate : vs->r_frame_rate;
    if (rate.num <= 0 || rate.den <= 0) rate = AVRational{30000, 1001};
    info_.fps_num = static_cast<u32>(rate.num);
    info_.fps_den = static_cast<u32>(rate.den);
    if (m.audio) {
        info_.audio_rate = static_cast<u32>(m.audio->sample_rate);
        info_.audio_channels = static_cast<u32>(m.audio->ch_layout.nb_channels);
    }
    m.packet = av_packet_alloc();
    m.frame = av_frame_alloc();
    if (!m.frame || !m.packet) { error = "FFmpeg could not allocate a frame or packet"; return false; }
    thread_ = std::thread([this] {
        std::string failure;
        try { run(); }
        catch (const std::exception& ex) { failure = ex.what(); }
        catch (...) { failure = "unknown movie decoder error"; }
        std::lock_guard lock(mutex_);
        error_ = std::move(failure);
        total_ = decoded_.load();
        finished_ = info_ready_ = true;
        wake_consumer_.notify_all();
    });
    std::unique_lock lock(mutex_);
    wake_consumer_.wait(lock, [&] { return info_ready_; });
    if (info_.width == 0) {
        error = error_.empty() ? "the file held no picture" : error_;
        return false;
    }
    return true;
}

void MovieDecoder::run() {
    Impl& m = *impl_;
    u64 index = 0;
    const auto check = [](int rc, const char* operation) {
        if (rc < 0) { char msg[AV_ERROR_MAX_STRING_SIZE]; av_strerror(rc, msg, sizeof msg); fail("{}: {}", operation, msg); }
    };
    const auto push = [&](AVFrame* f) {
        VideoFrame v;
        v.width = static_cast<u32>(f->width);
        v.height = static_cast<u32>(f->height);
        if (f->width <= 0 || f->height <= 0 || f->format != AV_PIX_FMT_YUV420P)
            fail("unsupported movie picture {} x {} in pixel format {}", f->width, f->height, f->format);
        v.index = index++;
        if (v.index == 0) {
            std::lock_guard lock(mutex_);
            info_.width = v.width;
            info_.height = v.height;
            info_.mpeg2 = m.video->codec_id == AV_CODEC_ID_MPEG2VIDEO;
            AVRational r = m.video->framerate;
            if (r.num <= 0 || r.den <= 0) r = m.format->streams[m.video_index]->avg_frame_rate;
            if (r.num > 0 && r.den > 0) info_.fps_num = static_cast<u32>(r.num), info_.fps_den = static_cast<u32>(r.den);
            info_ready_ = true;
            wake_consumer_.notify_all();
        }
        v.rgba.resize(size_t(v.width) * v.height * 4);
        yuv420_to_rgba(f->data[0], f->linesize[0], f->data[1], f->linesize[1], f->data[2], f->linesize[2],
                       v.width, v.height, v.rgba.data());
        std::unique_lock lock(mutex_);
        if (!stopping_ && ready_.size() >= limit()) {
            worker_full_ = true;
            wake_consumer_.notify_all(); // audio_reached() stops here
            wake_worker_.wait(lock, [&] { return stopping_ || ready_.size() < limit(); });
            worker_full_ = false;
        }
        if (stopping_) return false;
        ready_.push_back(std::move(v));
        ++decoded_;
        wake_consumer_.notify_all();
        return true;
    };
    const auto drain_video = [&]() {
        while (true) {
            const int rc = avcodec_receive_frame(m.video, m.frame);
            if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) return true;
            check(rc, "receive movie picture");
            const bool ok = push(m.frame);
            av_frame_unref(m.frame);
            if (!ok) return false;
        }
    };
    const auto decode_video = [&](const u8* data, int size) {
        AVPacket pkt{};
        pkt.data = const_cast<u8*>(data);
        pkt.size = size;
        check(avcodec_send_packet(m.video, &pkt), "send movie picture");
        return drain_video();
    };
    std::vector<s16> interleaved;
    const auto drain_audio = [&]() {
        AVFrame* a = m.frame;
        for (;;) {
            const int rc = avcodec_receive_frame(m.audio, a);
            if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) break;
            check(rc, "receive movie audio");
            const u32 channels = static_cast<u32>(a->ch_layout.nb_channels), rate = static_cast<u32>(a->sample_rate);
            if (channels < 1 || channels > 2 || !rate || a->nb_samples <= 0) fail("invalid decoded movie audio format");
            const u32 samples = static_cast<u32>(std::min<u64>(a->nb_samples,
                m.adx_length ? *m.adx_length - m.audio_sent : UINT64_MAX));
            if (!samples) { av_frame_unref(a); continue; }
            interleaved.resize(size_t(samples) * channels);
            if (a->format == AV_SAMPLE_FMT_S16P) {
                for (u32 c = 0; c < channels; ++c)
                    for (u32 i = 0; i < samples; ++i)
                        interleaved[size_t(i) * channels + c] = reinterpret_cast<const s16*>(a->extended_data[c])[i];
            } else if (a->format == AV_SAMPLE_FMT_S16) {
                std::memcpy(interleaved.data(), a->data[0], interleaved.size() * 2);
            } else {
                fail("unsupported decoded movie sample format {}", a->format);
            }
            if (sink_)
                sink_->submit(interleaved.data(), samples, rate, channels,
                             rate ? static_cast<double>(m.audio_sent) / rate : 0.0);
            m.audio_sent += samples;
            audio_samples_ += samples;
            if (rate) {
                std::lock_guard lock(mutex_);
                audio_seconds_ = static_cast<double>(m.audio_sent) / rate;
            }
            wake_consumer_.notify_all();
            av_frame_unref(a);
        }
    };
    bool alive = true;
    while (alive) {
        { std::lock_guard lock(mutex_); if (stopping_) return; }
        const int rc = av_read_frame(m.format, m.packet);
        if (rc == AVERROR_EOF) { if (m.io->error != AVERROR_EOF) check(m.io->error, "read movie"); break; }
        check(rc, "demux movie");
        if (m.packet->stream_index == m.video_index) {
            const u8* data = m.packet->data;
            int size = m.packet->size;
            while (alive && size > 0) {
                u8* out = nullptr;
                int out_size = 0;
                const int used = av_parser_parse2(m.parser, m.video, &out, &out_size, data, size, AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
                check(used, "parse movie picture");
                if (!used && !out_size) fail("movie parser made no progress");
                data += used;
                size -= used;
                if (out_size > 0) alive = decode_video(out, out_size);
            }
        } else if (m.audio && m.packet->stream_index == m.audio_index) {
            if (m.audio->codec_id == AV_CODEC_ID_ADPCM_ADX && !m.adx_length) {
                const u8* header = m.packet->data;
                if (m.packet->size < 16 || header[0] != 0x80 || header[1] != 0)
                    fail("missing ADX stream header");
                m.adx_length = std::byteswap(load<u32>(header + 12));
            }
            check(avcodec_send_packet(m.audio, m.packet), "send movie audio");
            drain_audio();
        }
        av_packet_unref(m.packet);
    }
    if (alive) {
        u8* out = nullptr;
        int out_size = 0;
        check(av_parser_parse2(m.parser, m.video, &out, &out_size, nullptr, 0, AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0), "flush movie parser");
        if (out_size > 0 && !decode_video(out, out_size)) return;
        check(avcodec_send_packet(m.video, nullptr), "flush movie video");
        if (!drain_video()) return;
        if (m.audio) {
            check(avcodec_send_packet(m.audio, nullptr), "flush movie audio");
            drain_audio();
            if (m.adx_length && m.audio_sent != *m.adx_length)
                fail("ADX stream ended at sample {} of {}", m.audio_sent, *m.adx_length);
        }
    }

}

bool MovieDecoder::reach_frame(u64 index, VideoFrame* out) {
    std::unique_lock lock(mutex_);
    if (!thread_.joinable()) return false;
    for (;;) {
        while (!ready_.empty() && ready_.front().index < index) {
            ready_.pop_front();
            wake_worker_.notify_all();
        }
        if (!ready_.empty()) {
            if (ready_.front().index != index) return false;
            if (!out) return true;
            *out = std::move(ready_.front());
            ready_.pop_front();
            wake_worker_.notify_all();
            return true;
        }
        if (finished_.load() && ready_.empty()) return false;
        if (stopping_) return false;
        wake_consumer_.wait(lock);
    }
}

double MovieDecoder::audio_reached(double seconds) {
    if (!impl_ || !impl_->audio) return seconds;
    std::unique_lock lock(mutex_);
    if (seconds > audio_wanted_) {
        audio_wanted_ = seconds;
        wake_worker_.notify_all(); // a worker waiting at `ahead_` goes on while the audio is short
    }
    // A stale worker_full_ (set before the consumer took a frame, or before the audio fell short) never counts: the
    // queue has room again then.
    wake_consumer_.wait(lock, [&] {
        return audio_seconds_ >= seconds || finished_.load() || stopping_ || (worker_full_ && ready_.size() >= limit());
    });
    return audio_seconds_;
}

} // namespace p3fes::media
