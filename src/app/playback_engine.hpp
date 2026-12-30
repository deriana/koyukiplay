#pragma once

#include "audio/audio_sink.hpp"
#include "core/frame_pool.hpp"
#include "core/media_clock.hpp"
#include "core/result.hpp"
#include "core/spsc_ring_buffer.hpp"
#include "decode/audio_decoder.hpp"
#include "decode/hw_context.hpp"
#include "decode/video_decoder.hpp"
#include "demux/media_source.hpp"
#include "demux/packet_queue.hpp"
#include "dsp/dsp_chain.hpp"
#include "subtitles/ass_renderer.hpp"
#include "sync/av_synchronizer.hpp"
#include "sync/frame_pacer.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string_view>
#include <thread>

namespace koyuki::app {

struct PlaybackOptions {
    bool enable_hw_decode{true};
    bool prefer_zero_copy{true};
    bool enable_subtitles{true};
};

struct PlaybackStats {
    int64_t position_ns{0};
    int64_t duration_ns{0};
    double av_drift_ms{0.0};
    double speed{1.0};
    uint64_t presented_frames{0};
    uint64_t dropped_frames{0};
    uint32_t video_queue_fill{0};
    uint32_t audio_ring_fill_pct{0};
    decode::HwBackend hw_backend{decode::HwBackend::None};
    decode::PixelFormat pixel_format{decode::PixelFormat::YUV420P8};
    decode::ColorSpace color_space{decode::ColorSpace::BT709};
    decode::ColorTransfer color_transfer{decode::ColorTransfer::SDR};
    sync::PacerTelemetry pacer{};
    int32_t active_audio_track{-1};
    int32_t audio_track_count{0};
    int32_t active_subtitle_track{-1};
    int32_t subtitle_track_count{0};
    int32_t active_chapter{-1};
    int32_t chapter_count{0};
    std::string_view audio_backend{"WASAPI"};
    bool hw_decode_active{false};
    bool zero_copy_active{false};
    bool simd_avx2_active{false};
    bool night_mode_enabled{false};
    bool paused{false};
    bool eof{false};
};

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324) // padded due to alignas(64)/alignas(32) lock-free & SIMD members
#endif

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

    [[nodiscard]] core::Result<demux::MediaInfo> open(std::string_view utf8_path,
                                                      PlaybackOptions options = {});
    void close() noexcept;

    [[nodiscard]] decode::AdapterLuid hw_adapter_luid() const noexcept {
        return hw_ctx_.adapter_luid();
    }

    void play() noexcept;
    void pause() noexcept;
    void toggle_pause() noexcept;
    void seek_ns(int64_t target_ns) noexcept;
    void seek_relative_ns(int64_t delta_ns) noexcept;
    void set_speed(double speed) noexcept;

    // MKV chapter navigation (PgUp / PgDn)
    bool next_chapter() noexcept;
    bool previous_chapter() noexcept;

    // Runtime track switching (< 150 ms without breaking A/V sync)
    [[nodiscard]] core::Result<void> set_audio_track(int32_t track_index);
    void cycle_audio_track();
    [[nodiscard]] core::Result<void> set_subtitle_track(int32_t track_index);
    void cycle_subtitle_track();

    // Real-time SIMD Audio DSP controls (lock-free atomic toggles)
    void set_night_mode(bool enabled) noexcept { dsp_chain_.set_night_mode(enabled); }
    void toggle_night_mode() noexcept { dsp_chain_.toggle_night_mode(); }
    [[nodiscard]] bool night_mode_enabled() const noexcept {
        return dsp_chain_.night_mode_enabled();
    }
    void set_voice_clarity(bool enabled) noexcept { dsp_chain_.set_voice_clarity(enabled); }
    void set_eq_enabled(bool enabled) noexcept { dsp_chain_.set_eq_enabled(enabled); }
    void set_eq_band_gain_db(size_t band, float gain_db) noexcept {
        dsp_chain_.set_eq_band_gain_db(band, gain_db);
    }

    // Display-aware 23.976 fps pacing + temporal interpolation control
    void configure_display_hz(double display_hz) noexcept;
    void set_temporal_interpolation(bool enabled) noexcept;
    void toggle_temporal_interpolation() noexcept;
    void on_display_tick(int64_t steady_now_ns) noexcept;
    [[nodiscard]] float compute_blend_alpha() noexcept;

    // Main/Render thread: evaluates AvSynchronizer against MediaClock and returns a VideoFrame
    // ready for immediate presentation, or an empty Handle if waiting / no frame available.
    [[nodiscard]] core::FramePool<decode::VideoFrame>::Handle poll_video_frame() noexcept;

    // Main/Render thread: drains newly demuxed subtitle packets into libass and rasterizes
    // active ASS/SRT events into a GPU-ready overlay at native display dimensions.
    [[nodiscard]] const sub::SubtitleOverlay* update_subtitles(uint32_t display_w,
                                                               uint32_t display_h) noexcept;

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
    void reload_subtitle_track_on_render_thread(int32_t track_index) noexcept;

    demux::MediaSource media_source_{};
    decode::HwContext hw_ctx_{};
    decode::VideoDecoder video_decoder_{};
    decode::AudioDecoder audio_decoder_{};
    sub::AssRenderer ass_renderer_{};
    sub::SubtitleOverlay subtitle_overlay_{};
    sync::AvSynchronizer sync_{};
    sync::FramePacer pacer_{};
    dsp::DspChain dsp_chain_{};
    core::MediaClock clock_{};
    std::unique_ptr<audio::IAudioSink> audio_sink_{};
    bool custom_audio_sink_{false};

    demux::BoundedPacketQueue video_pkt_queue_{128, 32U * 1024U * 1024U};
    demux::BoundedPacketQueue audio_pkt_queue_{256, 8U * 1024U * 1024U};
    demux::BoundedPacketQueue subtitle_pkt_queue_{256, 4U * 1024U * 1024U};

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
    std::atomic<bool> hw_decode_active_{false};
    std::atomic<bool> zero_copy_active_{false};
    std::atomic<decode::PixelFormat> last_pixel_format_{decode::PixelFormat::YUV420P8};
    std::atomic<decode::ColorSpace> last_color_space_{decode::ColorSpace::BT709};
    std::atomic<decode::ColorTransfer> last_color_transfer_{decode::ColorTransfer::SDR};

    std::atomic<int32_t> active_audio_track_{-1};
    std::atomic<int32_t> pending_audio_stream_reopen_{-1};
    std::atomic<int32_t> active_subtitle_track_{-1};
    std::atomic<bool> subtitle_track_dirty_{false};
    int audio_out_rate_{48000};
    int audio_out_channels_{2};
    bool subtitles_enabled_{true};

    // Fallback monotonic anchor for video-only files with no audio stream.
    bool has_audio_{false};
    bool has_video_{false};
    int64_t video_only_base_pts_ns_{0};
    int64_t video_only_anchor_ns_{0};

    std::thread demux_thread_{};
    std::thread video_thread_{};
    std::thread audio_thread_{};
};

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

} // namespace koyuki::app
