#include "core/media_clock.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace koyuki::core {

namespace {

[[nodiscard]] int64_t steady_clock_ns() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
}

} // namespace

MediaClock::MediaClock(uint32_t sample_rate, int64_t hw_latency_ns) noexcept {
    configure(sample_rate, hw_latency_ns);
}

void MediaClock::configure(uint32_t sample_rate, int64_t hw_latency_ns) noexcept {
    if (sample_rate > 0) {
        sample_rate_.store(sample_rate, std::memory_order_release);
    }
    set_hw_latency_ns(hw_latency_ns);
}

void MediaClock::set_hw_latency_ns(int64_t hw_latency_ns) noexcept {
    const int64_t clamped = hw_latency_ns < 0 ? 0 : hw_latency_ns;
    hw_latency_ns_.store(clamped, std::memory_order_release);
}

void MediaClock::seek_ns(int64_t target_pts_ns) noexcept {
    base_pts_ns_.store(target_pts_ns, std::memory_order_release);
    current_pts_ns_.store(target_pts_ns, std::memory_order_release);
    samples_played_.store(0, std::memory_order_release);
    last_advance_steady_ns_.store(0, std::memory_order_release);
    // Epoch increment signals the audio callback thread to clear its sub-nanosecond carry.
    reset_epoch_.fetch_add(1, std::memory_order_acq_rel);
}

void MediaClock::reset(int64_t start_pts_ns) noexcept {
    paused_.store(false, std::memory_order_release);
    speed_.store(1.0, std::memory_order_release);
    seek_ns(start_pts_ns);
}

void MediaClock::set_paused(bool paused) noexcept {
    paused_.store(paused, std::memory_order_release);
}

void MediaClock::set_speed(double speed) noexcept {
    if (!std::isfinite(speed)) {
        return;
    }
    const double clamped = std::clamp(speed, kMinSpeed, kMaxSpeed);
    speed_.store(clamped, std::memory_order_release);
}

void MediaClock::advance_samples(uint64_t frames) noexcept {
    if (frames == 0 || paused_.load(std::memory_order_acquire)) {
        return;
    }

    const uint64_t epoch = reset_epoch_.load(std::memory_order_acquire);
    if (epoch != audio_seen_epoch_) {
        audio_seen_epoch_ = epoch;
        fractional_ns_ = 0.0;
    }

    const uint32_t sr = sample_rate_.load(std::memory_order_acquire);
    if (sr == 0) {
        return;
    }

    const double spd = speed_.load(std::memory_order_acquire);
    const double exact_ns =
        (static_cast<double>(frames) * 1'000'000'000.0 * spd) / static_cast<double>(sr) +
        fractional_ns_;
    const auto whole_ns = static_cast<int64_t>(exact_ns);
    fractional_ns_ = exact_ns - static_cast<double>(whole_ns);

    samples_played_.fetch_add(frames, std::memory_order_relaxed);
    current_pts_ns_.fetch_add(whole_ns, std::memory_order_release);
    last_advance_steady_ns_.store(steady_clock_ns(), std::memory_order_release);
}

int64_t MediaClock::now_ns() const noexcept {
    const int64_t pts = current_pts_ns_.load(std::memory_order_acquire);
    const int64_t base = base_pts_ns_.load(std::memory_order_acquire);
    const int64_t latency = hw_latency_ns_.load(std::memory_order_acquire);
    const double spd = speed_.load(std::memory_order_acquire);

    const auto latency_media_ns = static_cast<int64_t>(static_cast<double>(latency) * spd);
    const int64_t compensated = pts - latency_media_ns;
    return compensated < base ? base : compensated;
}

int64_t MediaClock::interpolated_now_ns() const noexcept {
    const int64_t base_now = now_ns();
    if (paused_.load(std::memory_order_acquire) ||
        samples_played_.load(std::memory_order_acquire) == 0) {
        return base_now;
    }
    const int64_t last_ns = last_advance_steady_ns_.load(std::memory_order_acquire);
    if (last_ns <= 0) {
        return base_now;
    }
    const int64_t wall_delta = steady_clock_ns() - last_ns;
    if (wall_delta <= 0) {
        return base_now;
    }
    // Cap interpolation to 25 ms so underruns or paused sinks never let the clock run away.
    constexpr int64_t kMaxInterpNs = 25'000'000LL;
    const int64_t clamped_wall = std::min(wall_delta, kMaxInterpNs);
    const double spd = speed_.load(std::memory_order_acquire);
    return base_now + static_cast<int64_t>(static_cast<double>(clamped_wall) * spd);
}

int64_t MediaClock::submitted_ns() const noexcept {
    return current_pts_ns_.load(std::memory_order_acquire);
}

int64_t MediaClock::base_pts_ns() const noexcept {
    return base_pts_ns_.load(std::memory_order_acquire);
}

uint64_t MediaClock::samples_played() const noexcept {
    return samples_played_.load(std::memory_order_acquire);
}

double MediaClock::speed() const noexcept {
    return speed_.load(std::memory_order_acquire);
}

bool MediaClock::is_paused() const noexcept {
    return paused_.load(std::memory_order_acquire);
}

uint32_t MediaClock::sample_rate() const noexcept {
    return sample_rate_.load(std::memory_order_acquire);
}

int64_t MediaClock::hw_latency_ns() const noexcept {
    return hw_latency_ns_.load(std::memory_order_acquire);
}

} // namespace koyuki::core
