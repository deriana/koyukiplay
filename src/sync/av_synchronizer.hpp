#pragma once

#include <atomic>
#include <cstdint>

namespace koyuki::sync {

enum class SyncAction : uint8_t {
    Present = 0,          // |delta| <= 15 ms: display on schedule
    Wait = 1,             // delta > +15 ms: hold frame until audio clock catches up
    PresentImmediate = 2, // -80 ms <= delta < -15 ms: display immediately
    Drop = 3,             // delta < -80 ms: graceful frame drop
};

struct SyncDecision {
    SyncAction action{SyncAction::Present};
    int64_t delta_ns{0};
    int64_t wait_ns{0};
};

// Audio-master A/V sync policy implementing PRD §3.3 thresholds.
// Lock-free and zero-allocation; safe to evaluate every render frame.
class AvSynchronizer {
public:
    static constexpr int64_t kSyncToleranceNs = 15'000'000LL;  // +/- 15 ms
    static constexpr int64_t kDropThresholdNs = -80'000'000LL; // -80 ms

    AvSynchronizer() noexcept = default;

    [[nodiscard]] SyncDecision evaluate(int64_t video_pts_ns, int64_t audio_clock_ns) noexcept;

    void reset() noexcept;

    [[nodiscard]] double last_drift_ms() const noexcept {
        return last_drift_ms_.load(std::memory_order_acquire);
    }

    [[nodiscard]] uint64_t dropped_frames() const noexcept {
        return dropped_frames_.load(std::memory_order_acquire);
    }

    [[nodiscard]] uint64_t presented_frames() const noexcept {
        return presented_frames_.load(std::memory_order_acquire);
    }

private:
    std::atomic<double> last_drift_ms_{0.0};
    std::atomic<uint64_t> dropped_frames_{0};
    std::atomic<uint64_t> presented_frames_{0};
};

} // namespace koyuki::sync
