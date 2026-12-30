#pragma once

#include "core/result.hpp"
#include "decode/video_frame.hpp"
#include "demux/ffmpeg_raii.hpp"

#include <cstdint>
#include <vector>

namespace koyuki::decode {

// FFmpeg audio decoder + SwrContext resampler normalizing arbitrary channel layouts/formats
// (including 5.1/7.1 downmix) to interleaved float32 stereo PCM.
class AudioDecoder {
public:
    AudioDecoder() noexcept = default;
    ~AudioDecoder() noexcept = default;

    AudioDecoder(const AudioDecoder&) = delete;
    AudioDecoder& operator=(const AudioDecoder&) = delete;

    [[nodiscard]] core::Result<void> open(const AVStream* stream,
                                          int target_sample_rate = 48000,
                                          int target_channels = 2);
    void close() noexcept;

    [[nodiscard]] core::Result<void> set_speed(double speed);

    [[nodiscard]] core::Result<bool> send_packet(const AVPacket* pkt);
    [[nodiscard]] core::Result<DecodeStatus> receive_pcm(std::vector<float>& out_interleaved,
                                                         int64_t& out_pts_ns);

    void flush() noexcept;

    // Media seconds covered by one second of output PCM. Differs slightly from the requested
    // speed because the resampler needs an integer output rate.
    [[nodiscard]] double effective_speed() const noexcept { return effective_speed_; }

    [[nodiscard]] bool is_open() const noexcept { return codec_ctx_ != nullptr; }
    [[nodiscard]] int target_sample_rate() const noexcept { return target_sample_rate_; }
    [[nodiscard]] int target_channels() const noexcept { return target_channels_; }

private:
    [[nodiscard]] core::Result<void> rebuild_resampler();

    demux::AVCodecContextPtr codec_ctx_{};
    demux::AVFramePtr raw_frame_{};
    demux::SwrContextPtr swr_ctx_{};

    AVRational time_base_{0, 1};
    int target_sample_rate_{48000};
    int target_channels_{2};
    double speed_{1.0};
    double effective_speed_{1.0};
};

} // namespace koyuki::decode
