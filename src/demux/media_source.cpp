#include "demux/media_source.hpp"

#include "core/logger.hpp"

#include <algorithm>
#include <string>

namespace koyuki::demux {

core::Result<MediaInfo> MediaSource::open(std::string_view utf8_path) {
    close();

    if (utf8_path.empty()) {
        return core::Error{core::ErrorCode::InvalidArgument, "empty media file path"};
    }

    const std::string path_str(utf8_path);
    AVFormatContext* raw_ctx = nullptr;
    int ret = avformat_open_input(&raw_ctx, path_str.c_str(), nullptr, nullptr);
    if (ret < 0) {
        return ffmpeg_error(ret, "avformat_open_input failed");
    }
    AVFormatContextPtr ctx(raw_ctx);

    ret = avformat_find_stream_info(ctx.get(), nullptr);
    if (ret < 0) {
        return ffmpeg_error(ret, "avformat_find_stream_info failed");
    }

    MediaInfo info{};
    info.path = path_str;
    if (ctx->duration != AV_NOPTS_VALUE && ctx->duration > 0) {
        info.duration_ns = ctx->duration * (1'000'000'000LL / AV_TIME_BASE);
    }

    info.video_stream_index = av_find_best_stream(ctx.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    info.audio_stream_index =
        av_find_best_stream(ctx.get(), AVMEDIA_TYPE_AUDIO, -1, info.video_stream_index, nullptr, 0);

    if (info.video_stream_index < 0 && info.audio_stream_index < 0) {
        return core::Error{core::ErrorCode::Unsupported, "no playable video or audio stream found"};
    }

    if (info.video_stream_index >= 0) {
        const AVStream* vs = ctx->streams[info.video_stream_index];
        info.width = vs->codecpar->width;
        info.height = vs->codecpar->height;
        const AVRational fr = av_guess_frame_rate(ctx.get(), const_cast<AVStream*>(vs), nullptr);
        if (fr.num > 0 && fr.den > 0) {
            info.fps = av_q2d(fr);
        }
        if (const char* name = avcodec_get_name(vs->codecpar->codec_id); name != nullptr) {
            info.video_codec = name;
        }
    }

    if (info.audio_stream_index >= 0) {
        const AVStream* as = ctx->streams[info.audio_stream_index];
        info.sample_rate = as->codecpar->sample_rate;
        info.channels = as->codecpar->ch_layout.nb_channels;
        if (const char* name = avcodec_get_name(as->codecpar->codec_id); name != nullptr) {
            info.audio_codec = name;
        }
    }

    fmt_ctx_ = std::move(ctx);
    info_ = std::move(info);
    seek_epoch_.store(0, std::memory_order_release);

    core::Logger::info("demux", "opened local media source");
    return info_;
}

void MediaSource::close() noexcept {
    fmt_ctx_.reset();
    info_ = MediaInfo{};
    seek_epoch_.store(0, std::memory_order_release);
}

core::Result<AVPacketPtr> MediaSource::read_packet() {
    if (!fmt_ctx_) {
        return core::Error{core::ErrorCode::NotInitialized, "MediaSource is not open"};
    }

    AVPacketPtr pkt = make_av_packet();
    if (!pkt) {
        return core::Error{core::ErrorCode::OutOfMemory, "av_packet_alloc failed"};
    }

    const int ret = av_read_frame(fmt_ctx_.get(), pkt.get());
    if (ret < 0) {
        return ffmpeg_error(ret, "av_read_frame failed");
    }

    return pkt;
}

core::Result<void> MediaSource::seek_ns(int64_t target_ns) {
    if (!fmt_ctx_) {
        return core::Error{core::ErrorCode::NotInitialized, "MediaSource is not open"};
    }

    const int64_t clamped_ns = std::max<int64_t>(0, target_ns);
    const int64_t target_av_time = clamped_ns / (1'000'000'000LL / AV_TIME_BASE);

    const int ret = av_seek_frame(fmt_ctx_.get(), -1, target_av_time, AVSEEK_FLAG_BACKWARD);
    if (ret < 0) {
        return ffmpeg_error(ret, "av_seek_frame failed");
    }

    seek_epoch_.fetch_add(1, std::memory_order_acq_rel);
    return core::Result<void>::ok();
}

const AVStream* MediaSource::video_stream() const noexcept {
    if (!fmt_ctx_ || info_.video_stream_index < 0) {
        return nullptr;
    }
    return fmt_ctx_->streams[info_.video_stream_index];
}

const AVStream* MediaSource::audio_stream() const noexcept {
    if (!fmt_ctx_ || info_.audio_stream_index < 0) {
        return nullptr;
    }
    return fmt_ctx_->streams[info_.audio_stream_index];
}

} // namespace koyuki::demux
