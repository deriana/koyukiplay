#include "app/playback_engine.hpp"

#include "audio/miniaudio_sink.hpp"
#include "core/logger.hpp"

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

} // namespace

PlaybackEngine::PlaybackEngine(std::unique_ptr<audio::IAudioSink> audio_sink)
    : audio_sink_(audio_sink ? std::move(audio_sink) : audio::create_native_audio_sink()),
      custom_audio_sink_(audio_sink != nullptr) {}

PlaybackEngine::~PlaybackEngine() noexcept {
    close();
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
    subtitles_enabled_ = options.enable_subtitles;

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

        auto sink_res = audio_sink_->open(requested_spec, &audio_callback_trampoline, this);
        if (sink_res.is_err() && !custom_audio_sink_) {
            core::Logger::warn("audio", "native audio sink failed; falling back to miniaudio");
            audio_sink_ = std::make_unique<audio::MiniaudioSink>();
            sink_res = audio_sink_->open(requested_spec, &audio_callback_trampoline, this);
        }
        if (sink_res.is_err()) {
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
        clock_.reset(0);
    } else {
        clock_.configure(kOutRate, 0);
        clock_.reset(0);
        video_only_base_pts_ns_ = 0;
        video_only_anchor_ns_ = steady_now_ns();
    }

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

    video_pkt_queue_.reset_abort();
    audio_pkt_queue_.reset_abort();
    subtitle_pkt_queue_.reset_abort();

    stop_requested_.store(false, std::memory_order_release);
    paused_.store(false, std::memory_order_release);
    seek_requested_.store(false, std::memory_order_release);
    seek_epoch_.store(0, std::memory_order_release);
    target_speed_.store(1.0, std::memory_order_release);
    audio_clock_primed_.store(false, std::memory_order_release);
    audio_flush_requested_.store(false, std::memory_order_release);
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

    hw_decode_active_.store(false, std::memory_order_release);
    zero_copy_active_.store(false, std::memory_order_release);
    active_audio_track_.store(-1, std::memory_order_release);
    active_subtitle_track_.store(-1, std::memory_order_release);
    has_video_ = false;
    has_audio_ = false;
}

void PlaybackEngine::play() noexcept {
    if (!has_audio_ && paused_.load(std::memory_order_acquire)) {
        video_only_anchor_ns_ = steady_now_ns();
    }
    paused_.store(false, std::memory_order_release);
    clock_.set_paused(false);
}

void PlaybackEngine::pause() noexcept {
    if (!has_audio_ && !paused_.load(std::memory_order_acquire)) {
        const int64_t elapsed = steady_now_ns() - video_only_anchor_ns_;
        video_only_base_pts_ns_ +=
            static_cast<int64_t>(static_cast<double>(elapsed) * clock_.speed());
    }
    paused_.store(true, std::memory_order_release);
    clock_.set_paused(true);
}

void PlaybackEngine::toggle_pause() noexcept {
    if (paused_.load(std::memory_order_acquire)) {
        play();
    } else {
        pause();
    }
}

void PlaybackEngine::seek_ns(int64_t target_ns) noexcept {
    if (!open_.load(std::memory_order_acquire)) {
        return;
    }
    const int64_t duration = media_source_.info().duration_ns;
    int64_t clamped = std::max<int64_t>(0, target_ns);
    if (duration > 0) {
        clamped = std::min(clamped, duration);
    }

    pending_seek_ns_.store(clamped, std::memory_order_release);
    seek_requested_.store(true, std::memory_order_release);

    // Wake demuxer immediately if it is blocked on a full bounded packet queue.
    video_pkt_queue_.flush();
    audio_pkt_queue_.flush();
    subtitle_pkt_queue_.flush();
}

void PlaybackEngine::seek_relative_ns(int64_t delta_ns) noexcept {
    seek_ns(clock_.now_ns() + delta_ns);
}

void PlaybackEngine::set_speed(double speed) noexcept {
    if (!std::isfinite(speed)) {
        return;
    }
    const double clamped = std::clamp(speed, 0.5, 2.0);
    if (!has_audio_ && !paused_.load(std::memory_order_acquire)) {
        const int64_t now = steady_now_ns();
        video_only_base_pts_ns_ +=
            static_cast<int64_t>(static_cast<double>(now - video_only_anchor_ns_) * clock_.speed());
        video_only_anchor_ns_ = now;
    }
    target_speed_.store(clamped, std::memory_order_release);
    clock_.set_speed(clamped);
}

bool PlaybackEngine::next_chapter() noexcept {
    const auto& chapters = media_source_.info().chapters;
    if (chapters.empty()) {
        return false;
    }
    const int32_t cur = media_source_.chapter_index_at(clock_.now_ns());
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
    const int64_t now_ns = clock_.now_ns();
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
    seek_ns(clock_.now_ns());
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
    auto sel_res = media_source_.select_subtitle_track(track_index);
    if (sel_res.is_err()) {
        return sel_res.error();
    }

    active_subtitle_track_.store(track_index, std::memory_order_release);
    subtitle_track_dirty_.store(true, std::memory_order_release);
    subtitle_pkt_queue_.flush();

    // When enabling a subtitle track mid-playback, re-demux from current PTS so active lines appear.
    if (track_index >= 0 && clock_.now_ns() > 250'000'000LL) {
        seek_ns(clock_.now_ns());
    }
    return core::Result<void>::ok();
}

void PlaybackEngine::cycle_subtitle_track() {
    const auto count = static_cast<int32_t>(media_source_.info().subtitle_tracks.size());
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
    return pacer_.compute_blend_alpha(
        has_audio_ ? clock_.interpolated_now_ns() : video_only_base_pts_ns_);
}

core::FramePool<decode::VideoFrame>::Handle PlaybackEngine::poll_video_frame() noexcept {
    if (!open_.load(std::memory_order_acquire) || !has_video_) {
        return {};
    }

    if (paused_.load(std::memory_order_acquire)) {
        return {};
    }

    const uint64_t active_epoch = seek_epoch_.load(std::memory_order_acquire);

    for (;;) {
        if (!pending_video_frame_) {
            uint32_t slot_idx = 0;
            if (!ready_video_slots_.try_pop(slot_idx)) {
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

        int64_t master_clock_ns = 0;
        if (has_audio_) {
            if (!audio_clock_primed_.load(std::memory_order_acquire)) {
                return {};
            }
            master_clock_ns = clock_.interpolated_now_ns();
        } else {
            const int64_t elapsed = steady_now_ns() - video_only_anchor_ns_;
            master_clock_ns = video_only_base_pts_ns_ +
                              static_cast<int64_t>(static_cast<double>(elapsed) * clock_.speed());
        }

        const sync::SyncDecision decision =
            sync_.evaluate(pending_video_frame_->pts_ns, master_clock_ns);

        switch (decision.action) {
            case sync::SyncAction::Wait:
                return {};
            case sync::SyncAction::Drop:
                pending_video_frame_.reset();
                continue;
            case sync::SyncAction::Present:
            case sync::SyncAction::PresentImmediate:
                pacer_.on_video_frame(pending_video_frame_->pts_ns);
                return std::move(pending_video_frame_);
        }
    }
}

void PlaybackEngine::reload_subtitle_track_on_render_thread(int32_t track_index) noexcept {
    if (!ass_renderer_.is_initialized()) {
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

    // Drain any demuxed subtitle packets non-blockingly on the render thread.
    while (auto item_opt = subtitle_pkt_queue_.try_pop()) {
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
            ass_renderer_.process_packet(
                std::span<const uint8_t>(item.packet->data, static_cast<size_t>(item.packet->size)),
                pts_ns,
                dur_ns);
        }
    }

    const int64_t pts_ns = has_audio_ ? clock_.now_ns() : video_only_base_pts_ns_;
    (void)ass_renderer_.render(pts_ns, display_w, display_h, subtitle_overlay_);
    return subtitle_overlay_.has_content ? &subtitle_overlay_ : nullptr;
}

bool PlaybackEngine::is_eof() const noexcept {
    return demux_eof_.load(std::memory_order_acquire) &&
           video_eof_.load(std::memory_order_acquire) &&
           audio_eof_.load(std::memory_order_acquire) &&
           ready_video_slots_.empty() &&
           audio_ring_.empty();
}

PlaybackStats PlaybackEngine::stats() const noexcept {
    PlaybackStats s{};
    s.position_ns = has_audio_ ? clock_.now_ns() : video_only_base_pts_ns_;
    s.duration_ns = media_source_.info().duration_ns;
    s.av_drift_ms = sync_.last_drift_ms();
    s.speed = clock_.speed();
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
    s.subtitle_track_count = static_cast<int32_t>(media_source_.info().subtitle_tracks.size());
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

// OS Real-Time Audio Callback Thread: strictly noexcept, zero heap allocation, zero mutex.
void PlaybackEngine::handle_audio_callback(float* out,
                                           size_t frame_count,
                                           uint32_t channels) noexcept {
    const size_t total_samples = frame_count * static_cast<size_t>(channels);

    if (audio_flush_requested_.load(std::memory_order_acquire)) {
        // Consumer-side lock-free drain preserves strict SPSC ownership of read_pos_.
        std::array<float, 512> discard{};
        while (audio_ring_.pop(discard) > 0) {
        }
        audio_flush_requested_.store(false, std::memory_order_release);
        std::memset(out, 0, total_samples * sizeof(float));
        return;
    }

    if (paused_.load(std::memory_order_acquire) ||
        stop_requested_.load(std::memory_order_acquire)) {
        std::memset(out, 0, total_samples * sizeof(float));
        return;
    }

    const size_t popped = audio_ring_.pop(std::span<float>(out, total_samples));
    if (popped < total_samples) {
        std::memset(out + popped, 0, (total_samples - popped) * sizeof(float));
    }

    const size_t frames_played = channels > 0 ? popped / static_cast<size_t>(channels) : 0;
    if (frames_played > 0) {
        dsp::AudioBufferView view{};
        view.interleaved = out;
        view.frame_count = frames_played;
        view.channel_count = channels;
        view.sample_rate = static_cast<uint32_t>(audio_out_rate_);
        dsp_chain_.process(view);
        clock_.advance_samples(frames_played);
    }
}

void PlaybackEngine::demux_thread_main() {
    while (!stop_requested_.load(std::memory_order_acquire)) {
        if (seek_requested_.exchange(false, std::memory_order_acq_rel)) {
            const int64_t target_ns = pending_seek_ns_.load(std::memory_order_acquire);
            auto seek_res = media_source_.seek_ns(target_ns);
            if (seek_res.is_ok()) {
                const uint64_t epoch = media_source_.seek_epoch();
                seek_epoch_.store(epoch, std::memory_order_release);
                clock_.seek_ns(target_ns);
                audio_clock_primed_.store(false, std::memory_order_release);
                sync_.reset();
                demux_eof_.store(false, std::memory_order_release);
                video_eof_.store(!has_video_, std::memory_order_release);
                audio_eof_.store(!has_audio_, std::memory_order_release);

                if (!has_audio_) {
                    video_only_base_pts_ns_ = target_ns;
                    video_only_anchor_ns_ = steady_now_ns();
                }

                if (has_video_) {
                    video_pkt_queue_.flush_and_push_marker(epoch);
                }
                if (has_audio_) {
                    audio_pkt_queue_.flush_and_push_marker(epoch);
                }
                if (subtitles_enabled_) {
                    subtitle_pkt_queue_.flush_and_push_marker(epoch);
                }
            }
            continue;
        }

        if (demux_eof_.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }

        auto pkt_res = media_source_.read_packet();
        if (pkt_res.is_err()) {
            if (pkt_res.error().code == core::ErrorCode::EndOfFile) {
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
            } else {
                core::Logger::error("demux", pkt_res.error().message);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            continue;
        }

        demux::AVPacketPtr pkt = std::move(pkt_res).value();
        const uint64_t epoch = seek_epoch_.load(std::memory_order_acquire);
        const int stream_idx = pkt->stream_index;

        if (has_video_ && stream_idx == media_source_.video_stream_index()) {
            if (!video_pkt_queue_.push(
                    demux::QueuedPacket{std::move(pkt), epoch, demux::PacketKind::Media})) {
                break;
            }
        } else if (has_audio_ && stream_idx == media_source_.audio_stream_index()) {
            if (!audio_pkt_queue_.push(
                    demux::QueuedPacket{std::move(pkt), epoch, demux::PacketKind::Media})) {
                break;
            }
        } else if (subtitles_enabled_ && stream_idx == media_source_.subtitle_stream_index()) {
            (void)subtitle_pkt_queue_.push(
                demux::QueuedPacket{std::move(pkt), epoch, demux::PacketKind::Media});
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
                if (status == decode::DecodeStatus::EndOfStream) {
                    video_eof_.store(true, std::memory_order_release);
                    drained_all = true;
                }
                break;
            }

            if (packet_sent || drained_all) {
                break;
            }
        }
    }
}

void PlaybackEngine::audio_decode_thread_main() {
    std::vector<float> pcm_scratch;
    pcm_scratch.reserve(8192);
    uint64_t local_epoch = 0;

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

            local_epoch = item.seek_epoch;
            audio_eof_.store(false, std::memory_order_release);
            audio_clock_primed_.store(false, std::memory_order_release);

            if (audio_sink_ && audio_sink_->is_running()) {
                audio_flush_requested_.store(true, std::memory_order_release);
                const auto deadline =
                    std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
                while (audio_flush_requested_.load(std::memory_order_acquire) &&
                       !stop_requested_.load(std::memory_order_acquire) &&
                       std::chrono::steady_clock::now() < deadline) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            } else {
                audio_ring_.reset();
            }
            continue;
        }

        if (item.seek_epoch < seek_epoch_.load(std::memory_order_acquire)) {
            continue;
        }
        local_epoch = item.seek_epoch;

        (void)audio_decoder_.set_speed(target_speed_.load(std::memory_order_acquire));

        const AVPacket* raw_pkt =
            item.kind == demux::PacketKind::EndOfStream ? nullptr : item.packet.get();

        bool packet_sent = false;
        while (!stop_requested_.load(std::memory_order_acquire)) {
            if (local_epoch < seek_epoch_.load(std::memory_order_acquire)) {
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
                if (local_epoch < seek_epoch_.load(std::memory_order_acquire)) {
                    drained_all = true;
                    break;
                }

                int64_t pts_ns = 0;
                auto recv_res = audio_decoder_.receive_pcm(pcm_scratch, pts_ns);
                if (recv_res.is_err()) {
                    core::Logger::warn("decode.audio", recv_res.error().message);
                    drained_all = true;
                    break;
                }

                const decode::DecodeStatus status = recv_res.value();
                if (status == decode::DecodeStatus::FrameReady) {
                    if (!audio_clock_primed_.load(std::memory_order_acquire)) {
                        // Anchor master clock to actual decoded audio PTS after open/seek.
                        clock_.seek_ns(pts_ns);
                        audio_clock_primed_.store(true, std::memory_order_release);
                    }

                    size_t offset = 0;
                    while (offset < pcm_scratch.size() &&
                           !stop_requested_.load(std::memory_order_acquire) &&
                           local_epoch >= seek_epoch_.load(std::memory_order_acquire)) {
                        const size_t pushed = audio_ring_.push(
                            std::span<const float>(pcm_scratch.data() + offset,
                                                   pcm_scratch.size() - offset));
                        offset += pushed;
                        if (pushed == 0) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(1));
                        }
                    }
                    continue;
                }

                if (status == decode::DecodeStatus::EndOfStream) {
                    audio_eof_.store(true, std::memory_order_release);
                    drained_all = true;
                }
                break;
            }

            if (packet_sent || drained_all) {
                break;
            }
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
