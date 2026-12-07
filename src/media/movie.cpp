// Sofdec movies on FFmpeg: see movie.h.

#include "media/movie.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/log.h>
#include <libavutil/rational.h>
}

namespace p3fes::media {

namespace {

std::atomic<AudioSink*> g_sink{nullptr};

struct ReadContext {
    const ReadAt* read = nullptr;
    u64 size = 0, position = 0;
};

int read_packet(void* opaque, uint8_t* buf, int size) {
    auto* c = static_cast<ReadContext*>(opaque);
    if (c->position >= c->size) return AVERROR_EOF;
    const size_t want = static_cast<size_t>(std::min<u64>(static_cast<u64>(size), c->size - c->position));
    const size_t got = (*c->read)(c->position, buf, want);
    if (got == 0) return AVERROR_EOF;
    c->position += got;
    return static_cast<int>(got);
}

int64_t seek_packet(void* opaque, int64_t offset, int whence) {
    auto* c = static_cast<ReadContext*>(opaque);
    switch (whence & ~AVSEEK_FORCE) {
    case AVSEEK_SIZE: return static_cast<int64_t>(c->size);
    case SEEK_SET: c->position = static_cast<u64>(std::max<int64_t>(offset, 0)); break;
    case SEEK_CUR: c->position = static_cast<u64>(std::max<int64_t>(static_cast<int64_t>(c->position) + offset, 0)); break;
    case SEEK_END: c->position = static_cast<u64>(std::max<int64_t>(static_cast<int64_t>(c->size) + offset, 0)); break;
    default: return -1;
    }
    return static_cast<int64_t>(c->position);
}

u8 clamp8(int v) { return static_cast<u8>(v < 0 ? 0 : v > 255 ? 255 : v); }

} // namespace

void set_audio_sink(AudioSink* sink) { g_sink = sink; }
AudioSink* audio_sink() { return g_sink; }

// The IPU's CSC as ps2tek gives it: R = 1.164 (Y - 16) + 1.596 (Cr - 128), G = 1.164 (Y - 16) - 0.392 (Cb - 128) - 0.813
// (Cr - 128), B = 1.164 (Y - 16) + 2.017 (Cb - 128), in 8.8 fixed point with rounding, chroma shared by each 2 x 2 block.
void yuv420_to_rgba(const u8* y, int y_stride, const u8* u, int u_stride, const u8* v, int v_stride, u32 width, u32 height,
                    u8* rgba) {
    for (u32 row = 0; row < height; ++row) {
        const u8* yr = y + size_t(row) * size_t(y_stride);
        const u8* ur = u + size_t(row / 2) * size_t(u_stride);
        const u8* vr = v + size_t(row / 2) * size_t(v_stride);
        u8* out = rgba + size_t(row) * width * 4;
        for (u32 col = 0; col < width; ++col) {
            const int yy = 298 * (int(yr[col]) - 16);
            const int cb = int(ur[col / 2]) - 128, cr = int(vr[col / 2]) - 128;
            out[0] = clamp8((yy + 409 * cr + 128) >> 8);
            out[1] = clamp8((yy - 100 * cb - 208 * cr + 128) >> 8);
            out[2] = clamp8((yy + 516 * cb + 128) >> 8);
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

MovieDecoder::MovieDecoder(ReadAt read, u64 size, u32 audio_stream, size_t ahead)
    : read_(std::move(read)), size_(size), audio_stream_(audio_stream), ahead_(std::max<size_t>(ahead, 2)) {}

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
    av_log_set_level(AV_LOG_QUIET);
    impl_ = std::make_unique<Impl>();
    Impl& m = *impl_;
    m.read_context.read = &read_;
    m.read_context.size = size_;
    constexpr int kBuffer = 1 << 17;
    auto* buffer = static_cast<unsigned char*>(av_malloc(kBuffer));
    m.io = avio_alloc_context(buffer, kBuffer, 0, &m.read_context, &read_packet, nullptr, &seek_packet);
    if (!buffer || !m.io) {
        error = "FFmpeg could not allocate its reader";
        return false;
    }
    m.format = avformat_alloc_context();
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
        avcodec_parameters_to_context(out, s->codecpar);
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
    thread_ = std::thread([this] { run(); });
    std::unique_lock lock(mutex_);
    wake_consumer_.wait(lock, [&] { return info_ready_; });
    if (info_.width == 0) {
        error = "the file held no picture";
        return false;
    }
    return true;
}

void MovieDecoder::run() {
    Impl& m = *impl_;
    u64 index = 0;
    const auto push = [&](AVFrame* f) {
        VideoFrame v;
        v.width = static_cast<u32>(f->width);
        v.height = static_cast<u32>(f->height);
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
        if (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P) {
            yuv420_to_rgba(f->data[0], f->linesize[0], f->data[1], f->linesize[1], f->data[2], f->linesize[2], v.width,
                           v.height, v.rgba.data());
        } else {
            error_ = std::format("the decoder produced pixel format {}, not 4:2:0", f->format);
            std::fill(v.rgba.begin(), v.rgba.end(), 0);
        }
        std::unique_lock lock(mutex_);
        if (!stopping_ && ready_.size() >= ahead_) {
            worker_full_ = true;
            wake_consumer_.notify_all(); // audio_reached() stops here
            wake_worker_.wait(lock, [&] { return stopping_ || ready_.size() < ahead_; });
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
            if (rc < 0) return true;
            const bool ok = push(m.frame);
            av_frame_unref(m.frame);
            if (!ok) return false;
        }
    };
    const auto decode_video = [&](const u8* data, int size) {
        AVPacket* pkt = av_packet_alloc();
        pkt->data = const_cast<u8*>(data);
        pkt->size = size;
        avcodec_send_packet(m.video, pkt);
        av_packet_free(&pkt);
        return drain_video();
    };
    const auto drain_audio = [&]() {
        AudioSink* sink = audio_sink();
        AVFrame* a = av_frame_alloc();
        std::vector<s16> interleaved;
        while (avcodec_receive_frame(m.audio, a) >= 0) {
            const u32 channels = static_cast<u32>(a->ch_layout.nb_channels), rate = static_cast<u32>(a->sample_rate);
            const u32 samples = static_cast<u32>(a->nb_samples);
            interleaved.resize(size_t(samples) * channels);
            if (a->format == AV_SAMPLE_FMT_S16P) {
                for (u32 c = 0; c < channels; ++c)
                    for (u32 i = 0; i < samples; ++i)
                        interleaved[size_t(i) * channels + c] = reinterpret_cast<const s16*>(a->extended_data[c])[i];
            } else if (a->format == AV_SAMPLE_FMT_S16) {
                std::memcpy(interleaved.data(), a->data[0], interleaved.size() * 2);
            } else {
                std::fill(interleaved.begin(), interleaved.end(), s16{0});
            }
            if (sink)
                sink->submit(interleaved.data(), samples, rate, channels,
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
        av_frame_free(&a);
    };
    bool alive = true;
    while (alive) {
        const int rc = av_read_frame(m.format, m.packet);
        if (rc < 0) break;
        if (m.packet->stream_index == m.video_index) {
            const u8* data = m.packet->data;
            int size = m.packet->size;
            while (alive && size > 0) {
                u8* out = nullptr;
                int out_size = 0;
                const int used = av_parser_parse2(m.parser, m.video, &out, &out_size, data, size, AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
                if (used < 0) break;
                data += used;
                size -= used;
                if (out_size > 0) alive = decode_video(out, out_size);
            }
        } else if (m.audio && m.packet->stream_index == m.audio_index) {
            if (avcodec_send_packet(m.audio, m.packet) >= 0) drain_audio();
        }
        av_packet_unref(m.packet);
    }
    if (alive) {
        u8* out = nullptr;
        int out_size = 0;
        av_parser_parse2(m.parser, m.video, &out, &out_size, nullptr, 0, AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
        if (out_size > 0) decode_video(out, out_size);
        avcodec_send_packet(m.video, nullptr);
        drain_video();
        if (m.audio) {
            avcodec_send_packet(m.audio, nullptr);
            drain_audio();
        }
    }
    std::lock_guard lock(mutex_);
    total_ = index;
    finished_ = true;
    info_ready_ = true;
    wake_consumer_.notify_all();
}

bool MovieDecoder::frame(u64 index, VideoFrame& out) {
    std::unique_lock lock(mutex_);
    wanted_ = index;
    for (;;) {
        while (!ready_.empty() && ready_.front().index < index) {
            ready_.pop_front();
            wake_worker_.notify_all();
        }
        if (!ready_.empty() && ready_.front().index >= index) {
            out = std::move(ready_.front());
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
    if (!impl_->audio) return seconds;
    std::unique_lock lock(mutex_);
    // A stale worker_full_ (set before the consumer took a frame) never counts: the queue has room again then.
    wake_consumer_.wait(lock, [&] {
        return audio_seconds_ >= seconds || finished_.load() || stopping_ || (worker_full_ && ready_.size() >= ahead_);
    });
    return audio_seconds_;
}

} // namespace p3fes::media
