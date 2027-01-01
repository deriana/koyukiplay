#include "app/playback_engine.hpp"

#include "audio/miniaudio_sink.hpp"
#include "audio/silent_audio_sink.hpp"
#include "core/logger.hpp"
#include "subtitles/text_subtitle.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <vector>

namespace koyuki::app {

namespace {

[[nodiscard]] int64_t steady_now_ns() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
}

// Below this, timeline differences are container timestamp rounding rather than real gaps.
constexpr int64_t kAudioAlignToleranceNs = 5'000'000LL;
// Audio timestamps further ahead than this mean the stream itself has a hole.
constexpr int64_t kAudioGapNs = 100'000'000LL;

[[nodiscard]] int64_t frames_to_media_ns(size_t frames, double speed, int rate) noexcept {
    return static_cast<int64_t>(static_cast<double>(frames) * 1e9 * speed /
                                static_cast<double>(rate));
}

[[nodiscard]] size_t media_ns_to_frames(int64_t ns, double speed, int rate) noexcept {
    return ns <= 0 ? 0
                   : static_cast<size_t>(static_cast<double>(ns) * static_cast<double>(rate) /
                                         (1e9 * speed));
}

} // namespace

PlaybackEngine::PlaybackEngine(std::unique_ptr<audio::IAudioSink> audio_sink)
    : audio_sink_(std::move(audio_sink)),
      custom_audio_sink_(audio_sink_ != nullptr) {
    if (!audio_sink_) {
        audio_sink_ = audio::create_native_audio_sink();
    }
}

PlaybackEngine::~PlaybackEngine() noexcept {
    close();
}

core::Result<void> PlaybackEngine::open_audio_output(const audio::AudioSpec& spec) {
    if (custom_audio_sink_) {
        return audio_sink_->open(spec, &audio_callback_trampoline, this);
    }

    // A device may have appeared since the last file fell back, so start from the native sink.
    if (fallback_audio_sink_) {
        audio_sink_ = audio::create_native_audio_sink();
        fallback_audio_sink_ = false;
    }
    auto res = audio_sink_->open(spec, &audio_callback_trampoline, this);
    if (res.is_ok()) {
        return res;
    }

    fallback_audio_sink_ = true;
    core::Logger::warn("audio", "native audio sink failed; falling back to miniaudio");
    audio_sink_ = std::make_unique<audio::MiniaudioSink>();
    res = audio_sink_->open(spec, &audio_callback_trampoline, this);
    if (res.is_ok()) {
        return res;
    }

    core::Logger::warn("audio", "no usable audio device; playing without sound");
    audio_sink_ = std::make_unique<audio::SilentAudioSink>();
    return audio_sink_->open(spec, &audio_callback_trampoline, this);
}

core::Result<demux::MediaInfo> PlaybackEngine::open(std::string_view utf8_path,
                                                    PlaybackOptions options) {
    close();

    auto open_res = media_source_.open(utf8_path);
    if (open_res.is_err()) {
        return open_res.error();
    }
    const demux::MediaInfo info = open_res.value();

    has_video_ = media_source_.video_stream() != nullptr;
    has_audio_ = media_source_.audio_stream() != nullptr;
    video_is_still_ = has_video_ && (media_source_.video_stream()->disposition &
                                     AV_DISPOSITION_ATTACHED_PIC) != 0;
    subtitles_enabled_ = options.enable_subtitles;
    subtitle_tracks_ = info.subtitle_tracks;
    added_subtitles_.clear();
    audio_delay_ns_.store(0, std::memory_order_release);
    subtitle_delay_ns_.store(0, std::memory_order_release);

    if (has_video_) {
        decode::HwContext* hw_ptr = nullptr;
        if (options.enable_hw_decode) {
            if (auto hw_res = hw_ctx_.initialize(); hw_res.is_ok()) {
                hw_ptr = &hw_ctx_;
            } else {
                core::Logger::info("app", "HW decode unavailable; using multi-thread SW decode");
            }
        }

        auto vres = video_decoder_.open(
            media_source_.video_stream(), hw_ptr, options.prefer_zero_copy);
        zero_copy_allowed_.store(options.prefer_zero_copy, std::memory_order_relaxed);
        if (vres.is_err()) {
            close();
            return vres.error();
        }
    }

    constexpr uint32_t kOutRate = 48000;
    constexpr uint32_t kOutChannels = 2;
    audio_out_rate_ = static_cast<int>(kOutRate);
    audio_out_channels_ = static_cast<int>(kOutChannels);

    if (has_audio_) {
        audio::AudioSpec requested_spec{};
        requested_spec.sample_rate = kOutRate;
        requested_spec.channels = kOutChannels;
        requested_spec.period_frames = 480;

        if (auto sink_res = open_audio_output(requested_spec); sink_res.is_err()) {
            close();
            return sink_res.error();
        }

        const audio::AudioSpec actual_spec = audio_sink_->spec();
        audio_out_rate_ = static_cast<int>(actual_spec.sample_rate);
        audio_out_channels_ = static_cast<int>(actual_spec.channels);

        auto ares = audio_decoder_.open(
            media_source_.audio_stream(), audio_out_rate_, audio_out_channels_);
        if (ares.is_err()) {
            close();
            return ares.error();
        }

        clock_.configure(actual_spec.sample_rate, audio_sink_->hardware_latency_ns());
    } else {
        clock_.configure(kOutRate, 0);
    }
    clock_.reset(info.start_ns);
    wall_clock_ = sync::WallClock{};
    presented_epoch_ = kNoEpoch;
    presented_pts_ns_ = demux::kNoPtsNs;
    step_requested_ = false;
    stepped_to_ns_.store(demux::kNoPtsNs, std::memory_order_release);

    // Initialize libass subtitle renderer and register embedded MKV font attachments.
    if (subtitles_enabled_ && !info.subtitle_tracks.empty()) {
        if (auto sub_init = ass_renderer_.initialize(); sub_init.is_ok()) {
            for (const auto& font : info.embedded_fonts) {
                ass_renderer_.add_font(font.filename, font.data);
            }
            active_subtitle_track_.store(info.default_subtitle_track, std::memory_order_release);
            reload_subtitle_track_on_render_thread(info.default_subtitle_track);
        } else {
            core::Logger::warn("sub", sub_init.error().message);
        }
    } else {
        active_subtitle_track_.store(-1, std::memory_order_release);
    }
    subtitle_track_dirty_.store(false, std::memory_order_release);

    active_audio_track_.store(info.default_audio_track, std::memory_order_release);
    pending_audio_stream_reopen_.store(-1, std::memory_order_release);

    pacer_.reset();
    pacer_.configure(60.0, info.fps > 1.0 ? info.fps : 23.976);
    dsp_chain_.reset();

    // Initialize lock-free video slot index ring.
    ready_video_slots_.reset();
    free_video_slots_.reset();
    for (uint32_t i = 0; i < static_cast<uint32_t>(kVideoQueueSlots); ++i) {
        (void)free_video_slots_.try_push(i);
    }
    audio_ring_.reset();
    audio_segments_.reset();
    audio_samples_written_ = 0;
    current_segment_ = AudioSegment{};
    has_next_segment_ = false;
    audio_samples_read_ = 0;
    audio_wait_until_ns_ = demux::kNoPtsNs;

    video_pkt_queue_.reset_abort();
    audio_pkt_queue_.reset_abort();
    subtitle_pkt_queue_.reset_abort();

    stop_requested_.store(false, std::memory_order_release);
    paused_.store(false, std::memory_order_release);
    seek_requested_.store(false, std::memory_order_release);
    seek_in_flight_.store(false, std::memory_order_release);
    seek_target_ns_.store(info.start_ns, std::memory_order_release);
    at_key_frame_.store(false, std::memory_order_release);
    seek_epoch_.store(0, std::memory_order_release);
    target_speed_.store(1.0, std::memory_order_release);
    audio_clock_epoch_.store(kNoEpoch, std::memory_order_release);
    audio_starved_.store(false, std::memory_order_release);
    demux_eof_.store(false, std::memory_order_release);
    video_eof_.store(!has_video_, std::memory_order_release);
    audio_eof_.store(!has_audio_, std::memory_order_release);
    sync_.reset();
    open_.store(true, std::memory_order_release);

    if (has_audio_) {
        auto start_res = audio_sink_->start();
        if (start_res.is_err()) {
            close();
            return start_res.error();
        }
    }

    demux_thread_ = std::thread(&PlaybackEngine::demux_thread_main, this);
    if (has_video_) {
        video_thread_ = std::thread(&PlaybackEngine::video_decode_thread_main, this);
    }
    if (has_audio_) {
        audio_thread_ = std::thread(&PlaybackEngine::audio_decode_thread_main, this);
    }

    return info;
}

void PlaybackEngine::close() noexcept {
    stop_requested_.store(true, std::memory_order_release);
    open_.store(false, std::memory_order_release);

    video_pkt_queue_.abort();
    audio_pkt_queue_.abort();
    subtitle_pkt_queue_.abort();

    if (audio_sink_) {
        audio_sink_->stop();
    }

    if (demux_thread_.joinable()) {
        demux_thread_.join();
    }
    if (video_thread_.joinable()) {
        video_thread_.join();
    }
    if (audio_thread_.joinable()) {
        audio_thread_.join();
    }

    if (audio_sink_) {
        audio_sink_->close();
    }

    drain_video_slots();
    audio_ring_.reset();

    ass_renderer_.shutdown();
    subtitle_overlay_ = sub::SubtitleOverlay{};
    video_decoder_.close();
    hw_ctx_.shutdown();
    audio_decoder_.close();
    media_source_.close();
    subtitle_tracks_.clear();
    added_subtitles_.clear();

    hw_decode_active_.store(false, std::memory_order_release);
    zero_copy_active_.store(false, std::memory_order_release);
    active_audio_track_.store(-1, std::memory_order_release);
    active_subtitle_track_.store(-1, std::memory_order_release);
    has_video_ = false;
    has_audio_ = false;
}

void PlaybackEngine::play() noexcept {
    if (const int64_t stepped = stepped_to_ns_.load(std::memory_order_acquire);
        stepped != demux::kNoPtsNs) {
        seek_ns(stepped); // The sound is still where the steps began.
    }
    wall_clock_.set_paused(false, steady_now_ns());
    paused_.store(false, std::memory_order_release);
}

void PlaybackEngine::pause() noexcept {
    wall_clock_.set_paused(true, steady_now_ns());
    paused_.store(true, std::memory_order_release);
}

void PlaybackEngine::toggle_pause() noexcept {
    if (paused_.load(std::memory_order_acquire)) {
        play();
    } else {
        pause();
    }
}

void PlaybackEngine::step_forward() noexcept {
    if (!has_video_ || video_is_still_ || !is_paused() || is_seeking()) {
        return;
    }
    // The demuxer stops once the sound that is not being played has filled its queue.
    constexpr int64_t kFarAheadNs = 2000000000;
    const uint64_t epoch = seek_epoch_.load(std::memory_order_acquire);
    if (has_audio_ && audio_clock_epoch_.load(std::memory_order_acquire) == epoch &&
        presented_pts_ns_ - clock_.now_ns() > kFarAheadNs) {
        seek_ns(presented_pts_ns_);
    }
    step_requested_ = true;
}

void PlaybackEngine::step_backward() noexcept {
    if (!has_video_ || video_is_still_ || !is_paused() || is_seeking()) {
        return;
    }
    const double fps = media_source_.info().fps;
    const auto frame_ns = static_cast<int64_t>(1e9 / (fps > 1.0 ? fps : 25.0));
    seek_ns(presented_pts_ns_ - frame_ns / 2); // Shows the picture that covers this moment.
}

bool PlaybackEngine::seek_pending() const noexcept {
    // Order matters: the demuxer raises seek_in_flight_ before it clears seek_requested_.
    return seek_requested_.load(std::memory_order_acquire) ||
           seek_in_flight_.load(std::memory_order_acquire);
}

int64_t PlaybackEngine::playback_time_ns() const noexcept {
    if (seek_pending()) {
        return pending_seek_ns_.load(std::memory_order_acquire);
    }
    if (const int64_t stepped = stepped_to_ns_.load(std::memory_order_acquire);
        stepped != demux::kNoPtsNs) {
        return stepped;
    }
    const uint64_t epoch = seek_epoch_.load(std::memory_order_acquire);
    if (has_audio_ && audio_clock_epoch_.load(std::memory_order_acquire) == epoch) {
        return clock_.now_ns();
    }
    if (!has_audio_ && presented_epoch_ == epoch) {
        return wall_clock_.now_ns(steady_now_ns());
    }
    return seek_target_ns_.load(std::memory_order_acquire);
}

int64_t PlaybackEngine::position_ns() const noexcept {
    const auto& info = media_source_.info();
    int64_t pos = std::max<int64_t>(0, playback_time_ns());
    if (info.duration_ns > 0) {
        pos = std::min(pos, std::max<int64_t>(0, info.start_ns) + info.duration_ns);
    }
    return pos;
}

bool PlaybackEngine::master_clock_ns(int64_t& out_ns) const noexcept {
    const uint64_t epoch = seek_epoch_.load(std::memory_order_acquire);
    if (has_audio_) {
        if (audio_clock_epoch_.load(std::memory_order_acquire) != epoch) {
            return false;
        }
        out_ns = clock_.interpolated_now_ns();
        return true;
    }
    if (presented_epoch_ != epoch) {
        return false;
    }
    out_ns = wall_clock_.now_ns(steady_now_ns());
    return true;
}

void PlaybackEngine::seek_ns(int64_t target_ns, SeekPicture picture) noexcept {
    if (!open_.load(std::memory_order_acquire)) {
        return;
    }
    const auto& info = media_source_.info();
    const int64_t first = std::max<int64_t>(0, info.start_ns);
    int64_t clamped = std::max(first, target_ns);
    if (info.duration_ns > 0) {
        clamped = std::min(clamped, first + info.duration_ns);
    }

    stepped_to_ns_.store(demux::kNoPtsNs, std::memory_order_release);
    step_requested_ = false;
    pending_seek_ns_.store(clamped, std::memory_order_release);
    pending_seek_picture_.store(picture, std::memory_order_release);
    seek_requested_.store(true, std::memory_order_release);

    // Wake the demuxer if it is blocked on a full packet queue. Only the demuxer empties the
    // queues, so a Flush marker it has already queued can never be lost.
    video_pkt_queue_.wake_producer();
    audio_pkt_queue_.wake_producer();
}

void PlaybackEngine::seek_relative_ns(int64_t delta_ns) noexcept {
    seek_ns(position_ns() + delta_ns);
}

void PlaybackEngine::set_speed(double speed) noexcept {
    if (!std::isfinite(speed)) {
        return;
    }
    const double clamped = std::clamp(speed, 0.5, 2.0);
    // With audio, the clock switches speed only when samples resampled for it reach the device.
    target_speed_.store(clamped, std::memory_order_release);
    wall_clock_.set_speed(clamped, steady_now_ns());
}

void PlaybackEngine::set_volume(double volume) noexcept {
    if (std::isfinite(volume)) {
        volume_.store(std::clamp(volume, 0.0, kMaxVolume), std::memory_order_release);
        apply_volume();
    }
}

void PlaybackEngine::set_muted(bool muted) noexcept {
    muted_.store(muted, std::memory_order_release);
    apply_volume();
}

void PlaybackEngine::apply_volume() noexcept {
    // Loudness is heard roughly as the cube root of amplitude.
    const double v = muted() ? 0.0 : volume();
    dsp_chain_.set_volume_gain(static_cast<float>(v * v * v));
}

bool PlaybackEngine::next_chapter() noexcept {
    const auto& chapters = media_source_.info().chapters;
    if (chapters.empty()) {
        return false;
    }
    const int32_t cur = media_source_.chapter_index_at(position_ns());
    if (cur < 0 || static_cast<size_t>(cur + 1) >= chapters.size()) {
        return false;
    }
    seek_ns(chapters[static_cast<size_t>(cur + 1)].start_ns);
    return true;
}

bool PlaybackEngine::previous_chapter() noexcept {
    const auto& chapters = media_source_.info().chapters;
    if (chapters.empty()) {
        return false;
    }
    const int64_t now_ns = position_ns();
    const int32_t cur = media_source_.chapter_index_at(now_ns);
    if (cur < 0) {
        return false;
    }

    constexpr int64_t kRestartThresholdNs = 3'000'000'000LL;
    if (cur > 0 && (now_ns - chapters[static_cast<size_t>(cur)].start_ns) < kRestartThresholdNs) {
        seek_ns(chapters[static_cast<size_t>(cur - 1)].start_ns);
    } else {
        seek_ns(chapters[static_cast<size_t>(cur)].start_ns);
    }
    return true;
}

core::Result<void> PlaybackEngine::set_audio_track(int32_t track_index) {
    if (!open_.load(std::memory_order_acquire)) {
        return core::Error{core::ErrorCode::NotInitialized, "PlaybackEngine is not open"};
    }
    auto sel_res = media_source_.select_audio_track(track_index);
    if (sel_res.is_err()) {
        return sel_res.error();
    }
    const int new_stream_idx = sel_res.value();
    active_audio_track_.store(track_index, std::memory_order_release);
    pending_audio_stream_reopen_.store(new_stream_idx, std::memory_order_release);

    // Seek to current PTS so Demuxer immediately supplies packets for the newly selected track.
    seek_ns(position_ns());
    return core::Result<void>::ok();
}

void PlaybackEngine::cycle_audio_track() {
    const auto count = static_cast<int32_t>(media_source_.info().audio_tracks.size());
    if (count <= 1) {
        return;
    }
    const int32_t cur = active_audio_track_.load(std::memory_order_acquire);
    const int32_t next = (cur + 1) % count;
    (void)set_audio_track(next);
}

core::Result<void> PlaybackEngine::set_subtitle_track(int32_t track_index) {
    if (!open_.load(std::memory_order_acquire)) {
        return core::Error{core::ErrorCode::NotInitialized, "PlaybackEngine is not open"};
    }
    const bool added = added_subtitles(track_index) != nullptr;
    auto sel_res = media_source_.select_subtitle_track(added ? -1 : track_index);
    if (sel_res.is_err()) {
        return sel_res.error();
    }

    active_subtitle_track_.store(track_index, std::memory_order_release);
    subtitle_track_dirty_.store(true, std::memory_order_release);
    subtitle_pkt_queue_.flush();

    // The demuxer has already read past the current position; re-demux so active lines appear.
    if (track_index >= 0 && !added) {
        seek_ns(position_ns());
    }
    return core::Result<void>::ok();
}

const demux::SubtitleFile* PlaybackEngine::added_subtitles(int32_t track_index) const noexcept {
    const auto embedded = static_cast<int64_t>(media_source_.info().subtitle_tracks.size());
    const int64_t index = track_index - embedded;
    return index >= 0 && index < static_cast<int64_t>(added_subtitles_.size())
               ? &added_subtitles_[static_cast<size_t>(index)]
               : nullptr;
}

core::Result<int32_t> PlaybackEngine::add_subtitle_file(std::string_view utf8_path) {
    if (!open_.load(std::memory_order_acquire)) {
        return core::Error{core::ErrorCode::NotInitialized, "PlaybackEngine is not open"};
    }
    auto file = demux::read_subtitle_file(utf8_path);
    if (file.is_err()) {
        return file.error();
    }
    if (!ass_renderer_.is_initialized()) {
        if (auto res = ass_renderer_.initialize(); res.is_err()) {
            return res.error();
        }
    }

    demux::SubtitleTrackInfo track{};
    const size_t name = utf8_path.find_last_of("/\\");
    track.title = utf8_path.substr(name == std::string_view::npos ? 0 : name + 1);
    track.codec = file.value().codec;
    track.is_ass = file.value().is_ass;
    track.is_text = true;
    subtitle_tracks_.push_back(std::move(track));
    added_subtitles_.push_back(std::move(file).value());
    return static_cast<int32_t>(subtitle_tracks_.size()) - 1;
}

void PlaybackEngine::set_audio_delay_ns(int64_t delay_ns) noexcept {
    delay_ns = std::clamp(delay_ns, -kMaxDelayNs, kMaxDelayNs);
    if (audio_delay_ns_.exchange(delay_ns, std::memory_order_acq_rel) != delay_ns) {
        seek_ns(position_ns()); // What is buffered was timed with the old delay.
    }
}

void PlaybackEngine::set_subtitle_delay_ns(int64_t delay_ns) noexcept {
    delay_ns = std::clamp(delay_ns, -kMaxDelayNs, kMaxDelayNs);
    subtitle_delay_ns_.store(delay_ns, std::memory_order_release);
}

void PlaybackEngine::cycle_subtitle_track() {
    const auto count = static_cast<int32_t>(subtitle_tracks_.size());
    if (count <= 0) {
        return;
    }
    const int32_t cur = active_subtitle_track_.load(std::memory_order_acquire);
    // Cycle: 0 -> 1 -> ... -> count-1 -> -1 (Off) -> 0
    const int32_t next = (cur + 1 < count) ? (cur + 1) : -1;
    (void)set_subtitle_track(next);
}

void PlaybackEngine::configure_display_hz(double display_hz) noexcept {
    const double content_fps = media_source_.info().fps > 1.0 ? media_source_.info().fps : 23.976;
    pacer_.configure(display_hz, content_fps);
}

void PlaybackEngine::set_temporal_interpolation(bool enabled) noexcept {
    pacer_.set_interpolation_enabled(enabled);
}

void PlaybackEngine::toggle_temporal_interpolation() noexcept {
    pacer_.toggle_interpolation();
}

void PlaybackEngine::on_display_tick(int64_t now_ns) noexcept {
    pacer_.on_display_tick(now_ns);
}

float PlaybackEngine::compute_blend_alpha() noexcept {
    int64_t now_ns = 0;
    return pacer_.compute_blend_alpha(master_clock_ns(now_ns) ? now_ns : playback_time_ns());
}

core::FramePool<decode::VideoFrame>::Handle PlaybackEngine::poll_video_frame() noexcept {
    if (!open_.load(std::memory_order_acquire) || !has_video_) {
        return {};
    }

    // Whatever is queued now belongs to the position being left.
    if (seek_pending()) {
        return {};
    }

    const bool paused = paused_.load(std::memory_order_acquire);
    const uint64_t active_epoch = seek_epoch_.load(std::memory_order_acquire);

    for (;;) {
        if (!pending_video_frame_) {
            uint32_t slot_idx = 0;
            if (!ready_video_slots_.try_pop(slot_idx)) {
                if (video_eof_.load(std::memory_order_acquire)) {
                    step_requested_ = false; // There is no next picture.
                }
                return {};
            }
            pending_video_frame_ = std::move(video_slots_[slot_idx]);
            (void)free_video_slots_.try_push(slot_idx);
        }

        if (!pending_video_frame_) {
            return {};
        }

        // Drop stale frames decoded prior to the latest seek epoch without counting as frame drop.
        if (pending_video_frame_->seek_epoch < active_epoch) {
            pending_video_frame_.reset();
            continue;
        }

        const int64_t pts_ns = pending_video_frame_->pts_ns;
        const uint64_t frame_epoch = pending_video_frame_->seek_epoch;

        // The first picture after open/seek is shown right away, also while paused, instead of
        // waiting for the audio clock to restart.
        if (presented_epoch_ != frame_epoch &&
            (paused || !has_audio_ ||
             pts_ns <= seek_target_ns_.load(std::memory_order_acquire) +
                           sync::AvSynchronizer::kSyncToleranceNs)) {
            presented_epoch_ = frame_epoch;
            presented_pts_ns_ = pts_ns;
            // A key frame stands in for the target, so the time does not go back to it.
            wall_clock_.start(at_key_frame_.load(std::memory_order_acquire)
                                  ? seek_target_ns_.load(std::memory_order_acquire)
                                  : pts_ns,
                              steady_now_ns());
            (void)sync_.evaluate(pts_ns, pts_ns);
            pacer_.on_video_frame(pts_ns);
            return std::move(pending_video_frame_);
        }

        if (paused && step_requested_) {
            step_requested_ = false;
            presented_pts_ns_ = pts_ns;
            stepped_to_ns_.store(pts_ns, std::memory_order_release);
            wall_clock_.start(pts_ns, steady_now_ns());
            pacer_.on_video_frame(pts_ns);
            return std::move(pending_video_frame_);
        }

        int64_t now_ns = 0;
        if (paused || !master_clock_ns(now_ns)) {
            return {};
        }

        const sync::SyncDecision decision =
            sync_.evaluate(pts_ns - pacer_.presentation_lead_ns(), now_ns);
        switch (decision.action) {
            case sync::SyncAction::Wait:
                return {};
            case sync::SyncAction::Drop:
                pending_video_frame_.reset();
                continue;
            case sync::SyncAction::Present:
            case sync::SyncAction::PresentImmediate:
                presented_epoch_ = frame_epoch;
                presented_pts_ns_ = pts_ns;
                pacer_.on_video_frame(pts_ns);
                return std::move(pending_video_frame_);
        }
    }
}

void PlaybackEngine::reload_subtitle_track_on_render_thread(int32_t track_index) noexcept {
    if (!ass_renderer_.is_initialized()) {
        return;
    }
    if (const demux::SubtitleFile* file = added_subtitles(track_index); file != nullptr) {
        const std::span<const uint8_t> header(
            reinterpret_cast<const uint8_t*>(file->header.data()), file->header.size());
        (void)ass_renderer_.open_track(
            header, file->is_ass, media_source_.info().width, media_source_.info().height);
        for (const demux::SubtitleEvent& event : file->events) {
            ass_renderer_.process_packet(
                {reinterpret_cast<const uint8_t*>(event.payload.data()), event.payload.size()},
                event.start_ns,
                event.duration_ns);
        }
        return;
    }
    if (track_index < 0 ||
        static_cast<size_t>(track_index) >= media_source_.info().subtitle_tracks.size()) {
        ass_renderer_.clear_track();
        subtitle_overlay_.has_content = false;
        ++subtitle_overlay_.generation;
        return;
    }

    const auto& sub_info = media_source_.info().subtitle_tracks[static_cast<size_t>(track_index)];
    const AVStream* stream = media_source_.stream_at(sub_info.stream_index);
    if (stream == nullptr || stream->codecpar == nullptr) {
        ass_renderer_.clear_track();
        return;
    }

    std::span<const uint8_t> extradata;
    if (stream->codecpar->extradata != nullptr && stream->codecpar->extradata_size > 0) {
        extradata = std::span<const uint8_t>(stream->codecpar->extradata,
                                             static_cast<size_t>(stream->codecpar->extradata_size));
    }

    (void)ass_renderer_.open_track(
        extradata, sub_info.is_ass, media_source_.info().width, media_source_.info().height);
}

const sub::SubtitleOverlay* PlaybackEngine::update_subtitles(uint32_t display_w,
                                                             uint32_t display_h) noexcept {
    if (!open_.load(std::memory_order_acquire) || !subtitles_enabled_ ||
        !ass_renderer_.is_initialized()) {
        return nullptr;
    }

    if (subtitle_track_dirty_.exchange(false, std::memory_order_acq_rel)) {
        reload_subtitle_track_on_render_thread(
            active_subtitle_track_.load(std::memory_order_acquire));
    }

    const uint64_t active_epoch = seek_epoch_.load(std::memory_order_acquire);
    const AVStream* sub_stream = media_source_.subtitle_stream();
    const AVRational sub_tb = sub_stream != nullptr ? sub_stream->time_base : AVRational{1, 1000};
    const bool is_mov_text = sub_stream != nullptr && sub_stream->codecpar != nullptr &&
                             sub_stream->codecpar->codec_id == AV_CODEC_ID_MOV_TEXT;

    // An added file is complete from the start, so nothing from the demuxer may touch it.
    const bool added =
        added_subtitles(active_subtitle_track_.load(std::memory_order_acquire)) != nullptr;

    // Drain any demuxed subtitle packets non-blockingly on the render thread.
    while (auto item_opt = subtitle_pkt_queue_.try_pop()) {
        if (added) {
            continue;
        }
        demux::QueuedPacket item = std::move(*item_opt);
        if (item.kind == demux::PacketKind::Flush) {
            ass_renderer_.flush_events();
            continue;
        }
        if (item.kind != demux::PacketKind::Media || !item.packet ||
            item.seek_epoch < active_epoch) {
            continue;
        }
        if (item.packet->data != nullptr && item.packet->size > 0) {
            const int64_t pts_ns = demux::pts_to_ns(item.packet->pts, sub_tb);
            const int64_t dur_ns =
                item.packet->duration > 0 ? demux::pts_to_ns(item.packet->duration, sub_tb) : 0;
            std::span<const uint8_t> payload(item.packet->data,
                                             static_cast<size_t>(item.packet->size));
            if (is_mov_text) {
                payload = sub::mov_text_payload(payload);
            }
            ass_renderer_.process_packet(payload, pts_ns, dur_ns);
        }
    }

    const int64_t delay_ns = subtitle_delay_ns_.load(std::memory_order_acquire);
    (void)ass_renderer_.render(playback_time_ns() - delay_ns, display_w, display_h, subtitle_overlay_);
    return subtitle_overlay_.has_content ? &subtitle_overlay_ : nullptr;
}

void PlaybackEngine::draw_subtitles(uint32_t width,
                                    uint32_t height,
                                    sub::SubtitleOverlay& out) noexcept {
    if (!open_.load(std::memory_order_acquire) || !subtitles_enabled_ ||
        !ass_renderer_.is_initialized()) {
        return;
    }
    const int64_t delay_ns = subtitle_delay_ns_.load(std::memory_order_acquire);
    (void)ass_renderer_.render(playback_time_ns() - delay_ns, width, height, out);
    // libass only reports what changed since the last call, so the one on screen starts anew.
    subtitle_overlay_.width = 0;
}

bool PlaybackEngine::is_eof() const noexcept {
    return !seek_pending() &&
           demux_eof_.load(std::memory_order_acquire) &&
           video_eof_.load(std::memory_order_acquire) &&
           audio_eof_.load(std::memory_order_acquire) &&
           ready_video_slots_.empty() &&
           !pending_video_frame_ &&
           audio_ring_.empty();
}

bool PlaybackEngine::is_seeking() const noexcept {
    return seek_pending() ||
           (has_video_ && !video_is_still_ && !video_eof_.load(std::memory_order_acquire) &&
            presented_epoch_ != seek_epoch_.load(std::memory_order_acquire));
}

PlaybackStats PlaybackEngine::stats() const noexcept {
    PlaybackStats s{};
    s.position_ns = position_ns();
    s.duration_ns = media_source_.info().duration_ns;
    s.audio_delay_ns = audio_delay_ns_.load(std::memory_order_acquire);
    s.subtitle_delay_ns = subtitle_delay_ns_.load(std::memory_order_acquire);
    s.av_drift_ms = sync_.last_drift_ms();
    s.speed = target_speed_.load(std::memory_order_acquire);
    s.volume = volume();
    s.muted = muted();
    s.presented_frames = sync_.presented_frames();
    s.dropped_frames = sync_.dropped_frames();
    s.video_queue_fill = static_cast<uint32_t>(ready_video_slots_.available_read());
    s.audio_ring_fill_pct = static_cast<uint32_t>(
        (audio_ring_.available_read() * 100U) / kAudioRingSamples);
    s.hw_backend = hw_ctx_.backend();
    s.pixel_format = last_pixel_format_.load(std::memory_order_acquire);
    s.color_space = last_color_space_.load(std::memory_order_acquire);
    s.color_transfer = last_color_transfer_.load(std::memory_order_acquire);
    s.pacer = pacer_.telemetry();
    s.active_audio_track = active_audio_track_.load(std::memory_order_acquire);
    s.audio_track_count = static_cast<int32_t>(media_source_.info().audio_tracks.size());
    s.active_subtitle_track = active_subtitle_track_.load(std::memory_order_acquire);
    s.subtitle_track_count = static_cast<int32_t>(subtitle_tracks_.size());
    s.chapter_count = static_cast<int32_t>(media_source_.info().chapters.size());
    s.active_chapter = media_source_.chapter_index_at(s.position_ns);
    s.audio_backend = audio_sink_ ? audio_sink_->backend_name() : std::string_view{"None"};
    s.hw_decode_active = hw_decode_active_.load(std::memory_order_acquire);
    s.zero_copy_active = zero_copy_active_.load(std::memory_order_acquire);
    s.simd_avx2_active = dsp_chain_.avx2_active();
    s.night_mode_enabled = dsp_chain_.night_mode_enabled();
    s.paused = paused_.load(std::memory_order_acquire);
    s.eof = is_eof();
    return s;
}

void PlaybackEngine::audio_callback_trampoline(float* out,
                                               size_t frame_count,
                                               uint32_t channels,
                                               void* user_data) noexcept {
    auto* self = static_cast<PlaybackEngine*>(user_data);
    if (self != nullptr) {
        self->handle_audio_callback(out, frame_count, channels);
    }
}

// Runs on the audio callback thread when playback reaches `segment`.
void PlaybackEngine::apply_audio_segment(const AudioSegment& segment,
                                         uint64_t active_epoch) noexcept {
    current_segment_ = segment;
    audio_wait_until_ns_ = demux::kNoPtsNs;
    if (segment.epoch < active_epoch) {
        return; // Superseded by a newer seek; its samples are about to be discarded.
    }

    clock_.set_speed(segment.speed);
    if (segment.anchor_ns != demux::kNoPtsNs) {
        clock_.seek_ns(segment.anchor_ns);
        audio_clock_epoch_.store(segment.epoch, std::memory_order_release);
    }
    if (segment.pts_ns == demux::kNoPtsNs) {
        return;
    }
    const int64_t lead_in_ns = segment.pts_ns - clock_.submitted_ns();
    if (lead_in_ns > kAudioAlignToleranceNs) {
        audio_wait_until_ns_ = segment.pts_ns;
    } else if (lead_in_ns < -kAudioAlignToleranceNs) {
        clock_.seek_ns(segment.pts_ns); // Audio resumed late; it remains the master.
    }
}

// Fills up to `frame_count` frames and returns how many were produced. While paused, only samples
// made obsolete by a seek are dropped, so the decoder can already buffer the new position.
size_t PlaybackEngine::render_audio(float* out,
                                    size_t frame_count,
                                    size_t channels,
                                    bool paused) noexcept {
    const uint64_t active_epoch = seek_epoch_.load(std::memory_order_acquire);
    // Loaded before the segment queue is examined: a segment is always published before its
    // samples, so every sample counted here already has its segment visible.
    size_t available = audio_ring_.available_read();
    size_t done = 0;

    while (done < frame_count) {
        if (!has_next_segment_) {
            has_next_segment_ = audio_segments_.try_pop(next_segment_);
        }

        const bool stale =
            current_segment_.epoch == kNoEpoch || current_segment_.epoch < active_epoch;
        if (has_next_segment_ && next_segment_.start_sample == audio_samples_read_) {
            if (paused && next_segment_.epoch >= active_epoch) {
                break; // Playback resumes from here.
            }
            apply_audio_segment(next_segment_, active_epoch);
            has_next_segment_ = false;
            continue;
        }

        size_t in_segment = available;
        if (has_next_segment_) {
            in_segment = std::min(in_segment, next_segment_.start_sample - audio_samples_read_);
        }

        if (stale) {
            const size_t dropped = audio_ring_.discard(in_segment);
            if (dropped == 0) {
                break;
            }
            audio_samples_read_ += dropped;
            available -= dropped;
            continue;
        }
        if (paused) {
            break;
        }

        if (audio_wait_until_ns_ != demux::kNoPtsNs) {
            const size_t gap = media_ns_to_frames(audio_wait_until_ns_ - clock_.submitted_ns(),
                                                  current_segment_.speed,
                                                  audio_out_rate_);
            const size_t silent = std::min(gap, frame_count - done);
            if (silent == 0) {
                audio_wait_until_ns_ = demux::kNoPtsNs;
                continue;
            }
            std::memset(out + done * channels, 0, silent * channels * sizeof(float));
            clock_.advance_samples(silent);
            done += silent;
            continue;
        }

        const size_t frames = std::min(in_segment / channels, frame_count - done);
        if (frames == 0) {
            break;
        }
        const size_t popped =
            audio_ring_.pop(std::span<float>(out + done * channels, frames * channels));
        audio_samples_read_ += popped;
        available -= popped;
        clock_.advance_samples(popped / channels);
        done += popped / channels;
    }
    return done;
}

// OS Real-Time Audio Callback Thread: strictly noexcept, zero heap allocation, zero mutex.
void PlaybackEngine::handle_audio_callback(float* out,
                                           size_t frame_count,
                                           uint32_t channels) noexcept {
    if (channels == 0) {
        return;
    }
    const auto channel_count = static_cast<size_t>(channels);
    const bool paused = paused_.load(std::memory_order_acquire) ||
                        stop_requested_.load(std::memory_order_acquire);

    // Set here rather than in play()/pause() so the clock can never miss samples that a callback
    // already in progress has popped.
    clock_.set_paused(paused);

    const size_t done = render_audio(out, frame_count, channel_count, paused);
    if (done > 0) {
        dsp::AudioBufferView view{};
        view.interleaved = out;
        view.frame_count = done;
        view.channel_count = channels;
        view.sample_rate = static_cast<uint32_t>(audio_out_rate_);
        dsp_chain_.process(view);
    }
    if (done == frame_count) {
        return;
    }

    const size_t missing = frame_count - done;
    std::memset(out + done * channel_count, 0, missing * channel_count * sizeof(float));

    // When the audio track has nothing left to give but video does, silence keeps the clock
    // running. A plain underrun still holds it, so video waits for late audio.
    const bool out_of_audio = audio_eof_.load(std::memory_order_acquire) ||
                              audio_starved_.load(std::memory_order_acquire);
    if (!paused && has_video_ && out_of_audio && audio_ring_.empty() && !has_next_segment_ &&
        audio_segments_.empty() &&
        current_segment_.epoch == seek_epoch_.load(std::memory_order_acquire)) {
        clock_.advance_samples(missing);
    }
}

void PlaybackEngine::handle_pending_seek() {
    seek_in_flight_.store(true, std::memory_order_release);
    seek_requested_.store(false, std::memory_order_release);
    const int64_t target_ns = pending_seek_ns_.load(std::memory_order_acquire);
    const bool exact = pending_seek_picture_.load(std::memory_order_acquire) == SeekPicture::Exact;

    // Delayed sound and subtitles for the target lie further back in the file.
    const int64_t reach_back = std::max({int64_t{0},
                                         audio_delay_ns_.load(std::memory_order_acquire),
                                         subtitle_delay_ns_.load(std::memory_order_acquire)});
    if (auto res = media_source_.seek_ns(target_ns - reach_back); res.is_err()) {
        core::Logger::warn("demux", res.error().message);
    } else {
        const uint64_t epoch = media_source_.seek_epoch();
        seek_target_ns_.store(target_ns, std::memory_order_release);
        at_key_frame_.store(!exact, std::memory_order_release);
        seek_epoch_.store(epoch, std::memory_order_release);
        sync_.reset();
        demux_eof_.store(false, std::memory_order_release);
        video_eof_.store(!has_video_, std::memory_order_release);
        audio_eof_.store(!has_audio_, std::memory_order_release);

        if (has_video_) {
            video_pkt_queue_.flush_and_push_marker(epoch, exact ? target_ns : demux::kNoPtsNs);
        }
        if (has_audio_) {
            audio_pkt_queue_.flush_and_push_marker(epoch, target_ns);
        }
        if (subtitles_enabled_) {
            subtitle_pkt_queue_.flush_and_push_marker(epoch, target_ns);
        }
    }
    seek_in_flight_.store(false, std::memory_order_release);
}

bool PlaybackEngine::queue_media_packet(demux::BoundedPacketQueue& queue,
                                        demux::AVPacketPtr pkt,
                                        bool& starvation_reported) {
    const uint64_t epoch = seek_epoch_.load(std::memory_order_acquire);
    demux::QueuedPacket item{std::move(pkt), epoch, demux::PacketKind::Media};
    const bool is_video = &queue == &video_pkt_queue_;

    for (;;) {
        switch (queue.push_for(item, std::chrono::milliseconds(10), seek_requested_)) {
            case demux::PushResult::Aborted:
                return false;
            case demux::PushResult::Cancelled:
                return true; // A seek is about to discard this packet anyway.
            case demux::PushResult::Pushed:
                if (!is_video) {
                    starvation_reported = false;
                }
                return true;
            case demux::PushResult::TimedOut:
                break;
        }

        // Decoded pictures wait for the audio clock while the next audio packet sits behind more
        // video than the queue can hold (audio that starts late, ends early, or has a hole).
        // Without this marker both sides would wait for each other forever.
        constexpr size_t kWaitingPictures = 4;
        if (is_video && has_audio_ && !starvation_reported && audio_pkt_queue_.size() == 0 &&
            ready_video_slots_.available_read() >= kWaitingPictures) {
            starvation_reported = true;
            (void)audio_pkt_queue_.push(
                demux::QueuedPacket{nullptr, epoch, demux::PacketKind::Starved});
        }
    }
}

void PlaybackEngine::demux_thread_main() {
    constexpr int kMaxConsecutiveReadErrors = 50;
    int read_errors = 0;
    bool starvation_reported = false;

    while (!stop_requested_.load(std::memory_order_acquire)) {
        if (seek_requested_.load(std::memory_order_acquire)) {
            handle_pending_seek();
            read_errors = 0;
            starvation_reported = false;
            continue;
        }

        if (demux_eof_.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }

        auto pkt_res = media_source_.read_packet();
        if (pkt_res.is_err()) {
            if (pkt_res.error().code != core::ErrorCode::EndOfFile) {
                if (read_errors == 0) {
                    core::Logger::error("demux", pkt_res.error().message);
                }
                if (++read_errors < kMaxConsecutiveReadErrors) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    continue;
                }
                core::Logger::error("demux", "media is unreadable from here; ending playback");
            }

            const uint64_t epoch = seek_epoch_.load(std::memory_order_acquire);
            demux_eof_.store(true, std::memory_order_release);
            if (has_video_) {
                (void)video_pkt_queue_.push(
                    demux::QueuedPacket{nullptr, epoch, demux::PacketKind::EndOfStream});
            }
            if (has_audio_) {
                (void)audio_pkt_queue_.push(
                    demux::QueuedPacket{nullptr, epoch, demux::PacketKind::EndOfStream});
            }
            continue;
        }
        read_errors = 0;

        demux::AVPacketPtr pkt = std::move(pkt_res).value();
        const int stream_idx = pkt->stream_index;

        if (has_video_ && stream_idx == media_source_.video_stream_index()) {
            if (!queue_media_packet(video_pkt_queue_, std::move(pkt), starvation_reported)) {
                break;
            }
        } else if (has_audio_ && stream_idx == media_source_.audio_stream_index()) {
            if (!queue_media_packet(audio_pkt_queue_, std::move(pkt), starvation_reported)) {
                break;
            }
        } else if (subtitles_enabled_ && stream_idx == media_source_.subtitle_stream_index()) {
            subtitle_pkt_queue_.push_drop_oldest(
                demux::QueuedPacket{std::move(pkt),
                                    seek_epoch_.load(std::memory_order_acquire),
                                    demux::PacketKind::Media});
        }
    }
}

void PlaybackEngine::video_decode_thread_main() {
    uint64_t local_epoch = 0;

    while (!stop_requested_.load(std::memory_order_acquire)) {
        auto item_opt = video_pkt_queue_.pop();
        if (!item_opt.has_value()) {
            break;
        }

        demux::QueuedPacket item = std::move(*item_opt);
        if (item.kind == demux::PacketKind::Flush) {
            video_decoder_.flush();
            video_decoder_.set_discard_before_ns(item.target_ns);
            local_epoch = item.seek_epoch;
            video_eof_.store(false, std::memory_order_release);
            continue;
        }

        if (item.seek_epoch < seek_epoch_.load(std::memory_order_acquire)) {
            continue;
        }
        local_epoch = item.seek_epoch;

        const AVPacket* raw_pkt =
            item.kind == demux::PacketKind::EndOfStream ? nullptr : item.packet.get();

        bool packet_sent = false;
        while (!stop_requested_.load(std::memory_order_acquire)) {
            if (local_epoch < seek_epoch_.load(std::memory_order_acquire)) {
                break;
            }

            if (!packet_sent) {
                auto send_res = video_decoder_.send_packet(raw_pkt);
                if (send_res.is_err()) {
                    core::Logger::warn("decode.video", send_res.error().message);
                    break;
                }
                packet_sent = send_res.value();
            }

            bool drained_all = false;
            while (!stop_requested_.load(std::memory_order_acquire)) {
                if (local_epoch < seek_epoch_.load(std::memory_order_acquire)) {
                    drained_all = true;
                    break;
                }

                auto frame_handle = video_pool_.acquire();
                while (!frame_handle) {
                    if (stop_requested_.load(std::memory_order_acquire) ||
                        local_epoch < seek_epoch_.load(std::memory_order_acquire)) {
                        drained_all = true;
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    frame_handle = video_pool_.acquire();
                }
                if (drained_all) {
                    break;
                }

                video_decoder_.set_prefer_zero_copy(
                    zero_copy_allowed_.load(std::memory_order_relaxed));
                auto recv_res = video_decoder_.receive_frame(
                    *frame_handle, local_epoch, frame_handle.slot_index());
                if (recv_res.is_err()) {
                    frame_handle.reset();
                    core::Logger::warn("decode.video", recv_res.error().message);
                    drained_all = true;
                    break;
                }

                const decode::DecodeStatus status = recv_res.value();
                if (status == decode::DecodeStatus::FrameReady) {
                    hw_decode_active_.store(frame_handle->hw_decoded, std::memory_order_release);
                    zero_copy_active_.store(frame_handle->zero_copy, std::memory_order_release);
                    const auto reported_fmt =
                        frame_handle->format == decode::PixelFormat::D3D11Shared
                            ? frame_handle->hw_surface_format
                            : frame_handle->format;
                    last_pixel_format_.store(reported_fmt, std::memory_order_release);
                    last_color_space_.store(frame_handle->color_space, std::memory_order_release);
                    last_color_transfer_.store(frame_handle->color_transfer,
                                               std::memory_order_release);

                    // Only pop from free_video_slots_ (strict SPSC consumer) when ready to publish.
                    uint32_t slot_idx = 0;
                    while (!free_video_slots_.try_pop(slot_idx)) {
                        if (stop_requested_.load(std::memory_order_acquire) ||
                            local_epoch < seek_epoch_.load(std::memory_order_acquire)) {
                            frame_handle.reset();
                            drained_all = true;
                            break;
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    if (drained_all) {
                        break;
                    }

                    video_slots_[slot_idx] = std::move(frame_handle);
                    (void)ready_video_slots_.try_push(slot_idx);
                    continue;
                }

                frame_handle.reset();
                drained_all = status == decode::DecodeStatus::EndOfStream;
                break;
            }

            if (packet_sent || drained_all) {
                break;
            }
        }

        // Also reached when the decoder failed to drain, so an error cannot suppress EOF.
        if (item.kind == demux::PacketKind::EndOfStream &&
            local_epoch == seek_epoch_.load(std::memory_order_acquire)) {
            video_eof_.store(true, std::memory_order_release);
        }
    }
}

// Queues a timeline change at the current write position. Returns false when a newer seek or
// shutdown made it obsolete.
bool PlaybackEngine::publish_segment(const AudioTimeline& timeline,
                                     int64_t pts_ns,
                                     int64_t anchor_ns) {
    const AudioSegment segment{
        audio_samples_written_, timeline.epoch, pts_ns, anchor_ns, timeline.speed};
    while (!audio_segments_.try_push(segment)) {
        if (stop_requested_.load(std::memory_order_acquire) ||
            timeline.epoch < seek_epoch_.load(std::memory_order_acquire)) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

// Starts the clock at the seek target; audio beginning at `pts_ns` follows after any lead-in.
void PlaybackEngine::prime_audio_timeline(AudioTimeline& timeline, int64_t pts_ns) {
    if (timeline.primed) {
        return;
    }
    timeline.primed = publish_segment(timeline, pts_ns, timeline.target_ns);
    timeline.expected_pts_ns = pts_ns;
}

void PlaybackEngine::publish_audio(AudioTimeline& timeline,
                                   std::span<const float> pcm,
                                   int64_t pts_ns) {
    const auto channels = static_cast<size_t>(audio_out_channels_);
    const double speed = audio_decoder_.effective_speed();
    const size_t frames = pcm.size() / channels;
    if (frames == 0) {
        return;
    }
    if (pts_ns == demux::kNoPtsNs) {
        pts_ns = timeline.primed ? timeline.expected_pts_ns : timeline.target_ns;
    } else {
        pts_ns += timeline.delay_ns;
    }
    const int64_t end_ns = pts_ns + frames_to_media_ns(frames, speed, audio_out_rate_);

    if (!timeline.primed) {
        if (end_ns <= timeline.target_ns) {
            return; // Entirely before the seek target.
        }
        const size_t skip = std::min(
            frames - 1, media_ns_to_frames(timeline.target_ns - pts_ns, speed, audio_out_rate_));
        pcm = pcm.subspan(skip * channels);
        timeline.speed = speed;
        prime_audio_timeline(timeline, std::max(pts_ns, timeline.target_ns));
    } else {
        // A timestamp past the end of the file is damage, not a gap worth waiting out.
        const auto& info = media_source_.info();
        const bool plausible =
            info.duration_ns <= 0 ||
            pts_ns <= info.start_ns + info.duration_ns + std::max<int64_t>(0, timeline.delay_ns);
        const bool gap = plausible && pts_ns - timeline.expected_pts_ns > kAudioGapNs;
        if (gap || timeline.resync || speed != timeline.speed) {
            timeline.speed = speed;
            const int64_t align_pts = (gap || timeline.resync) ? pts_ns : demux::kNoPtsNs;
            if (!publish_segment(timeline, align_pts, demux::kNoPtsNs)) {
                return;
            }
        }
    }
    timeline.resync = false;
    timeline.expected_pts_ns = end_ns;
    audio_starved_.store(false, std::memory_order_release);

    while (!pcm.empty() && !stop_requested_.load(std::memory_order_acquire) &&
           timeline.epoch >= seek_epoch_.load(std::memory_order_acquire)) {
        const size_t pushed = audio_ring_.push(pcm);
        audio_samples_written_ += pushed;
        pcm = pcm.subspan(pushed);
        if (pushed == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
}

void PlaybackEngine::audio_decode_thread_main() {
    std::vector<float> pcm_scratch;
    pcm_scratch.reserve(8192);
    AudioTimeline timeline{};
    timeline.target_ns = media_source_.info().start_ns;

    while (!stop_requested_.load(std::memory_order_acquire)) {
        auto item_opt = audio_pkt_queue_.pop();
        if (!item_opt.has_value()) {
            break;
        }

        demux::QueuedPacket item = std::move(*item_opt);
        if (item.kind == demux::PacketKind::Flush) {
            const int32_t reopen_stream =
                pending_audio_stream_reopen_.exchange(-1, std::memory_order_acq_rel);
            if (reopen_stream >= 0) {
                if (const AVStream* st = media_source_.stream_at(reopen_stream); st != nullptr) {
                    auto res = audio_decoder_.open(st, audio_out_rate_, audio_out_channels_);
                    if (res.is_err()) {
                        core::Logger::warn("decode.audio", res.error().message);
                    }
                }
            } else {
                audio_decoder_.flush();
            }

            timeline = AudioTimeline{};
            timeline.epoch = item.seek_epoch;
            timeline.target_ns = item.target_ns;
            timeline.delay_ns = audio_delay_ns_.load(std::memory_order_acquire);
            audio_starved_.store(false, std::memory_order_release);
            audio_eof_.store(false, std::memory_order_release);
            continue;
        }

        if (item.seek_epoch < seek_epoch_.load(std::memory_order_acquire)) {
            continue;
        }

        if (item.kind == demux::PacketKind::Starved) {
            prime_audio_timeline(timeline, timeline.target_ns);
            timeline.resync = true;
            audio_starved_.store(true, std::memory_order_release);
            continue;
        }

        const bool end_of_stream = item.kind == demux::PacketKind::EndOfStream;
        const AVPacket* raw_pkt = end_of_stream ? nullptr : item.packet.get();
        if (audio_decoder_.is_open()) {
            (void)audio_decoder_.set_speed(target_speed_.load(std::memory_order_acquire));
        }

        bool packet_sent = false;
        while (audio_decoder_.is_open() && !stop_requested_.load(std::memory_order_acquire)) {
            if (timeline.epoch < seek_epoch_.load(std::memory_order_acquire)) {
                break;
            }

            if (!packet_sent) {
                auto send_res = audio_decoder_.send_packet(raw_pkt);
                if (send_res.is_err()) {
                    core::Logger::warn("decode.audio", send_res.error().message);
                    break;
                }
                packet_sent = send_res.value();
            }

            bool drained_all = false;
            while (!stop_requested_.load(std::memory_order_acquire)) {
                if (timeline.epoch < seek_epoch_.load(std::memory_order_acquire)) {
                    drained_all = true;
                    break;
                }

                int64_t pts_ns = demux::kNoPtsNs;
                auto recv_res = audio_decoder_.receive_pcm(pcm_scratch, pts_ns);
                if (recv_res.is_err()) {
                    core::Logger::warn("decode.audio", recv_res.error().message);
                    drained_all = true;
                    break;
                }

                const decode::DecodeStatus status = recv_res.value();
                if (status == decode::DecodeStatus::FrameReady) {
                    publish_audio(timeline, pcm_scratch, pts_ns);
                    continue;
                }

                drained_all = status == decode::DecodeStatus::EndOfStream;
                break;
            }

            if (packet_sent || drained_all) {
                break;
            }
        }

        if (end_of_stream && timeline.epoch == seek_epoch_.load(std::memory_order_acquire)) {
            // With no audio after the seek target, the clock still has to start for the video.
            prime_audio_timeline(timeline, timeline.target_ns);
            audio_eof_.store(true, std::memory_order_release);
        }
    }
}

void PlaybackEngine::drain_video_slots() noexcept {
    pending_video_frame_.reset();
    uint32_t slot_idx = 0;
    while (ready_video_slots_.try_pop(slot_idx)) {
        video_slots_[slot_idx].reset();
    }
    for (auto& slot : video_slots_) {
        slot.reset();
    }
    ready_video_slots_.reset();
    free_video_slots_.reset();
}

} // namespace koyuki::app
