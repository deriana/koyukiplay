#include "sync/frame_pacer.hpp"

#include <algorithm>
#include <cmath>

namespace koyuki::sync {

void FramePacer::configure(double display_hz, double content_fps) noexcept {
    if (std::isfinite(display_hz) && display_hz >= 23.0 && display_hz <= 500.0) {
        display_hz_.store(display_hz, std::memory_order_release);
    }
    if (std::isfinite(content_fps) && content_fps >= 1.0 && content_fps <= 240.0) {
        content_fps_.store(content_fps, std::memory_order_release);
    }
}

void FramePacer::set_interpolation_enabled(bool enabled) noexcept {
    interpolation_enabled_.store(enabled, std::memory_order_release);
}

void FramePacer::toggle_interpolation() noexcept {
    const bool cur = interpolation_enabled_.load(std::memory_order_acquire);
    interpolation_enabled_.store(!cur, std::memory_order_release);
}

void FramePacer::reset() noexcept {
    prev_frame_pts_ns_ = 0;
    curr_frame_pts_ns_ = 0;
    has_prev_frame_ = false;
    has_curr_frame_ = false;
    last_tick_ns_ = 0;
    has_last_tick_ = false;
    jitter_ms_.store(0.0, std::memory_order_release);
    last_blend_alpha_.store(1.0f, std::memory_order_release);
}

void FramePacer::on_video_frame(int64_t frame_pts_ns) noexcept {
    if (has_curr_frame_) {
        prev_frame_pts_ns_ = curr_frame_pts_ns_;
        has_prev_frame_ = true;
    }
    curr_frame_pts_ns_ = frame_pts_ns;
    has_curr_frame_ = true;
}

void FramePacer::on_display_tick(int64_t steady_now_ns) noexcept {
    if (!has_last_tick_) {
        last_tick_ns_ = steady_now_ns;
        has_last_tick_ = true;
        return;
    }

    const int64_t dt_ns = steady_now_ns - last_tick_ns_;
    last_tick_ns_ = steady_now_ns;
    if (dt_ns <= 0 || dt_ns > 250'000'000LL) {
        return;
    }

    const double hz = display_hz_.load(std::memory_order_acquire);
    const double expected_ms = 1000.0 / std::max(hz, 24.0);
    const double actual_ms = static_cast<double>(dt_ns) / 1'000'000.0;
    const double instant_jitter = std::abs(actual_ms - expected_ms);

    // Exponential moving average keeps HUD jitter readout responsive yet readable.
    const double prev_jitter = jitter_ms_.load(std::memory_order_relaxed);
    const double smoothed = prev_jitter * 0.85 + instant_jitter * 0.15;
    jitter_ms_.store(smoothed, std::memory_order_release);
}

float FramePacer::compute_blend_alpha(int64_t media_clock_ns) noexcept {
    if (!interpolation_enabled_.load(std::memory_order_acquire) || !has_prev_frame_ ||
        !has_curr_frame_) {
        last_blend_alpha_.store(1.0f, std::memory_order_release);
        return 1.0f;
    }

    const int64_t interval_ns = curr_frame_pts_ns_ - prev_frame_pts_ns_;
    if (interval_ns <= 0 || interval_ns > kMaxInterpIntervalNs) {
        // Discontinuity (seek or chapter jump): snap cleanly to current frame.
        last_blend_alpha_.store(1.0f, std::memory_order_release);
        return 1.0f;
    }

    const double raw =
        static_cast<double>(media_clock_ns - prev_frame_pts_ns_) / static_cast<double>(interval_ns);
    const float alpha = static_cast<float>(std::clamp(raw, 0.0, 1.0));
    last_blend_alpha_.store(alpha, std::memory_order_release);
    return alpha;
}

int64_t FramePacer::presentation_lead_ns() const noexcept {
    if (!is_interpolation_enabled()) {
        return 0;
    }
    const auto interval_ns =
        static_cast<int64_t>(1e9 / content_fps_.load(std::memory_order_acquire));
    return interval_ns <= kMaxInterpIntervalNs ? interval_ns : 0;
}

bool FramePacer::has_pulldown_mismatch() const noexcept {
    const double hz = display_hz_.load(std::memory_order_acquire);
    const double fps = content_fps_.load(std::memory_order_acquire);
    if (fps <= 0.0 || hz <= 0.0) {
        return false;
    }
    const double ratio = hz / fps;
    const double nearest_int = std::round(ratio);
    return std::abs(ratio - nearest_int) > 0.05;
}

PacerTelemetry FramePacer::telemetry() const noexcept {
    PacerTelemetry t{};
    t.display_hz = display_hz_.load(std::memory_order_acquire);
    t.content_fps = content_fps_.load(std::memory_order_acquire);
    t.frame_jitter_ms = jitter_ms_.load(std::memory_order_acquire);
    t.blend_alpha = last_blend_alpha_.load(std::memory_order_acquire);
    t.interpolation_enabled = interpolation_enabled_.load(std::memory_order_acquire);
    t.pulldown_mismatch = has_pulldown_mismatch();
    return t;
}

} // namespace koyuki::sync
