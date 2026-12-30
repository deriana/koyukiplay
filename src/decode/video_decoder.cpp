#include "decode/video_decoder.hpp"

#include "core/logger.hpp"

#include <algorithm>
#include <cstring>

namespace koyuki::decode {

namespace {

[[nodiscard]] bool is_h264_hi10p(const AVCodecParameters* par) noexcept {
    if (par == nullptr || par->codec_id != AV_CODEC_ID_H264) {
        return false;
    }
    if (par->bits_per_raw_sample > 8) {
        return true;
    }
    const auto pix_fmt = static_cast<AVPixelFormat>(par->format);
    if (pix_fmt == AV_PIX_FMT_YUV420P10LE || pix_fmt == AV_PIX_FMT_YUV420P10BE ||
        pix_fmt == AV_PIX_FMT_YUV422P10LE || pix_fmt == AV_PIX_FMT_YUV444P10LE) {
        return true;
    }
    return par->profile == AV_PROFILE_H264_HIGH_10 ||
           par->profile == AV_PROFILE_H264_HIGH_10_INTRA;
}

[[nodiscard]] ColorSpace map_color_space(AVColorSpace cs, int height) noexcept {
    switch (cs) {
        case AVCOL_SPC_BT2020_NCL:
        case AVCOL_SPC_BT2020_CL:
            return ColorSpace::BT2020;
        case AVCOL_SPC_SMPTE170M:
        case AVCOL_SPC_BT470BG:
            return ColorSpace::BT601;
        case AVCOL_SPC_BT709:
            return ColorSpace::BT709;
        default:
            return height >= 720 ? ColorSpace::BT709 : ColorSpace::BT601;
    }
}

[[nodiscard]] ColorTransfer map_color_transfer(AVColorTransferCharacteristic trc) noexcept {
    switch (trc) {
        case AVCOL_TRC_SMPTE2084:
            return ColorTransfer::PQ;
        case AVCOL_TRC_ARIB_STD_B67:
            return ColorTransfer::HLG;
        default:
            return ColorTransfer::SDR;
    }
}

[[nodiscard]] ColorRange map_color_range(const AVFrame& frame) noexcept {
    switch (static_cast<AVPixelFormat>(frame.format)) {
        case AV_PIX_FMT_YUVJ420P:
        case AV_PIX_FMT_YUVJ422P:
        case AV_PIX_FMT_YUVJ440P:
        case AV_PIX_FMT_YUVJ444P:
            return ColorRange::Full;
        default:
            return frame.color_range == AVCOL_RANGE_JPEG ? ColorRange::Full : ColorRange::Limited;
    }
}

[[nodiscard]] int sws_colorspace_id(ColorSpace cs) noexcept {
    switch (cs) {
        case ColorSpace::BT2020:
            return SWS_CS_BT2020;
        case ColorSpace::BT601:
            return SWS_CS_ITU601;
        case ColorSpace::BT709:
            break;
    }
    return SWS_CS_ITU709;
}

void copy_plane_rows(uint8_t* dst,
                     int dst_stride,
                     const uint8_t* src,
                     int src_stride,
                     int row_bytes,
                     int rows) noexcept {
    for (int r = 0; r < rows; ++r) {
        std::memcpy(dst + static_cast<size_t>(r) * static_cast<size_t>(dst_stride),
                    src + static_cast<size_t>(r) * static_cast<size_t>(src_stride),
                    static_cast<size_t>(row_bytes));
    }
}

} // namespace

AVPixelFormat VideoDecoder::select_hw_format(AVCodecContext* ctx,
                                             const AVPixelFormat* pix_fmts) noexcept {
    auto* self = static_cast<VideoDecoder*>(ctx->opaque);
    const AVPixelFormat desired = self != nullptr ? self->target_hw_pix_fmt_ : AV_PIX_FMT_NONE;

    for (const AVPixelFormat* p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p) {
        if (*p == desired) {
            if (self != nullptr) {
                self->hw_active_ = true;
            }
            return *p;
        }
    }

    // Hardware decode rejected this stream/profile; fall back gracefully to software decode.
    if (self != nullptr) {
        self->hw_active_ = false;
        self->zero_copy_active_ = false;
    }
    // The first entry can be another hardware format, which would need its own device.
    for (const AVPixelFormat* p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p) {
        const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(*p);
        if (desc != nullptr && (desc->flags & AV_PIX_FMT_FLAG_HWACCEL) == 0) {
            return *p;
        }
    }
    return AV_PIX_FMT_NONE;
}

core::Result<void> VideoDecoder::open(const AVStream* stream,
                                      HwContext* hw_ctx,
                                      bool prefer_zero_copy) {
    close();

    if (stream == nullptr || stream->codecpar == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "null video stream"};
    }

    prefer_zero_copy_ = prefer_zero_copy;

    // Modern GPUs do not support H.264 10-bit (Hi10P) HW decode; go directly to multi-thread SW.
    const bool try_hw = hw_ctx != nullptr && hw_ctx->is_valid() && !is_h264_hi10p(stream->codecpar);

    if (try_hw) {
        auto hw_res = open_internal(stream, hw_ctx, true);
        if (hw_res.is_ok()) {
            return hw_res;
        }
        core::Logger::warn("decode.video", "HW video decoder init failed; falling back to SW");
    } else if (is_h264_hi10p(stream->codecpar)) {
        core::Logger::info("decode.video", "detected H.264 Hi10P; using multi-thread SW 10-bit path");
    }

    return open_internal(stream, nullptr, false);
}

core::Result<void> VideoDecoder::open_internal(const AVStream* stream,
                                               HwContext* hw_ctx,
                                               bool enable_hw) {
    const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (codec == nullptr) {
        return core::Error{core::ErrorCode::Unsupported, "video decoder not found"};
    }

    demux::AVCodecContextPtr ctx(avcodec_alloc_context3(codec));
    if (!ctx) {
        return core::Error{core::ErrorCode::OutOfMemory, "avcodec_alloc_context3 failed"};
    }

    int ret = avcodec_parameters_to_context(ctx.get(), stream->codecpar);
    if (ret < 0) {
        return demux::ffmpeg_error(ret, "avcodec_parameters_to_context failed");
    }

    ctx->thread_count = 0;
    ctx->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;

    if (enable_hw && hw_ctx != nullptr && hw_ctx->device_ref() != nullptr) {
        target_hw_pix_fmt_ = hw_ctx->hw_pixel_format();
        ctx->hw_device_ctx = av_buffer_ref(hw_ctx->device_ref());
        ctx->opaque = this;
        ctx->get_format = &VideoDecoder::select_hw_format;
        hw_ctx_ = hw_ctx;
    } else {
        target_hw_pix_fmt_ = AV_PIX_FMT_NONE;
        hw_ctx_ = nullptr;
    }

    ret = avcodec_open2(ctx.get(), codec, nullptr);
    if (ret < 0) {
        return demux::ffmpeg_error(ret, "avcodec_open2 failed for video");
    }

    demux::AVFramePtr frame = demux::make_av_frame();
    demux::AVFramePtr xfer = demux::make_av_frame();
    if (!frame || !xfer) {
        return core::Error{core::ErrorCode::OutOfMemory, "av_frame_alloc failed"};
    }

    codec_ctx_ = std::move(ctx);
    raw_frame_ = std::move(frame);
    transfer_frame_ = std::move(xfer);
    time_base_ = stream->time_base;
    stream_sample_aspect_ = stream->sample_aspect_ratio.num > 0
                                ? stream->sample_aspect_ratio
                                : stream->codecpar->sample_aspect_ratio;
    nominal_frame_ns_ = stream->avg_frame_rate.num > 0 && stream->avg_frame_rate.den > 0
                            ? static_cast<int64_t>(1e9 / av_q2d(stream->avg_frame_rate))
                            : 0;
    discard_before_ns_ = demux::kNoPtsNs;
    hw_active_ = enable_hw;
    zero_copy_active_ = false;
    return core::Result<void>::ok();
}

void VideoDecoder::close() noexcept {
    sws_ctx_.reset();
    transfer_frame_.reset();
    raw_frame_.reset();
    codec_ctx_.reset();
    hw_ctx_ = nullptr;
    target_hw_pix_fmt_ = AV_PIX_FMT_NONE;
    hw_active_ = false;
    zero_copy_active_ = false;
    sws_src_w_ = 0;
    sws_src_h_ = 0;
    sws_src_fmt_ = AV_PIX_FMT_NONE;
}

core::Result<bool> VideoDecoder::send_packet(const AVPacket* pkt) {
    if (!codec_ctx_) {
        return core::Error{core::ErrorCode::NotInitialized, "VideoDecoder is not open"};
    }

    // Frames nobody references need not be decoded at all while catching up to a seek target.
    codec_ctx_->skip_frame = (pkt != nullptr && ends_before_target(pkt->pts, pkt->duration))
                                 ? AVDISCARD_NONREF
                                 : AVDISCARD_DEFAULT;

    const int ret = avcodec_send_packet(codec_ctx_.get(), pkt);
    if (ret == 0) {
        return true;
    }
    if (ret == AVERROR(EAGAIN)) {
        return false;
    }
    if (ret == AVERROR_EOF) {
        return true;
    }
    return demux::ffmpeg_error(ret, "avcodec_send_packet failed for video");
}

bool VideoDecoder::ends_before_target(int64_t pts, int64_t duration) const noexcept {
    if (discard_before_ns_ == demux::kNoPtsNs || pts == AV_NOPTS_VALUE) {
        return false;
    }
    const int64_t length_ns =
        duration > 0 ? demux::pts_to_ns(duration, time_base_) : nominal_frame_ns_;
    return demux::pts_to_ns(pts, time_base_) + std::max<int64_t>(length_ns, 1) <=
           discard_before_ns_;
}

core::Result<DecodeStatus> VideoDecoder::receive_frame(VideoFrame& out_frame,
                                                       uint64_t seek_epoch,
                                                       uint32_t pool_slot_index) {
    if (!codec_ctx_ || !raw_frame_) {
        return core::Error{core::ErrorCode::NotInitialized, "VideoDecoder is not open"};
    }

    int ret = avcodec_receive_frame(codec_ctx_.get(), raw_frame_.get());
    while (ret == 0 &&
           ends_before_target(raw_frame_->best_effort_timestamp, raw_frame_->duration)) {
        av_frame_unref(raw_frame_.get());
        ret = avcodec_receive_frame(codec_ctx_.get(), raw_frame_.get());
    }
    if (ret == AVERROR(EAGAIN)) {
        return DecodeStatus::NeedMoreData;
    }
    if (ret == AVERROR_EOF) {
        return DecodeStatus::EndOfStream;
    }
    if (ret < 0) {
        return demux::ffmpeg_error(ret, "avcodec_receive_frame failed for video");
    }

    const int64_t raw_pts = raw_frame_->best_effort_timestamp;
    out_frame.pts_ns = demux::pts_to_ns(raw_pts, time_base_);
    out_frame.duration_ns =
        raw_frame_->duration > 0 ? demux::pts_to_ns(raw_frame_->duration, time_base_) : 0;
    out_frame.seek_epoch = seek_epoch;
    out_frame.color_space = map_color_space(raw_frame_->colorspace, raw_frame_->height);
    out_frame.color_transfer = map_color_transfer(raw_frame_->color_trc);
    out_frame.color_range = map_color_range(*raw_frame_);
    // The container overrides the bitstream, as in FFmpeg's own tools.
    const AVRational sar =
        stream_sample_aspect_.num > 0 ? stream_sample_aspect_ : raw_frame_->sample_aspect_ratio;
    out_frame.sample_aspect =
        sar.num > 0 && sar.den > 0 ? static_cast<float>(av_q2d(sar)) : 1.0f;

    const auto src_fmt = static_cast<AVPixelFormat>(raw_frame_->format);
    const bool is_hw_frame = (src_fmt == AV_PIX_FMT_D3D11 || src_fmt == AV_PIX_FMT_VAAPI);
    hw_active_ = is_hw_frame;
    out_frame.hw_decoded = is_hw_frame;

    if (is_hw_frame) {
        if (prefer_zero_copy_ && hw_ctx_ != nullptr && src_fmt == AV_PIX_FMT_D3D11 &&
            hw_ctx_->export_d3d11_frame(raw_frame_.get(), pool_slot_index, out_frame)) {
            zero_copy_active_ = true;
            av_frame_unref(raw_frame_.get());
            return DecodeStatus::FrameReady;
        }

        // Safe HW-to-CPU fallback preserving native NV12/P010 planes for GPU compute conversion.
        zero_copy_active_ = false;
        av_frame_unref(transfer_frame_.get());
        const int xfer_ret = av_hwframe_transfer_data(transfer_frame_.get(), raw_frame_.get(), 0);
        av_frame_unref(raw_frame_.get());
        if (xfer_ret < 0) {
            return demux::ffmpeg_error(xfer_ret, "av_hwframe_transfer_data failed");
        }
        auto copy_res = copy_sw_frame(transfer_frame_.get(), out_frame);
        av_frame_unref(transfer_frame_.get());
        if (copy_res.is_err()) {
            return copy_res.error();
        }
        out_frame.hw_decoded = true;
        return DecodeStatus::FrameReady;
    }

    zero_copy_active_ = false;
    auto copy_res = copy_sw_frame(raw_frame_.get(), out_frame);
    av_frame_unref(raw_frame_.get());
    if (copy_res.is_err()) {
        return copy_res.error();
    }
    return DecodeStatus::FrameReady;
}

core::Result<void> VideoDecoder::copy_sw_frame(const AVFrame* src, VideoFrame& out_frame) noexcept {
    const int w = src->width;
    const int h = src->height;
    const int cw = (w + 1) / 2;
    const int ch = (h + 1) / 2;
    const auto fmt = static_cast<AVPixelFormat>(src->format);

    if (fmt == AV_PIX_FMT_YUV420P || fmt == AV_PIX_FMT_YUVJ420P) {
        out_frame.ensure_yuv420p8(w, h);
        copy_plane_rows(out_frame.y_plane(), out_frame.y_stride, src->data[0], src->linesize[0], w, h);
        copy_plane_rows(out_frame.u_plane(), out_frame.u_stride, src->data[1], src->linesize[1], cw, ch);
        copy_plane_rows(out_frame.v_plane(), out_frame.v_stride, src->data[2], src->linesize[2], cw, ch);
        return core::Result<void>::ok();
    }

    if (fmt == AV_PIX_FMT_YUV420P10LE) {
        // Upload native 10-bit Hi10P planes directly to GPU (no CPU bit-depth reduction or color conv).
        out_frame.ensure_yuv420p10(w, h);
        copy_plane_rows(
            out_frame.y_plane(), out_frame.y_stride, src->data[0], src->linesize[0], w * 2, h);
        copy_plane_rows(
            out_frame.u_plane(), out_frame.u_stride, src->data[1], src->linesize[1], cw * 2, ch);
        copy_plane_rows(
            out_frame.v_plane(), out_frame.v_stride, src->data[2], src->linesize[2], cw * 2, ch);
        return core::Result<void>::ok();
    }

    if (fmt == AV_PIX_FMT_NV12) {
        out_frame.ensure_nv12(w, h);
        copy_plane_rows(out_frame.y_plane(), out_frame.y_stride, src->data[0], src->linesize[0], w, h);
        copy_plane_rows(
            out_frame.u_plane(), out_frame.u_stride, src->data[1], src->linesize[1], cw * 2, ch);
        return core::Result<void>::ok();
    }

    if (fmt == AV_PIX_FMT_P010LE) {
        out_frame.ensure_p010(w, h);
        copy_plane_rows(
            out_frame.y_plane(), out_frame.y_stride, src->data[0], src->linesize[0], w * 2, h);
        copy_plane_rows(
            out_frame.u_plane(), out_frame.u_stride, src->data[1], src->linesize[1], cw * 4, ch);
        return core::Result<void>::ok();
    }

    // Fallback for uncommon formats (e.g. YUV444P, GBRP) -> YUV420P8.
    out_frame.ensure_yuv420p8(w, h);
    const bool full_range = out_frame.color_range == ColorRange::Full;
    if (!sws_ctx_ || sws_src_w_ != w || sws_src_h_ != h || sws_src_fmt_ != fmt ||
        sws_src_full_range_ != full_range) {
        sws_ctx_.reset(sws_getContext(
            w, h, fmt, w, h, AV_PIX_FMT_YUV420P, SWS_BILINEAR, nullptr, nullptr, nullptr));
        if (!sws_ctx_) {
            return core::Error{core::ErrorCode::DecodeError, "sws_getContext failed"};
        }
        // Without explicit details swscale assumes BT.601 and guesses the range from the format.
        const int* coefficients = sws_getCoefficients(sws_colorspace_id(out_frame.color_space));
        (void)sws_setColorspaceDetails(
            sws_ctx_.get(), coefficients, full_range ? 1 : 0, coefficients, 0, 0, 1 << 16, 1 << 16);
        sws_src_w_ = w;
        sws_src_h_ = h;
        sws_src_fmt_ = fmt;
        sws_src_full_range_ = full_range;
    }

    uint8_t* dst_data[4] = {out_frame.y_plane(), out_frame.u_plane(), out_frame.v_plane(), nullptr};
    int dst_linesize[4] = {out_frame.y_stride, out_frame.u_stride, out_frame.v_stride, 0};
    sws_scale(sws_ctx_.get(), src->data, src->linesize, 0, h, dst_data, dst_linesize);
    out_frame.color_range = ColorRange::Limited;
    return core::Result<void>::ok();
}

void VideoDecoder::flush() noexcept {
    if (codec_ctx_) {
        avcodec_flush_buffers(codec_ctx_.get());
    }
}

} // namespace koyuki::decode
