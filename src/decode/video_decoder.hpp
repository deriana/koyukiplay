#pragma once

#include "core/result.hpp"
#include "decode/hw_context.hpp"
#include "decode/video_frame.hpp"
#include "demux/ffmpeg_raii.hpp"

#include <cstdint>

namespace koyuki::decode {

// Video decoder supporting zero-copy HW decode (D3D11VA / VA-API) with automatic fallback
// to multi-threaded software decode (including native 10-bit Hi10P YUV420P10 -> GPU upload).
class VideoDecoder {
public:
    VideoDecoder() noexcept = default;
    ~VideoDecoder() noexcept = default;

    VideoDecoder(const VideoDecoder&) = delete;
    VideoDecoder& operator=(const VideoDecoder&) = delete;

    [[nodiscard]] core::Result<void> open(const AVStream* stream,
                                          HwContext* hw_ctx = nullptr,
                                          bool prefer_zero_copy = true);
    void close() noexcept;

    [[nodiscard]] core::Result<bool> send_packet(const AVPacket* pkt);
    [[nodiscard]] core::Result<DecodeStatus> receive_frame(VideoFrame& out_frame,
                                                           uint64_t seek_epoch,
                                                           uint32_t pool_slot_index = 0);

    void flush() noexcept;

    [[nodiscard]] bool is_open() const noexcept { return codec_ctx_ != nullptr; }
    [[nodiscard]] bool is_hw_active() const noexcept { return hw_active_; }
    [[nodiscard]] bool is_zero_copy_active() const noexcept { return zero_copy_active_; }
    [[nodiscard]] int width() const noexcept { return codec_ctx_ ? codec_ctx_->width : 0; }
    [[nodiscard]] int height() const noexcept { return codec_ctx_ ? codec_ctx_->height : 0; }

private:
    static AVPixelFormat select_hw_format(AVCodecContext* ctx,
                                          const AVPixelFormat* pix_fmts) noexcept;

    [[nodiscard]] core::Result<void> open_internal(const AVStream* stream,
                                                   HwContext* hw_ctx,
                                                   bool enable_hw);
    [[nodiscard]] core::Result<void> copy_sw_frame(const AVFrame* src,
                                                   VideoFrame& out_frame) noexcept;

    demux::AVCodecContextPtr codec_ctx_{};
    demux::AVFramePtr raw_frame_{};
    demux::AVFramePtr transfer_frame_{};
    demux::SwsContextPtr sws_ctx_{};

    HwContext* hw_ctx_{nullptr};
    AVPixelFormat target_hw_pix_fmt_{AV_PIX_FMT_NONE};
    bool prefer_zero_copy_{true};
    bool hw_active_{false};
    bool zero_copy_active_{false};

    AVRational time_base_{0, 1};
    int sws_src_w_{0};
    int sws_src_h_{0};
    AVPixelFormat sws_src_fmt_{AV_PIX_FMT_NONE};
};

} // namespace koyuki::decode
