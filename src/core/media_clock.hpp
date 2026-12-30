#pragma once

#include <atomic>
#include <cstdint>

namespace koyuki::core {

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324) // structure padded due to alignas(64) cache-line isolation
#endif

// Lock-free master audio clock driven by submitted DAC audio frames minus hardware latency.
class MediaClock {
    static_assert(std::atomic<int64_t>::is_always_lock_free);
    static_assert(std::atomic<uint64_t>::is_always_lock_free);
    static_assert(std::atomic<double>::is_always_lock_free);
    static_assert(std::atomic<bool>::is_always_lock_free);

public:
    static constexpr double kMinSpeed = 0.25;
    static constexpr double kMaxSpeed = 4.0;
    static constexpr uint32_t kDefaultSampleRate = 48000;

    MediaClock() noexcept = default;
    explicit MediaClock(uint32_t sample_rate, int64_t hw_latency_ns = 0) noexcept;

    MediaClock(const MediaClock&) = delete;
    MediaClock& operator=(const MediaClock&) = delete;

    void configure(uint32_t sample_rate, int64_t hw_latency_ns = 0) noexcept;
    void set_hw_latency_ns(int64_t hw_latency_ns) noexcept;

    void seek_ns(int64_t target_pts_ns) noexcept;
    void reset(int64_t start_pts_ns = 0) noexcept;

    void set_paused(bool paused) noexcept;
    void set_speed(double speed) noexcept;

    // Called exclusively by the OS real-time audio callback thread.
    // Accumulates media time with sub-nanosecond fractional carry to prevent long-term drift.
    void advance_samples(uint64_t frames) noexcept;

    [[nodiscard]] int64_t now_ns() const noexcept;
    // Smooth sub-callback clock for VSync frame pacing (interpolates up to 25 ms between audio
    // hardware callbacks without altering exact sample-accurate now_ns()).
    [[nodiscard]] int64_t interpolated_now_ns() const noexcept;
    // Media time of the next sample to hand to the device (now_ns() without latency compensation).
    [[nodiscard]] int64_t submitted_ns() const noexcept;
    [[nodiscard]] int64_t base_pts_ns() const noexcept;
    [[nodiscard]] uint64_t samples_played() const noexcept;
    [[nodiscard]] double speed() const noexcept;
    [[nodiscard]] bool is_paused() const noexcept;
    [[nodiscard]] uint32_t sample_rate() const noexcept;
    [[nodiscard]] int64_t hw_latency_ns() const noexcept;

private:
    static constexpr size_t kCacheLineSize = 64;

    alignas(kCacheLineSize) std::atomic<int64_t> base_pts_ns_{0};
    std::atomic<int64_t> current_pts_ns_{0};
    std::atomic<uint64_t> samples_played_{0};
    std::atomic<double> speed_{1.0};
    std::atomic<bool> paused_{false};
    std::atomic<uint32_t> sample_rate_{kDefaultSampleRate};
    std::atomic<int64_t> hw_latency_ns_{0};
    std::atomic<uint64_t> reset_epoch_{0};
    std::atomic<int64_t> last_advance_steady_ns_{0};

    // Audio-callback-thread-local carry state (single writer, isolated from control atomics).
    alignas(kCacheLineSize) uint64_t audio_seen_epoch_{0};
    double fractional_ns_{0.0};
};

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

} // namespace koyuki::core
