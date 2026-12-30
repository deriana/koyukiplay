#pragma once

#include <atomic>
#include <cstdint>

namespace koyuki::sync {

struct PacerTelemetry {
    double display_hz{60.0};
    double content_fps{23.976};
    double frame_jitter_ms{0.0};
    float blend_alpha{1.0f};
    bool interpolation_enabled{false};
    bool pulldown_mismatch{false};
};

// Display-aware 23.976 fps frame pacer (PRD §4.2.3 & §8 Phase 3):
// - Detects monitor refresh rate vs content FPS mismatch (e.g. 23.976 fps on 60 Hz)
// - Computes temporal interpolation blend alpha between consecutive frames for smooth panning
// - Measures live vsync frame time jitter (ms) for the Technical Telemetry HUD
class FramePacer {
public:
    FramePacer() noexcept = default;

    void configure(double display_hz, double content_fps) noexcept;
    void set_interpolation_enabled(bool enabled) noexcept;
    void toggle_interpolation() noexcept;
    void reset() noexcept;

    // Called when a newly decoded video frame is promoted to current.
    void on_video_frame(int64_t frame_pts_ns) noexcept;

    // Called once per display vsync tick with monotonic timestamp in nanoseconds.
    void on_display_tick(int64_t steady_now_ns) noexcept;

    // Computes temporal blend weight [0..1] between previous frame (0) and current frame (1).
    [[nodiscard]] float compute_blend_alpha(int64_t media_clock_ns) noexcept;

    [[nodiscard]] bool is_interpolation_enabled() const noexcept {
        return interpolation_enabled_.load(std::memory_order_acquire);
    }

    // How long before its own timestamp a frame must be presented. While interpolating, the blend
    // runs from the previous frame and reaches the current one exactly at its timestamp.
    [[nodiscard]] int64_t presentation_lead_ns() const noexcept;

    [[nodiscard]] bool has_pulldown_mismatch() const noexcept;
    [[nodiscard]] double frame_jitter_ms() const noexcept {
        return jitter_ms_.load(std::memory_order_acquire);
    }
    [[nodiscard]] PacerTelemetry telemetry() const noexcept;

private:
    static constexpr int64_t kMaxInterpIntervalNs = 150'000'000LL; // 150 ms discontinuity guard

    std::atomic<double> display_hz_{60.0};
    std::atomic<double> content_fps_{23.976};
    std::atomic<bool> interpolation_enabled_{false};
    std::atomic<double> jitter_ms_{0.0};
    std::atomic<float> last_blend_alpha_{1.0f};

    int64_t prev_frame_pts_ns_{0};
    int64_t curr_frame_pts_ns_{0};
    bool has_prev_frame_{false};
    bool has_curr_frame_{false};

    int64_t last_tick_ns_{0};
    bool has_last_tick_{false};
};

} // namespace koyuki::sync
