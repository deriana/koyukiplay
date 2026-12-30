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

    // Frames that end at or before `target_ns` are decoded but not returned, which turns a
    // keyframe seek into an exact one. Pass demux::kNoPtsNs to return every frame.
    void set_discard_before_ns(int64_t target_ns) noexcept { discard_before_ns_ = target_ns; }

    // Applies from the next received frame on. Call from the decoding thread.
    void set_prefer_zero_copy(bool prefer) noexcept { prefer_zero_copy_ = prefer; }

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

    [[nodiscard]] bool ends_before_target(int64_t pts, int64_t duration) const noexcept;

    AVRational time_base_{0, 1};
    AVRational stream_sample_aspect_{0, 1};
    int64_t nominal_frame_ns_{0};
    int64_t discard_before_ns_{demux::kNoPtsNs};
    int sws_src_w_{0};
    int sws_src_h_{0};
    AVPixelFormat sws_src_fmt_{AV_PIX_FMT_NONE};
    bool sws_src_full_range_{false};
};

} // namespace koyuki::decode
