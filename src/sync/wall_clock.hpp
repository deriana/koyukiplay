#pragma once

#include <cstdint>

namespace koyuki::sync {

// Monotonic media clock for files without an audio stream. Owned by a single thread; callers pass
// the current steady-clock time so behavior is deterministic under test.
class WallClock {
public:
    void start(int64_t pts_ns, int64_t steady_now_ns) noexcept {
        base_pts_ns_ = pts_ns;
        anchor_ns_ = steady_now_ns;
    }

    void set_paused(bool paused, int64_t steady_now_ns) noexcept {
        start(now_ns(steady_now_ns), steady_now_ns);
        paused_ = paused;
    }

    void set_speed(double speed, int64_t steady_now_ns) noexcept {
        start(now_ns(steady_now_ns), steady_now_ns);
        speed_ = speed;
    }

    [[nodiscard]] int64_t now_ns(int64_t steady_now_ns) const noexcept {
        if (paused_ || steady_now_ns <= anchor_ns_) {
            return base_pts_ns_;
        }
        const auto elapsed = static_cast<double>(steady_now_ns - anchor_ns_);
        return base_pts_ns_ + static_cast<int64_t>(elapsed * speed_);
    }

private:
    int64_t base_pts_ns_{0};
    int64_t anchor_ns_{0};
    double speed_{1.0};
    bool paused_{false};
};

} // namespace koyuki::sync
