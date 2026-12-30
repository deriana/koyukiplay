#pragma once

#include "audio/audio_sink.hpp"
#include "core/frame_pool.hpp"
#include "core/media_clock.hpp"
#include "core/result.hpp"
#include "core/spsc_ring_buffer.hpp"
#include "decode/audio_decoder.hpp"
#include "decode/video_decoder.hpp"
#include "demux/media_source.hpp"
#include "demux/packet_queue.hpp"
#include "sync/av_synchronizer.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string_view>
#include <thread>

namespace koyuki::app {

struct PlaybackStats {
    int64_t position_ns{0};
    int64_t duration_ns{0};
    double av_drift_ms{0.0};
    double speed{1.0};
    uint64_t presented_frames{0};
    uint64_t dropped_frames{0};
    uint32_t video_queue_fill{0};
    uint32_t audio_ring_fill_pct{0};
    bool paused{false};
    bool eof{false};
};

// Coordinates the 5 isolated thread domains (PRD §3.2):
// Main/Render, Demuxer, Video Decoder, Audio Decoder, and OS Real-Time Audio Callback.
class PlaybackEngine {
public:
    static constexpr size_t kVideoPoolSize = 12;
    static constexpr size_t kVideoQueueSlots = 16;
    static constexpr size_t kAudioRingSamples = 65536; // 32768 stereo frames (~682 ms @ 48 kHz)

    explicit PlaybackEngine(std::unique_ptr<audio::IAudioSink> audio_sink = nullptr);
    ~PlaybackEngine() noexcept;

    PlaybackEngine(const PlaybackEngine&) = delete;
    PlaybackEngine& operator=(const PlaybackEngine&) = delete;

    [[nodiscard]] core::Result<demux::MediaInfo> open(std::string_view utf8_path);
    void close() noexcept;

    void play() noexcept;
    void pause() noexcept;
    void toggle_pause() noexcept;
    void seek_ns(int64_t target_ns) noexcept;
    void seek_relative_ns(int64_t delta_ns) noexcept;
    void set_speed(double speed) noexcept;

    // Main/Render thread: evaluates AvSynchronizer against MediaClock and returns a VideoFrame
    // ready for immediate presentation, or an empty Handle if waiting / no frame available.
    [[nodiscard]] core::FramePool<decode::VideoFrame>::Handle poll_video_frame() noexcept;

    [[nodiscard]] bool is_open() const noexcept { return open_.load(std::memory_order_acquire); }
    [[nodiscard]] bool is_paused() const noexcept { return paused_.load(std::memory_order_acquire); }
    [[nodiscard]] bool is_eof() const noexcept;
    [[nodiscard]] const demux::MediaInfo& media_info() const noexcept { return media_source_.info(); }
    [[nodiscard]] PlaybackStats stats() const noexcept;

private:
    static void audio_callback_trampoline(float* out,
                                          size_t frame_count,
                                          uint32_t channels,
                                          void* user_data) noexcept;
    void handle_audio_callback(float* out, size_t frame_count, uint32_t channels) noexcept;

    void demux_thread_main();
    void video_decode_thread_main();
    void audio_decode_thread_main();

    void drain_video_slots() noexcept;

    demux::MediaSource media_source_{};
    decode::VideoDecoder video_decoder_{};
    decode::AudioDecoder audio_decoder_{};
    sync::AvSynchronizer sync_{};
    core::MediaClock clock_{};
    std::unique_ptr<audio::IAudioSink> audio_sink_{};

    demux::BoundedPacketQueue video_pkt_queue_{128, 32U * 1024U * 1024U};
    demux::BoundedPacketQueue audio_pkt_queue_{256, 8U * 1024U * 1024U};

    core::FramePool<decode::VideoFrame> video_pool_{kVideoPoolSize};
    std::array<core::FramePool<decode::VideoFrame>::Handle, kVideoQueueSlots> video_slots_{};
    core::SpscRingBuffer<uint32_t, kVideoQueueSlots> ready_video_slots_{};
    core::SpscRingBuffer<uint32_t, kVideoQueueSlots> free_video_slots_{};
    core::FramePool<decode::VideoFrame>::Handle pending_video_frame_{};

    core::SpscRingBuffer<float, kAudioRingSamples> audio_ring_{};

    std::atomic<bool> open_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> seek_requested_{false};
    std::atomic<int64_t> pending_seek_ns_{0};
    std::atomic<uint64_t> seek_epoch_{0};
    std::atomic<double> target_speed_{1.0};
    std::atomic<bool> audio_clock_primed_{false};
    std::atomic<bool> audio_flush_requested_{false};
    std::atomic<bool> demux_eof_{false};
    std::atomic<bool> video_eof_{false};
    std::atomic<bool> audio_eof_{false};

    // Fallback monotonic anchor for video-only files with no audio stream.
    bool has_audio_{false};
    bool has_video_{false};
    int64_t video_only_base_pts_ns_{0};
    int64_t video_only_anchor_ns_{0};

    std::thread demux_thread_{};
    std::thread video_thread_{};
    std::thread audio_thread_{};
};

} // namespace koyuki::app
