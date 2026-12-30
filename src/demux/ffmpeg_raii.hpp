#pragma once

#include "core/result.hpp"

#include <cstdint>
#include <limits>
#include <memory>
#include <string_view>

extern "C" {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4244) // FFmpeg headers contain narrowing casts in inline helpers
#endif
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/imgutils.h>
#include <libavutil/mathematics.h>
#include <libavutil/pixdesc.h>
#include <libavutil/pixfmt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
}

namespace koyuki::demux {

struct AVFormatContextDeleter {
    void operator()(AVFormatContext* ctx) const noexcept {
        if (ctx != nullptr) {
            avformat_close_input(&ctx);
        }
    }
};

struct AVCodecContextDeleter {
    void operator()(AVCodecContext* ctx) const noexcept {
        if (ctx != nullptr) {
            avcodec_free_context(&ctx);
        }
    }
};

struct AVFrameDeleter {
    void operator()(AVFrame* frame) const noexcept {
        if (frame != nullptr) {
            av_frame_free(&frame);
        }
    }
};

struct AVPacketDeleter {
    void operator()(AVPacket* pkt) const noexcept {
        if (pkt != nullptr) {
            av_packet_free(&pkt);
        }
    }
};

struct SwrContextDeleter {
    void operator()(SwrContext* ctx) const noexcept {
        if (ctx != nullptr) {
            swr_free(&ctx);
        }
    }
};

struct SwsContextDeleter {
    void operator()(SwsContext* ctx) const noexcept {
        if (ctx != nullptr) {
            sws_freeContext(ctx);
        }
    }
};

using AVFormatContextPtr = std::unique_ptr<AVFormatContext, AVFormatContextDeleter>;
using AVCodecContextPtr = std::unique_ptr<AVCodecContext, AVCodecContextDeleter>;
using AVFramePtr = std::unique_ptr<AVFrame, AVFrameDeleter>;
using AVPacketPtr = std::unique_ptr<AVPacket, AVPacketDeleter>;
using SwrContextPtr = std::unique_ptr<SwrContext, SwrContextDeleter>;
using SwsContextPtr = std::unique_ptr<SwsContext, SwsContextDeleter>;

[[nodiscard]] inline AVPacketPtr make_av_packet() noexcept {
    return AVPacketPtr(av_packet_alloc());
}

[[nodiscard]] inline AVFramePtr make_av_frame() noexcept {
    return AVFramePtr(av_frame_alloc());
}

[[nodiscard]] inline core::Error ffmpeg_error(int errnum, std::string_view message) noexcept {
    core::ErrorCode code = core::ErrorCode::InternalError;
    if (errnum == AVERROR_EOF) {
        code = core::ErrorCode::EndOfFile;
    } else if (errnum == AVERROR(ENOMEM)) {
        code = core::ErrorCode::OutOfMemory;
    } else if (errnum == AVERROR(EINVAL)) {
        code = core::ErrorCode::InvalidArgument;
    } else if (errnum == AVERROR(ENOENT) || errnum == AVERROR(EIO)) {
        code = core::ErrorCode::IoError;
    } else if (errnum == AVERROR_DECODER_NOT_FOUND || errnum == AVERROR_DEMUXER_NOT_FOUND) {
        code = core::ErrorCode::Unsupported;
    }
    return core::Error{code, message, static_cast<int32_t>(errnum)};
}

// Marks a missing timestamp or "no limit" where 0 would be a valid media time.
inline constexpr int64_t kNoPtsNs = std::numeric_limits<int64_t>::min();

[[nodiscard]] inline int64_t pts_to_ns(int64_t pts, AVRational time_base) noexcept {
    if (pts == AV_NOPTS_VALUE || time_base.den <= 0 || time_base.num <= 0) {
        return 0;
    }
    constexpr AVRational kNsTimeBase{1, 1'000'000'000};
    return av_rescale_q(pts, time_base, kNsTimeBase);
}

[[nodiscard]] inline int64_t ns_to_pts(int64_t ns, AVRational time_base) noexcept {
    if (time_base.den <= 0 || time_base.num <= 0) {
        return 0;
    }
    constexpr AVRational kNsTimeBase{1, 1'000'000'000};
    return av_rescale_q(ns, kNsTimeBase, time_base);
}

} // namespace koyuki::demux
