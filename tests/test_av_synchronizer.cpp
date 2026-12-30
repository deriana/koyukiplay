#include "sync/av_synchronizer.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>

using koyuki::sync::AvSynchronizer;
using koyuki::sync::SyncAction;

namespace {
constexpr int64_t kNsPerMs = 1'000'000LL;
} // namespace

TEST_CASE("AvSynchronizer enforces PRD +/-15ms sync and -80ms drop thresholds", "[sync]") {
    AvSynchronizer sync;

    // Within +/-15 ms -> Present on schedule
    auto d1 = sync.evaluate(100 * kNsPerMs, 100 * kNsPerMs);
    REQUIRE(d1.action == SyncAction::Present);
    REQUIRE(d1.delta_ns == 0);
    REQUIRE(sync.presented_frames() == 1);
    REQUIRE(sync.dropped_frames() == 0);

    auto d2 = sync.evaluate(115 * kNsPerMs, 100 * kNsPerMs);
    REQUIRE(d2.action == SyncAction::Present);
    REQUIRE(sync.last_drift_ms() == Catch::Approx(15.0));

    auto d3 = sync.evaluate(85 * kNsPerMs, 100 * kNsPerMs);
    REQUIRE(d3.action == SyncAction::Present);
    REQUIRE(sync.last_drift_ms() == Catch::Approx(-15.0));
    REQUIRE(sync.presented_frames() == 3);

    // > +15 ms early -> Wait (does not increment presented/dropped)
    auto d4 = sync.evaluate(130 * kNsPerMs, 100 * kNsPerMs);
    REQUIRE(d4.action == SyncAction::Wait);
    REQUIRE(d4.wait_ns == 30 * kNsPerMs);
    REQUIRE(sync.presented_frames() == 3);
    REQUIRE(sync.dropped_frames() == 0);

    // [-80 ms, -15 ms) -> PresentImmediate
    auto d5 = sync.evaluate(50 * kNsPerMs, 100 * kNsPerMs);
    REQUIRE(d5.action == SyncAction::PresentImmediate);
    REQUIRE(sync.last_drift_ms() == Catch::Approx(-50.0));
    REQUIRE(sync.presented_frames() == 4);

    auto d6 = sync.evaluate(20 * kNsPerMs, 100 * kNsPerMs);
    REQUIRE(d6.action == SyncAction::PresentImmediate);
    REQUIRE(sync.presented_frames() == 5);

    // < -80 ms -> Graceful Drop
    auto d7 = sync.evaluate(19 * kNsPerMs, 100 * kNsPerMs);
    REQUIRE(d7.action == SyncAction::Drop);
    REQUIRE(sync.dropped_frames() == 1);
    REQUIRE(sync.presented_frames() == 5);

    sync.reset();
    REQUIRE(sync.last_drift_ms() == Catch::Approx(0.0));
}
