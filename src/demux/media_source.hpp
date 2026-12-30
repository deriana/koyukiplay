#pragma once

#include "core/result.hpp"
#include "demux/ffmpeg_raii.hpp"

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>

namespace koyuki::demux {

struct MediaInfo {
    std::string path{};
    int64_t duration_ns{0};

    int video_stream_index{-1};
    int audio_stream_index{-1};

    int width{0};
    int height{0};
    double fps{0.0};
    std::string video_codec{};

    int sample_rate{0};
    int channels{0};
    std::string audio_codec{};
};

// FFmpeg libavformat RAII demuxer wrapper with seek_epoch tracking.
class MediaSource {
public:
    MediaSource() noexcept = default;
    ~MediaSource() noexcept = default;

    MediaSource(const MediaSource&) = delete;
    MediaSource& operator=(const MediaSource&) = delete;
    MediaSource(MediaSource&&) noexcept = default;
    MediaSource& operator=(MediaSource&&) noexcept = default;

    [[nodiscard]] core::Result<MediaInfo> open(std::string_view utf8_path);
    void close() noexcept;

    [[nodiscard]] core::Result<AVPacketPtr> read_packet();
    [[nodiscard]] core::Result<void> seek_ns(int64_t target_ns);

    [[nodiscard]] bool is_open() const noexcept { return fmt_ctx_ != nullptr; }
    [[nodiscard]] const MediaInfo& info() const noexcept { return info_; }

    [[nodiscard]] int video_stream_index() const noexcept { return info_.video_stream_index; }
    [[nodiscard]] int audio_stream_index() const noexcept { return info_.audio_stream_index; }

    [[nodiscard]] const AVStream* video_stream() const noexcept;
    [[nodiscard]] const AVStream* audio_stream() const noexcept;

    [[nodiscard]] uint64_t seek_epoch() const noexcept {
        return seek_epoch_.load(std::memory_order_acquire);
    }

private:
    AVFormatContextPtr fmt_ctx_{};
    MediaInfo info_{};
    std::atomic<uint64_t> seek_epoch_{0};
};

} // namespace koyuki::demux
