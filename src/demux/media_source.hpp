#pragma once

#include "core/result.hpp"
#include "demux/ffmpeg_raii.hpp"

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace koyuki::demux {

struct ChapterInfo {
    int64_t start_ns{0};
    int64_t end_ns{0};
    std::string title{};
};

struct AudioTrackInfo {
    int stream_index{-1};
    std::string language{};
    std::string title{};
    std::string codec{};
    int sample_rate{0};
    int channels{0};
    bool is_default{false};
};

struct SubtitleTrackInfo {
    int stream_index{-1};
    std::string language{};
    std::string title{};
    std::string codec{};
    bool is_ass{false};
    bool is_text{false};
    bool is_default{false};
};

struct EmbeddedFont {
    std::string filename{};
    std::vector<uint8_t> data{};
};

struct MediaInfo {
    std::string path{};
    int64_t start_ns{0}; // Earliest timestamp of the selected A/V streams
    int64_t duration_ns{0};

    int video_stream_index{-1};
    int audio_stream_index{-1};
    int subtitle_stream_index{-1};

    int32_t default_audio_track{-1};
    int32_t default_subtitle_track{-1};

    int width{0};
    int height{0};
    double fps{0.0};
    std::string video_codec{};

    int sample_rate{0};
    int channels{0};
    std::string audio_codec{};

    std::vector<ChapterInfo> chapters{};
    std::vector<AudioTrackInfo> audio_tracks{};
    std::vector<SubtitleTrackInfo> subtitle_tracks{};
    std::vector<EmbeddedFont> embedded_fonts{};
};

// FFmpeg libavformat RAII demuxer wrapper with MKV chapters, multi-track discovery,
// embedded font extraction, and seek_epoch tracking.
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

    [[nodiscard]] core::Result<int> select_audio_track(int32_t track_index) noexcept;
    [[nodiscard]] core::Result<int> select_subtitle_track(int32_t track_index) noexcept;

    [[nodiscard]] int32_t chapter_index_at(int64_t pts_ns) const noexcept;

    [[nodiscard]] bool is_open() const noexcept { return fmt_ctx_ != nullptr; }
    [[nodiscard]] const MediaInfo& info() const noexcept { return info_; }

    [[nodiscard]] int video_stream_index() const noexcept { return info_.video_stream_index; }
    [[nodiscard]] int audio_stream_index() const noexcept {
        return active_audio_stream_.load(std::memory_order_acquire);
    }
    [[nodiscard]] int subtitle_stream_index() const noexcept {
        return active_subtitle_stream_.load(std::memory_order_acquire);
    }

    [[nodiscard]] const AVStream* stream_at(int stream_index) const noexcept;
    [[nodiscard]] const AVStream* video_stream() const noexcept;
    [[nodiscard]] const AVStream* audio_stream() const noexcept;
    [[nodiscard]] const AVStream* subtitle_stream() const noexcept;

    [[nodiscard]] uint64_t seek_epoch() const noexcept {
        return seek_epoch_.load(std::memory_order_acquire);
    }

private:
    AVFormatContextPtr fmt_ctx_{};
    MediaInfo info_{};
    std::atomic<int> active_audio_stream_{-1};
    std::atomic<int> active_subtitle_stream_{-1};
    std::atomic<uint64_t> seek_epoch_{0};
};

} // namespace koyuki::demux
