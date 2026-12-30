#include "sync/av_synchronizer.hpp"

namespace koyuki::sync {

SyncDecision AvSynchronizer::evaluate(int64_t video_pts_ns, int64_t audio_clock_ns) noexcept {
    const int64_t delta_ns = video_pts_ns - audio_clock_ns;

    if (delta_ns > kSyncToleranceNs) {
        return SyncDecision{SyncAction::Wait, delta_ns, delta_ns};
    }

    const double drift_ms = static_cast<double>(delta_ns) / 1'000'000.0;
    last_drift_ms_.store(drift_ms, std::memory_order_release);

    if (delta_ns < kDropThresholdNs) {
        dropped_frames_.fetch_add(1, std::memory_order_relaxed);
        return SyncDecision{SyncAction::Drop, delta_ns, 0};
    }

    presented_frames_.fetch_add(1, std::memory_order_relaxed);
    if (delta_ns < -kSyncToleranceNs) {
        return SyncDecision{SyncAction::PresentImmediate, delta_ns, 0};
    }

    return SyncDecision{SyncAction::Present, delta_ns, 0};
}

void AvSynchronizer::reset() noexcept {
    last_drift_ms_.store(0.0, std::memory_order_release);
}

} // namespace koyuki::sync
