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
#include "demux/subtitle_file.hpp"
#include "dsp/dsp_chain.hpp"
#include "subtitles/ass_renderer.hpp"
#include "sync/av_synchronizer.hpp"
#include "sync/frame_pacer.hpp"
#include "sync/wall_clock.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string_view>
#include <thread>
#include <vector>

namespace koyuki::app {

struct PlaybackOptions {
    bool enable_hw_decode{true};
    bool prefer_zero_copy{true};
    bool enable_subtitles{true};
};

struct PlaybackStats {
    int64_t position_ns{0};
    int64_t duration_ns{0};
    int64_t audio_delay_ns{0};
    int64_t subtitle_delay_ns{0};
    double av_drift_ms{0.0};
    double speed{1.0};
    double volume{1.0};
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
    bool muted{false};
    bool paused{false};
    bool eof{false};
};

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324) // padded due to alignas(64)/alignas(32) lock-free & SIMD members
#endif

enum class SeekPicture : uint8_t {
    Exact,   // The one at the target. Everything since the key frame before it has to be decoded.
    KeyFrame // The key frame before the target, which is there much sooner.
};

// Coordinates the 5 isolated thread domains (PRD §3.2):
// Main/Render, Demuxer, Video Decoder, Audio Decoder, and OS Real-Time Audio Callback.
class PlaybackEngine {
public:
    static constexpr size_t kVideoPoolSize = 12;
    static constexpr size_t kVideoQueueSlots = 16;
    static constexpr size_t kAudioRingSamples = 65536; // 32768 stereo frames (~682 ms @ 48 kHz)
    static constexpr size_t kAudioSegments = 64;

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
    void seek_ns(int64_t target_ns, SeekPicture picture = SeekPicture::Exact) noexcept;
    void seek_relative_ns(int64_t delta_ns) noexcept;
    // While paused: shows the next or the previous picture. Sound follows on play(). Main thread
    // only.
    void step_forward() noexcept;
    void step_backward() noexcept;
    void set_speed(double speed) noexcept;
    // Makes the decoder deliver CPU-backed frames when the renderer cannot import GPU textures.
    void disable_zero_copy() noexcept {
        zero_copy_allowed_.store(false, std::memory_order_relaxed);
    }

    // MKV chapter navigation (PgUp / PgDn)
    bool next_chapter() noexcept;
    bool previous_chapter() noexcept;

    // Runtime track switching (< 150 ms without breaking A/V sync)
    [[nodiscard]] core::Result<void> set_audio_track(int32_t track_index);
    void cycle_audio_track();
    [[nodiscard]] core::Result<void> set_subtitle_track(int32_t track_index);
    void cycle_subtitle_track();

    // Adds the lines of a subtitle file as one more track for the current media file and returns
    // the index of that track. Main thread only.
    [[nodiscard]] core::Result<int32_t> add_subtitle_file(std::string_view utf8_path);
    // The tracks of the media file, followed by the added ones. Main thread only.
    [[nodiscard]] const std::vector<demux::SubtitleTrackInfo>& subtitle_tracks() const noexcept {
        return subtitle_tracks_;
    }

    static constexpr int64_t kMaxDelayNs = 2'000'000'000LL;
    // Plays sound or shows subtitles later (positive) or earlier (negative) than the file says.
    // Limited to kMaxDelayNs each way, and back to zero when another file is opened. Main thread
    // only.
    void set_audio_delay_ns(int64_t delay_ns) noexcept;
    void set_subtitle_delay_ns(int64_t delay_ns) noexcept;

    static constexpr double kMaxVolume = 1.25;
    // 0 is silent, 1 plays the file as it is, kMaxVolume is the loudest. Equal steps sound equally
    // large. Kept when another file is opened.
    void set_volume(double volume) noexcept;
    [[nodiscard]] double volume() const noexcept { return volume_.load(std::memory_order_acquire); }
    void set_muted(bool muted) noexcept;
    [[nodiscard]] bool muted() const noexcept { return muted_.load(std::memory_order_acquire); }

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

    // Draws the subtitles of the current moment at another size, for a screenshot. Main/Render
    // thread only.
    void draw_subtitles(uint32_t width, uint32_t height, sub::SubtitleOverlay& out) noexcept;

    [[nodiscard]] bool is_open() const noexcept { return open_.load(std::memory_order_acquire); }
    [[nodiscard]] bool is_paused() const noexcept { return paused_.load(std::memory_order_acquire); }
    [[nodiscard]] bool is_eof() const noexcept;
    // True until the first picture after the latest seek has been handed out. Main thread only.
    [[nodiscard]] bool is_seeking() const noexcept;
    [[nodiscard]] const demux::MediaInfo& media_info() const noexcept { return media_source_.info(); }
    [[nodiscard]] PlaybackStats stats() const noexcept;

private:
    static void audio_callback_trampoline(float* out,
                                          size_t frame_count,
                                          uint32_t channels,
                                          void* user_data) noexcept;
    void handle_audio_callback(float* out, size_t frame_count, uint32_t channels) noexcept;

    static constexpr uint64_t kNoEpoch = std::numeric_limits<uint64_t>::max();

    // Marks where the media timeline of `audio_ring_` changes (seek, speed change, or gap). The
    // decoder thread publishes a segment before its samples; the audio callback applies it exactly
    // when playback reaches `start_sample`, so the clock always describes what is being heard.
    struct AudioSegment {
        size_t start_sample{0}; // Cumulative ring position
        uint64_t epoch{kNoEpoch};
        int64_t pts_ns{demux::kNoPtsNs};    // Media time of the first sample, if it matters
        int64_t anchor_ns{demux::kNoPtsNs}; // Set on the first segment after open/seek
        double speed{1.0};
    };

    // Audio-decoder-thread bookkeeping for the samples it has written since the last seek.
    struct AudioTimeline {
        uint64_t epoch{0};
        int64_t target_ns{0};
        int64_t delay_ns{0}; // Added to every timestamp
        int64_t expected_pts_ns{0};
        double speed{1.0};
        bool primed{false};
        bool resync{false};
    };

    void demux_thread_main();
    void handle_pending_seek();
    // Queues one media packet. Returns false once the queue is aborted.
    [[nodiscard]] bool queue_media_packet(demux::BoundedPacketQueue& queue,
                                          demux::AVPacketPtr pkt,
                                          bool& starvation_reported);
    void video_decode_thread_main();
    void audio_decode_thread_main();
    void prime_audio_timeline(AudioTimeline& timeline, int64_t pts_ns);
    void publish_audio(AudioTimeline& timeline, std::span<const float> pcm, int64_t pts_ns);
    [[nodiscard]] bool publish_segment(const AudioTimeline& timeline,
                                       int64_t pts_ns,
                                       int64_t anchor_ns);
    void apply_audio_segment(const AudioSegment& segment, uint64_t active_epoch) noexcept;
    size_t render_audio(float* out, size_t frame_count, size_t channels, bool paused) noexcept;

    [[nodiscard]] core::Result<void> open_audio_output(const audio::AudioSpec& spec);

    [[nodiscard]] bool seek_pending() const noexcept;
    // Current media time, or the seek target while the clock has not restarted yet.
    [[nodiscard]] int64_t playback_time_ns() const noexcept;
    // playback_time_ns() limited to the file, for display and relative seeks.
    [[nodiscard]] int64_t position_ns() const noexcept;
    // Presentation clock. Returns false until it has started for the current seek epoch.
    [[nodiscard]] bool master_clock_ns(int64_t& out_ns) const noexcept;

    void apply_volume() noexcept;
    void drain_video_slots() noexcept;
    void reload_subtitle_track_on_render_thread(int32_t track_index) noexcept;
    // The file behind a track from add_subtitle_file(), or null for a track of the media file.
    [[nodiscard]] const demux::SubtitleFile* added_subtitles(int32_t track_index) const noexcept;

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
    bool fallback_audio_sink_{false};

    // Packet counts leave room for the largest audio delay, also with codecs of tiny packets.
    demux::BoundedPacketQueue video_pkt_queue_{256, 32U * 1024U * 1024U};
    demux::BoundedPacketQueue audio_pkt_queue_{4096, 8U * 1024U * 1024U};
    // Large enough for dense typesetting read ahead between two render ticks.
    demux::BoundedPacketQueue subtitle_pkt_queue_{16384, 8U * 1024U * 1024U};

    core::FramePool<decode::VideoFrame> video_pool_{kVideoPoolSize};
    std::array<core::FramePool<decode::VideoFrame>::Handle, kVideoQueueSlots> video_slots_{};
    core::SpscRingBuffer<uint32_t, kVideoQueueSlots> ready_video_slots_{};
    core::SpscRingBuffer<uint32_t, kVideoQueueSlots> free_video_slots_{};
    core::FramePool<decode::VideoFrame>::Handle pending_video_frame_{};

    core::SpscRingBuffer<float, kAudioRingSamples> audio_ring_{};
    core::SpscRingBuffer<AudioSegment, kAudioSegments> audio_segments_{};
    size_t audio_samples_written_{0}; // Audio decoder thread only

    // Audio callback thread only.
    AudioSegment current_segment_{};
    AudioSegment next_segment_{};
    bool has_next_segment_{false};
    size_t audio_samples_read_{0};
    int64_t audio_wait_until_ns_{demux::kNoPtsNs};

    std::atomic<bool> open_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> seek_requested_{false};
    std::atomic<bool> seek_in_flight_{false};
    std::atomic<int64_t> pending_seek_ns_{0};
    std::atomic<SeekPicture> pending_seek_picture_{SeekPicture::Exact};
    std::atomic<int64_t> seek_target_ns_{0};
    std::atomic<bool> at_key_frame_{false}; // The latest seek was for a key frame
    std::atomic<uint64_t> seek_epoch_{0};
    std::atomic<double> target_speed_{1.0};
    std::atomic<double> volume_{1.0};
    std::atomic<bool> muted_{false};
    std::atomic<uint64_t> audio_clock_epoch_{kNoEpoch}; // Epoch `clock_` currently describes
    std::atomic<bool> audio_starved_{false};
    std::atomic<bool> demux_eof_{false};
    std::atomic<bool> video_eof_{false};
    std::atomic<bool> audio_eof_{false};
    std::atomic<bool> hw_decode_active_{false};
    std::atomic<bool> zero_copy_active_{false};
    std::atomic<bool> zero_copy_allowed_{true};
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
    std::atomic<int64_t> audio_delay_ns_{0};
    std::atomic<int64_t> subtitle_delay_ns_{0};
    std::vector<demux::SubtitleTrackInfo> subtitle_tracks_{};
    std::vector<demux::SubtitleFile> added_subtitles_{};

    bool has_audio_{false};
    bool has_video_{false};
    bool video_is_still_{false}; // Cover art: one picture that no seek brings back

    // Main/render thread only.
    uint64_t presented_epoch_{kNoEpoch};
    int64_t presented_pts_ns_{demux::kNoPtsNs};
    bool step_requested_{false};
    // The picture reached by single steps, ahead of the sound.
    std::atomic<int64_t> stepped_to_ns_{demux::kNoPtsNs};
    sync::WallClock wall_clock_{}; // Master clock for files without an audio stream

    std::thread demux_thread_{};
    std::thread video_thread_{};
    std::thread audio_thread_{};
};

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

} // namespace koyuki::app
