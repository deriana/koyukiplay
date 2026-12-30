#include "decode/video_decoder.hpp"

#include <algorithm>
#include <cstring>

namespace koyuki::decode {

core::Result<void> VideoDecoder::open(const AVStream* stream) {
    close();

    if (stream == nullptr || stream->codecpar == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "null video stream"};
    }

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

    // Frame-level + slice-level multithreading keeps 1080p HEVC/H.264/Hi10P SW decode smooth.
    ctx->thread_count = 0;
    ctx->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;

    ret = avcodec_open2(ctx.get(), codec, nullptr);
    if (ret < 0) {
        return demux::ffmpeg_error(ret, "avcodec_open2 failed for video");
    }

    demux::AVFramePtr frame = demux::make_av_frame();
    if (!frame) {
        return core::Error{core::ErrorCode::OutOfMemory, "av_frame_alloc failed"};
    }

    codec_ctx_ = std::move(ctx);
    raw_frame_ = std::move(frame);
    time_base_ = stream->time_base;
    return core::Result<void>::ok();
}

void VideoDecoder::close() noexcept {
    sws_ctx_.reset();
    raw_frame_.reset();
    codec_ctx_.reset();
    sws_src_w_ = 0;
    sws_src_h_ = 0;
    sws_src_fmt_ = AV_PIX_FMT_NONE;
}

core::Result<bool> VideoDecoder::send_packet(const AVPacket* pkt) {
    if (!codec_ctx_) {
        return core::Error{core::ErrorCode::NotInitialized, "VideoDecoder is not open"};
    }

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

core::Result<DecodeStatus> VideoDecoder::receive_frame(VideoFrame& out_frame, uint64_t seek_epoch) {
    if (!codec_ctx_ || !raw_frame_) {
        return core::Error{core::ErrorCode::NotInitialized, "VideoDecoder is not open"};
    }

    const int ret = avcodec_receive_frame(codec_ctx_.get(), raw_frame_.get());
    if (ret == AVERROR(EAGAIN)) {
        return DecodeStatus::NeedMoreData;
    }
    if (ret == AVERROR_EOF) {
        return DecodeStatus::EndOfStream;
    }
    if (ret < 0) {
        return demux::ffmpeg_error(ret, "avcodec_receive_frame failed for video");
    }

    const int w = raw_frame_->width;
    const int h = raw_frame_->height;
    out_frame.ensure_yuv420p(w, h);

    const int64_t raw_pts = raw_frame_->best_effort_timestamp;
    out_frame.pts_ns = demux::pts_to_ns(raw_pts, time_base_);
    out_frame.duration_ns =
        raw_frame_->duration > 0 ? demux::pts_to_ns(raw_frame_->duration, time_base_) : 0;
    out_frame.seek_epoch = seek_epoch;

    const auto src_fmt = static_cast<AVPixelFormat>(raw_frame_->format);
    if (src_fmt == AV_PIX_FMT_YUV420P) {
        const int chroma_w = (w + 1) / 2;
        const int chroma_h = (h + 1) / 2;

        uint8_t* dst_y = out_frame.y_plane();
        for (int row = 0; row < h; ++row) {
            std::memcpy(dst_y + static_cast<size_t>(row) * static_cast<size_t>(out_frame.y_stride),
                        raw_frame_->data[0] +
                            static_cast<size_t>(row) * static_cast<size_t>(raw_frame_->linesize[0]),
                        static_cast<size_t>(w));
        }
        uint8_t* dst_u = out_frame.u_plane();
        uint8_t* dst_v = out_frame.v_plane();
        for (int row = 0; row < chroma_h; ++row) {
            std::memcpy(dst_u + static_cast<size_t>(row) * static_cast<size_t>(out_frame.u_stride),
                        raw_frame_->data[1] +
                            static_cast<size_t>(row) * static_cast<size_t>(raw_frame_->linesize[1]),
                        static_cast<size_t>(chroma_w));
            std::memcpy(dst_v + static_cast<size_t>(row) * static_cast<size_t>(out_frame.v_stride),
                        raw_frame_->data[2] +
                            static_cast<size_t>(row) * static_cast<size_t>(raw_frame_->linesize[2]),
                        static_cast<size_t>(chroma_w));
        }
    } else {
        if (!sws_ctx_ || sws_src_w_ != w || sws_src_h_ != h || sws_src_fmt_ != src_fmt) {
            sws_ctx_.reset(sws_getContext(w,
                                          h,
                                          src_fmt,
                                          w,
                                          h,
                                          AV_PIX_FMT_YUV420P,
                                          SWS_BILINEAR,
                                          nullptr,
                                          nullptr,
                                          nullptr));
            if (!sws_ctx_) {
                av_frame_unref(raw_frame_.get());
                return core::Error{core::ErrorCode::DecodeError, "sws_getContext failed"};
            }
            sws_src_w_ = w;
            sws_src_h_ = h;
            sws_src_fmt_ = src_fmt;
        }

        uint8_t* dst_data[4] = {out_frame.y_plane(), out_frame.u_plane(), out_frame.v_plane(), nullptr};
        int dst_linesize[4] = {out_frame.y_stride, out_frame.u_stride, out_frame.v_stride, 0};
        sws_scale(sws_ctx_.get(), raw_frame_->data, raw_frame_->linesize, 0, h, dst_data, dst_linesize);
    }

    av_frame_unref(raw_frame_.get());
    return DecodeStatus::FrameReady;
}

void VideoDecoder::flush() noexcept {
    if (codec_ctx_) {
        avcodec_flush_buffers(codec_ctx_.get());
    }
}

} // namespace koyuki::decode
