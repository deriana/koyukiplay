#pragma once

#include "core/result.hpp"
#include "decode/video_frame.hpp"
#include "demux/ffmpeg_raii.hpp"

#include <cstdint>

namespace koyuki::decode {

// Multi-threaded FFmpeg software video decoder writing planar YUV420P into FramePool slots.
class VideoDecoder {
public:
    VideoDecoder() noexcept = default;
    ~VideoDecoder() noexcept = default;

    VideoDecoder(const VideoDecoder&) = delete;
    VideoDecoder& operator=(const VideoDecoder&) = delete;

    [[nodiscard]] core::Result<void> open(const AVStream* stream);
    void close() noexcept;

    // Sends a compressed packet (or nullptr to initiate EOF drain).
    // Returns true if accepted, false if decoder input buffer is full (EAGAIN; drain frames first).
    [[nodiscard]] core::Result<bool> send_packet(const AVPacket* pkt);

    // Receives the next decoded frame into out_frame.
    [[nodiscard]] core::Result<DecodeStatus> receive_frame(VideoFrame& out_frame,
                                                           uint64_t seek_epoch);

    void flush() noexcept;

    [[nodiscard]] bool is_open() const noexcept { return codec_ctx_ != nullptr; }
    [[nodiscard]] int width() const noexcept { return codec_ctx_ ? codec_ctx_->width : 0; }
    [[nodiscard]] int height() const noexcept { return codec_ctx_ ? codec_ctx_->height : 0; }

private:
    demux::AVCodecContextPtr codec_ctx_{};
    demux::AVFramePtr raw_frame_{};
    demux::SwsContextPtr sws_ctx_{};

    AVRational time_base_{0, 1};
    int sws_src_w_{0};
    int sws_src_h_{0};
    AVPixelFormat sws_src_fmt_{AV_PIX_FMT_NONE};
};

} // namespace koyuki::decode
