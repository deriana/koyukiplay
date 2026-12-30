#include "core/media_clock.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <thread>

using koyuki::core::MediaClock;

namespace {

constexpr int64_t kNsPerMs = 1'000'000LL;
constexpr int64_t kNsPerSec = 1'000'000'000LL;

} // namespace

TEST_CASE("MediaClock tracks 48kHz and 44.1kHz playback without long-term drift", "[core][clock]") {
    SECTION("Exact 48kHz progression") {
        MediaClock clock(48000, 0);
        REQUIRE(clock.now_ns() == 0);
        REQUIRE(clock.samples_played() == 0);
        REQUIRE(clock.speed() == Catch::Approx(1.0));
        REQUIRE_FALSE(clock.is_paused());

        // 480 frames = 10 ms at 48 kHz
        for (int i = 0; i < 100; ++i) {
            clock.advance_samples(480);
        }
        REQUIRE(clock.samples_played() == 48000);
        REQUIRE(clock.now_ns() == kNsPerSec);
    }

    SECTION("44.1kHz one-hour drift stays well below 1 microsecond") {
        MediaClock clock(44100, 0);
        constexpr uint64_t kBlockFrames = 512;
        constexpr uint64_t kTotalFrames = 44100ULL * 3600ULL; // 1 hour

        uint64_t remaining = kTotalFrames;
        while (remaining > 0) {
            const uint64_t step = remaining < kBlockFrames ? remaining : kBlockFrames;
            clock.advance_samples(step);
            remaining -= step;
        }

        const int64_t expected_ns = 3600LL * kNsPerSec;
        const int64_t drift_ns = std::abs(clock.now_ns() - expected_ns);
        REQUIRE(clock.samples_played() == kTotalFrames);
        REQUIRE(drift_ns < 1000); // < 1 us over 1 hour
    }
}

TEST_CASE("MediaClock pause, resume, seek, and hardware latency behavior", "[core][clock]") {
    MediaClock clock(48000, 10 * kNsPerMs);

    // Before hardware buffer fills past latency, clock clamps cleanly to base_pts_ns.
    clock.advance_samples(240); // 5 ms < 10 ms hw latency
    REQUIRE(clock.now_ns() == 0);

    clock.advance_samples(720); // total 20 ms submitted -> 10 ms heard at DAC
    REQUIRE(clock.now_ns() == 10 * kNsPerMs);

    // Pause freezes media clock even if audio callback still fires.
    clock.set_paused(true);
    REQUIRE(clock.is_paused());
    clock.advance_samples(4800);
    REQUIRE(clock.now_ns() == 10 * kNsPerMs);
    REQUIRE(clock.samples_played() == 960);

    // Resume continues seamlessly without jump.
    clock.set_paused(false);
    clock.advance_samples(480); // +10 ms
    REQUIRE(clock.now_ns() == 20 * kNsPerMs);

    // Forward seek resets samples_played and clamps latency at target PTS.
    const int64_t target_fwd = 90 * kNsPerSec;
    clock.seek_ns(target_fwd);
    REQUIRE(clock.base_pts_ns() == target_fwd);
    REQUIRE(clock.samples_played() == 0);
    REQUIRE(clock.now_ns() == target_fwd);

    clock.advance_samples(960); // 20 ms submitted -> 10 ms heard past 90s
    REQUIRE(clock.now_ns() == target_fwd + 10 * kNsPerMs);

    // Backward seek works identically.
    const int64_t target_back = 12 * kNsPerSec;
    clock.seek_ns(target_back);
    REQUIRE(clock.now_ns() == target_back);
    clock.advance_samples(1440); // 30 ms submitted -> 20 ms heard past 12s
    REQUIRE(clock.now_ns() == target_back + 20 * kNsPerMs);
}

TEST_CASE("MediaClock speed scaling and dynamic mid-playback changes", "[core][clock]") {
    MediaClock clock(48000, 0);

    // Play 1 second at 1.0x -> 1.0s
    clock.advance_samples(48000);
    REQUIRE(clock.now_ns() == 1 * kNsPerSec);

    // Switch to 2.0x and play 1 second of DAC audio -> +2.0s (total 3.0s)
    clock.set_speed(2.0);
    REQUIRE(clock.speed() == Catch::Approx(2.0));
    clock.advance_samples(48000);
    REQUIRE(clock.now_ns() == 3 * kNsPerSec);

    // Switch to 0.5x and play 1 second of DAC audio -> +0.5s (total 3.5s)
    clock.set_speed(0.5);
    clock.advance_samples(48000);
    REQUIRE(clock.now_ns() == 3 * kNsPerSec + 500 * kNsPerMs);

    // Clamping and invalid speed guards.
    clock.set_speed(100.0);
    REQUIRE(clock.speed() == Catch::Approx(MediaClock::kMaxSpeed));
    clock.set_speed(0.01);
    REQUIRE(clock.speed() == Catch::Approx(MediaClock::kMinSpeed));
    clock.set_speed(std::numeric_limits<double>::quiet_NaN());
    REQUIRE(clock.speed() == Catch::Approx(MediaClock::kMinSpeed));
    clock.set_speed(std::numeric_limits<double>::infinity());
    REQUIRE(clock.speed() == Catch::Approx(MediaClock::kMinSpeed));
}

TEST_CASE("MediaClock concurrent audio advance and render reads remain monotonic", "[core][clock][concurrency]") {
    MediaClock clock(48000, 5 * kNsPerMs);
    std::atomic<bool> done{false};
    int64_t regressions = 0;

    std::thread audio_thread([&]() {
        for (int i = 0; i < 200'000; ++i) {
            clock.advance_samples(256);
        }
        done.store(true, std::memory_order_release);
    });

    std::thread render_thread([&]() {
        int64_t prev = clock.now_ns();
        while (!done.load(std::memory_order_acquire)) {
            const int64_t cur = clock.now_ns();
            if (cur < prev) {
                ++regressions;
            }
            prev = cur;
        }
    });

    audio_thread.join();
    render_thread.join();

    REQUIRE(regressions == 0);
    REQUIRE(clock.samples_played() == 200'000ULL * 256ULL);
}
