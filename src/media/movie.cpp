// Sofdec movies on FFmpeg: see movie.h.

#include "media/movie.h"

#include <cmath>
#include <immintrin.h>
#include <numbers>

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
    bool failed = false;
};

int read_packet(void* opaque, uint8_t* buf, int size) {
    auto* c = static_cast<ReadContext*>(opaque);
    if (size <= 0) return AVERROR(EINVAL);
    if (c->position >= c->size) return AVERROR_EOF;
    const size_t want = static_cast<size_t>(std::min<u64>(static_cast<u64>(size), c->size - c->position));
    size_t got;
    try { got = (*c->read)(c->position, buf, want); }
    catch (...) { got = 0; }
    if (got == 0 || got > want) {
        c->failed = true; // a later FFmpeg probe or seek can clear AVIOContext::error
        return AVERROR(EIO);
    }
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

// RAW8 to RGB32, EE User's Manual 8.6.1. The PS2 CSC capture (knowledge/movies.md)
// keeps negative luma and truncates each signed product toward zero before summing.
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
                const __m256i p = _mm256_mullo_epi32(x, _mm256_set1_epi32(coefficient));
                const __m256i bias = _mm256_srli_epi32(_mm256_srai_epi32(p, 31), 26); // 63 when negative
                return _mm256_srai_epi32(_mm256_add_epi32(p, bias), 6);
            };
            const __m256i luma = _mm256_cvtepu8_epi32(_mm_loadu_si64(yr + col));
            const __m256i yy = _mm256_add_epi32(product(_mm256_sub_epi32(luma, _mm256_set1_epi32(16)), 0x95),
                                                _mm256_set1_epi32(1));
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
            const int yy = 0x95 * (int(yr[col]) - 16) / 64;
            const int cb = int(ur[col / 2]) - 128, cr = int(vr[col / 2]) - 128;
            out[0] = clamp8((yy + 0xCC * cr / 64 + 1) >> 1);
            out[1] = clamp8((yy - 0x32 * cb / 64 - 0x68 * cr / 64 + 1) >> 1);
            out[2] = clamp8((yy + 0x102 * cb / 64 + 1) >> 1);
            out[3] = 0x80;
            out += 4;
        }
    }
}

// ADXB_DecodeHeaderAdx and the stereo path through 0x0053ad00. See movies.md M-ADX.
// A worker must own its histories independently of the EE and of other movies.
AdxDecoder::AdxDecoder(std::span<const u8> h) {
    const auto be16 = [&](size_t at) { return std::byteswap(load<u16>(h.data() + at)); };
    if (h.size() < 32 || be16(0) != 0x8000 || h[4] != 3 || h[5] != 18 || h[6] != 4 || h[7] != 2 ||
        be16(18) != 0x0400)
        fail("expected unencrypted stereo ADX version 4, encoding 3");
    header_bytes_ = be16(2) + 4;
    rate_ = std::byteswap(load<u32>(h.data() + 8));
    length_ = std::byteswap(load<u32>(h.data() + 12));
    const u32 cutoff = be16(16);
    if (header_bytes_ < 32 || header_bytes_ > h.size() || !length_ || !rate_ || cutoff > rate_ / 2)
        fail("invalid ADX header size, length, sample rate or cutoff");
    for (unsigned ch = 0; ch < 2; ++ch) {
        recent_[ch] = static_cast<s16>(be16(24 + 4 * ch));
        older_[ch] = static_cast<s16>(be16(26 + 4 * ch));
    }

    // CVT.W.S truncates both coefficients toward zero, including the negative one.
    const double a = std::numbers::sqrt2 - std::cos(2.0 * std::numbers::pi * cutoff / rate_);
    const double b = std::numbers::sqrt2 - 1.0;
    const double c = (a - std::sqrt((a + b) * (a - b))) / b;
    coef0_ = static_cast<s32>(c * 8192);
    coef1_ = static_cast<s32>(-c * c * 4096);
}

u32 AdxDecoder::decode(std::span<const u8, kBytes> group, std::span<s16, kFrames * 2> pcm) {
    const u32 count = std::min(kFrames, length_ - position_);
    if (!count) return 0;
    for (unsigned ch = 0; ch < 2; ++ch) {
        const u8* block = group.data() + ch * 18;
        const u16 code = std::byteswap(load<u16>(block));
        if (code & 0x8000) fail("unexpected ADX end marker at sample {} of {}", position_, length_);
        const s32 scale = (code & 0x1FFF) + 1;
        s32 recent = recent_[ch], older = older_[ch];
        for (u32 i = 0; i < count; ++i) {
            const int packed = block[2 + i / 2];
            const int nibble = (i & 1) ? packed & 15 : packed >> 4;
            const s32 prediction = (coef0_ * recent + coef1_ * older) >> 12;
            older = recent;
            recent = std::clamp(prediction + ((nibble ^ 8) - 8) * scale, -32768, 32767);
            pcm[i * 2 + ch] = static_cast<s16>(recent);
        }
        recent_[ch] = recent;
        older_[ch] = older;
    }
    position_ += count;
    return count;
}

struct MovieDecoder::Impl {
    ReadContext read_context;
    AVIOContext* io = nullptr;
    AVFormatContext* format = nullptr;
    AVCodecContext* video = nullptr;
    int video_index = -1, audio_index = -1;
    AVPacket* packet = nullptr;
    AVFrame* frame = nullptr;
    AVCodecParserContext* parser = nullptr;
    std::optional<AdxDecoder> adx;
    ~Impl() {
        if (parser) av_parser_close(parser);
        if (packet) av_packet_free(&packet);
        if (frame) av_frame_free(&frame);
        if (video) avcodec_free_context(&video);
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
    cancel();
    if (thread_.joinable()) thread_.join();
}

void MovieDecoder::cancel() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    wake_worker_.notify_all();
    wake_consumer_.notify_all();
}

bool MovieDecoder::start(std::string& error) {
    if (thread_.joinable() || !read_ || !size_ || size_ > INT64_MAX) {
        error = "movie already opened or invalid input";
        return false;
    }
    error.clear();
    thread_ = std::thread([this] {
        std::string failure;
        try {
            Impl m;
            if (prepare(m, failure)) run(m);
        } catch (const std::exception& ex) { failure = ex.what(); }
        catch (...) { failure = "unknown movie decoder error"; }
        std::lock_guard lock(mutex_);
        if (failure.empty() && !info_ready_ && !stopping_) failure = "the file held no picture";
        error_ = std::move(failure);
        if (stopping_) ready_.clear(); // release cancelled pictures on the worker
        total_ = decoded_.load();
        finished_ = true;
        wake_consumer_.notify_all();
    });
    return true;
}

bool MovieDecoder::wait_ready(std::string& error) {
    std::unique_lock lock(mutex_);
    if (!thread_.joinable()) { error = "movie has not started"; return false; }
    wake_consumer_.wait(lock, [&] { return info_ready_ || finished_ || stopping_; });
    error = error_;
    if (stopping_ && error.empty()) error = "movie cancelled";
    return info_ready_ && error.empty();
}

bool MovieDecoder::prepare(Impl& m, std::string& error) {
    static std::once_flag logging;
    std::call_once(logging, [] { av_log_set_level(AV_LOG_QUIET); });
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
    // of movie) looking for one. This budget identifies every stream on the disc.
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
    if (m.read_context.failed) { error = "read failed during movie probe"; return false; }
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
    AVStream* vs = m.format->streams[m.video_index];
    // The demuxer can leave Sofdec video unidentified. The MPEG-2 decoder
    // accepts both standards and identifies the actual one in the sequence.
    AVCodecParameters* params = vs->codecpar;
    if (params->codec_id == AV_CODEC_ID_NONE) params->codec_id = AV_CODEC_ID_MPEG2VIDEO;
    if (params->codec_id != AV_CODEC_ID_MPEG1VIDEO && params->codec_id != AV_CODEC_ID_MPEG2VIDEO) {
        error = "expected MPEG-1 or MPEG-2 video";
        return false;
    }
    const AVCodec* codec = avcodec_find_decoder(params->codec_id);
    if (!codec) { error = "missing MPEG video decoder"; return false; }
    m.video = avcodec_alloc_context3(codec);
    if (!m.video || avcodec_parameters_to_context(m.video, params) < 0) {
        error = "FFmpeg could not initialize video parameters";
        return false;
    }
    m.video->thread_count = 1;
    m.video->idct_algo = FF_IDCT_PS2; // signed coefficients and two-stage inverse transform (M-IDCT)
    if (avcodec_open2(m.video, codec, nullptr) < 0) {
        error = std::format("could not open the {} decoder", codec->name);
        return false;
    }
    m.parser = av_parser_init(m.video->codec_id);
    if (!m.parser) {
        error = "no parser for the video";
        return false;
    }
    if (m.audio_index >= 0) {
        const AVCodecParameters& a = *m.format->streams[m.audio_index]->codecpar;
        if (a.codec_id != AV_CODEC_ID_ADPCM_ADX || a.ch_layout.nb_channels != 2 || a.sample_rate <= 0) {
            error = "expected a stereo ADX soundtrack with a known rate";
            return false;
        }
        info_.audio_rate = static_cast<u32>(a.sample_rate);
        info_.audio_channels = 2;
    }
    m.packet = av_packet_alloc();
    m.frame = av_frame_alloc();
    if (!m.frame || !m.packet) { error = "FFmpeg could not allocate a frame or packet"; return false; }
    return true;
}

void MovieDecoder::run(Impl& m) {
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
        if ((f->flags & AV_FRAME_FLAG_CORRUPT) || f->decode_error_flags)
            fail("corrupt movie picture {} (decoder flags {:#x})", index, f->decode_error_flags);
        v.index = index++;
        AVRational rate = m.video->framerate;
        if (rate.num <= 0 || rate.den <= 0) {
            const AVStream* stream = m.format->streams[m.video_index];
            rate = stream->avg_frame_rate.num > 0 ? stream->avg_frame_rate : stream->r_frame_rate;
        }
        if (rate.num <= 0 || rate.den <= 0) fail("movie has no frame rate");
        if (v.index == 0) {
            info_.width = v.width;
            info_.height = v.height;
            info_.mpeg2 = m.video->codec_id == AV_CODEC_ID_MPEG2VIDEO;
            info_.fps_num = static_cast<u32>(rate.num);
            info_.fps_den = static_cast<u32>(rate.den);
        } else if (v.width != info_.width || v.height != info_.height ||
                   s64{rate.num} * info_.fps_den != s64{rate.den} * info_.fps_num) {
            fail("movie dimensions or frame rate changed at picture {}", v.index);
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
        info_ready_ = true;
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
    const auto decode_audio = [&](std::span<const u8> data) {
        if (!m.adx) {
            m.adx.emplace(data);
            if (m.adx->rate() != info_.audio_rate) fail("ADX and container sample rates disagree");
            data = data.subspan(m.adx->header_bytes());
        }
        AdxDecoder& adx = *m.adx;
        std::array<s16, AdxDecoder::kFrames * 2> pcm;
        while (!data.empty() && adx.position() < adx.length()) {
            if (data.size() < AdxDecoder::kBytes) fail("incomplete ADX group at sample {}", adx.position());
            const double time = static_cast<double>(adx.position()) / adx.rate();
            const u32 frames = adx.decode(data.first<AdxDecoder::kBytes>(), pcm);
            if (sink_) sink_->submit(pcm.data(), frames, adx.rate(), 2, time);
            data = data.subspan(AdxDecoder::kBytes);
        }
        // Bytes beyond the header's sample count are end markers and sector padding.
        audio_samples_ = adx.position();
        {
            std::lock_guard lock(mutex_);
            audio_seconds_ = static_cast<double>(adx.position()) / adx.rate();
        }
        wake_consumer_.notify_all();
    };
    bool alive = true;
    while (alive) {
        { std::lock_guard lock(mutex_); if (stopping_) return; }
        const int rc = av_read_frame(m.format, m.packet);
        if (m.read_context.failed) fail("read failed during movie playback");
        if (rc == AVERROR_EOF) {
            if (m.io->error != AVERROR_EOF) check(m.io->error, "read movie");
            break;
        }
        check(rc, "demux movie");
        if (m.packet->flags & AV_PKT_FLAG_CORRUPT) fail("corrupt movie packet in stream {}", m.packet->stream_index);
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
        } else if (m.packet->stream_index == m.audio_index) {
            decode_audio({m.packet->data, static_cast<size_t>(m.packet->size)});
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
        if (m.audio_index >= 0 && !m.adx) fail("missing ADX stream header");
        if (m.adx && m.adx->position() != m.adx->length())
            fail("ADX stream ended at sample {} of {}", m.adx->position(), m.adx->length());
    }
}

bool MovieDecoder::reach_frame(u64 index, VideoFrame* out, bool wait) {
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
        if (stopping_ || !wait) return false;
        wake_consumer_.wait(lock);
    }
}

double MovieDecoder::audio_reached(double seconds, bool wait) {
    std::unique_lock lock(mutex_);
    if (!info_ready_) return 0;
    if (!info_.audio_channels) return seconds;
    if (seconds > audio_wanted_) {
        audio_wanted_ = seconds;
        wake_worker_.notify_all(); // a worker waiting at `ahead_` goes on while the audio is short
    }
    // A stale worker_full_ (set before the consumer took a frame, or before the audio fell short) never counts: the
    // queue has room again then.
    if (wait) wake_consumer_.wait(lock, [&] {
        return audio_seconds_ >= seconds || finished_.load() || stopping_ || (worker_full_ && ready_.size() >= limit());
    });
    return audio_seconds_;
}

} // namespace p3fes::media
