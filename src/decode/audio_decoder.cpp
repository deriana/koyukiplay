#include "decode/audio_decoder.hpp"

#include <algorithm>
#include <cmath>

namespace koyuki::decode {

core::Result<void> AudioDecoder::open(const AVStream* stream,
                                      int target_sample_rate,
                                      int target_channels) {
    close();

    if (stream == nullptr || stream->codecpar == nullptr) {
        return core::Error{core::ErrorCode::InvalidArgument, "null audio stream"};
    }
    if (target_sample_rate <= 0 || target_channels <= 0) {
        return core::Error{core::ErrorCode::InvalidArgument, "invalid target audio format"};
    }

    const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (codec == nullptr) {
        return core::Error{core::ErrorCode::Unsupported, "audio decoder not found"};
    }

    demux::AVCodecContextPtr ctx(avcodec_alloc_context3(codec));
    if (!ctx) {
        return core::Error{core::ErrorCode::OutOfMemory, "avcodec_alloc_context3 failed"};
    }

    int ret = avcodec_parameters_to_context(ctx.get(), stream->codecpar);
    if (ret < 0) {
        return demux::ffmpeg_error(ret, "avcodec_parameters_to_context failed for audio");
    }

    ret = avcodec_open2(ctx.get(), codec, nullptr);
    if (ret < 0) {
        return demux::ffmpeg_error(ret, "avcodec_open2 failed for audio");
    }

    demux::AVFramePtr frame = demux::make_av_frame();
    if (!frame) {
        return core::Error{core::ErrorCode::OutOfMemory, "av_frame_alloc failed for audio"};
    }

    codec_ctx_ = std::move(ctx);
    raw_frame_ = std::move(frame);
    time_base_ = stream->time_base;
    target_sample_rate_ = target_sample_rate;
    target_channels_ = target_channels;
    speed_ = 1.0;

    return rebuild_resampler();
}

void AudioDecoder::close() noexcept {
    swr_ctx_.reset();
    raw_frame_.reset();
    codec_ctx_.reset();
}

core::Result<void> AudioDecoder::rebuild_resampler() {
    if (!codec_ctx_) {
        return core::Error{core::ErrorCode::NotInitialized, "AudioDecoder is not open"};
    }

    AVChannelLayout out_layout{};
    av_channel_layout_default(&out_layout, target_channels_);

    AVChannelLayout in_layout{};
    if (codec_ctx_->ch_layout.nb_channels > 0) {
        av_channel_layout_copy(&in_layout, &codec_ctx_->ch_layout);
    } else {
        av_channel_layout_default(&in_layout, 2);
    }

    // Scaling the resampler output rate inversely with playback speed keeps DAC sample
    // consumption aligned with MediaClock::advance_samples(frames) at non-1.0x speeds.
    const int effective_out_rate =
        std::max(8000, static_cast<int>(std::llround(static_cast<double>(target_sample_rate_) / speed_)));

    SwrContext* raw_swr = nullptr;
    int ret = swr_alloc_set_opts2(&raw_swr,
                                  &out_layout,
                                  AV_SAMPLE_FMT_FLT,
                                  effective_out_rate,
                                  &in_layout,
                                  codec_ctx_->sample_fmt,
                                  codec_ctx_->sample_rate,
                                  0,
                                  nullptr);
    av_channel_layout_uninit(&out_layout);
    av_channel_layout_uninit(&in_layout);

    if (ret < 0 || raw_swr == nullptr) {
        return demux::ffmpeg_error(ret, "swr_alloc_set_opts2 failed");
    }

    demux::SwrContextPtr swr(raw_swr);
    ret = swr_init(swr.get());
    if (ret < 0) {
        return demux::ffmpeg_error(ret, "swr_init failed");
    }

    swr_ctx_ = std::move(swr);
    effective_speed_ =
        static_cast<double>(target_sample_rate_) / static_cast<double>(effective_out_rate);
    return core::Result<void>::ok();
}

core::Result<void> AudioDecoder::set_speed(double speed) {
    if (!std::isfinite(speed)) {
        return core::Result<void>::ok();
    }
    const double clamped = std::clamp(speed, 0.25, 4.0);
    if (std::abs(clamped - speed_) < 1e-4) {
        return core::Result<void>::ok();
    }
    speed_ = clamped;
    if (!codec_ctx_) {
        return core::Result<void>::ok();
    }
    return rebuild_resampler();
}

core::Result<bool> AudioDecoder::send_packet(const AVPacket* pkt) {
    if (!codec_ctx_) {
        return core::Error{core::ErrorCode::NotInitialized, "AudioDecoder is not open"};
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
    return demux::ffmpeg_error(ret, "avcodec_send_packet failed for audio");
}

core::Result<DecodeStatus> AudioDecoder::receive_pcm(std::vector<float>& out_interleaved,
                                                     int64_t& out_pts_ns) {
    if (!codec_ctx_ || !raw_frame_ || !swr_ctx_) {
        return core::Error{core::ErrorCode::NotInitialized, "AudioDecoder is not open"};
    }

    const int ret = avcodec_receive_frame(codec_ctx_.get(), raw_frame_.get());
    if (ret == AVERROR(EAGAIN)) {
        return DecodeStatus::NeedMoreData;
    }
    if (ret == AVERROR_EOF) {
        return DecodeStatus::EndOfStream;
    }
    if (ret < 0) {
        return demux::ffmpeg_error(ret, "avcodec_receive_frame failed for audio");
    }

    out_pts_ns = raw_frame_->best_effort_timestamp == AV_NOPTS_VALUE
                     ? demux::kNoPtsNs
                     : demux::pts_to_ns(raw_frame_->best_effort_timestamp, time_base_);

    const int max_out_frames = swr_get_out_samples(swr_ctx_.get(), raw_frame_->nb_samples);
    if (max_out_frames <= 0) {
        out_interleaved.clear();
        av_frame_unref(raw_frame_.get());
        return DecodeStatus::FrameReady;
    }

    out_interleaved.resize(static_cast<size_t>(max_out_frames) * static_cast<size_t>(target_channels_));
    auto* dst_ptr = reinterpret_cast<uint8_t*>(out_interleaved.data());
    uint8_t* dst_planes[1] = {dst_ptr};

    const int converted = swr_convert(swr_ctx_.get(),
                                      dst_planes,
                                      max_out_frames,
                                      const_cast<const uint8_t**>(raw_frame_->extended_data),
                                      raw_frame_->nb_samples);
    av_frame_unref(raw_frame_.get());

    if (converted < 0) {
        out_interleaved.clear();
        return demux::ffmpeg_error(converted, "swr_convert failed");
    }

    out_interleaved.resize(static_cast<size_t>(converted) * static_cast<size_t>(target_channels_));
    return DecodeStatus::FrameReady;
}

void AudioDecoder::flush() noexcept {
    if (codec_ctx_) {
        avcodec_flush_buffers(codec_ctx_.get());
    }
    if (swr_ctx_) {
        swr_init(swr_ctx_.get());
    }
}

} // namespace koyuki::decode
