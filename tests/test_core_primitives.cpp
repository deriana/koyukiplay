#include "core/frame_pool.hpp"
#include "core/logger.hpp"
#include "core/result.hpp"
#include "core/spsc_ring_buffer.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

using koyuki::core::Error;
using koyuki::core::ErrorCode;
using koyuki::core::FramePool;
using koyuki::core::Logger;
using koyuki::core::LogLevel;
using koyuki::core::Result;
using koyuki::core::SpscRingBuffer;

namespace {

struct DummyFrame {
    uint64_t pts_ns{0};
    uint32_t width{0};
    uint32_t height{0};
};

std::atomic<int> g_captured_logs{0};
LogLevel g_last_level{LogLevel::Off};

void test_log_sink(LogLevel level, std::string_view /*tag*/, std::string_view /*message*/) noexcept {
    g_last_level = level;
    g_captured_logs.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

TEST_CASE("Result handles values, move-only types, errors, and void", "[core][result]") {
    Result<int> ok_val = 42;
    REQUIRE(ok_val.is_ok());
    REQUIRE(static_cast<bool>(ok_val));
    REQUIRE(ok_val.value() == 42);
    REQUIRE(ok_val.value_or(0) == 42);

    Result<int> err_val = Error{ErrorCode::IoError, "file not found", -2};
    REQUIRE(err_val.is_err());
    REQUIRE_FALSE(static_cast<bool>(err_val));
    REQUIRE(err_val.error().code == ErrorCode::IoError);
    REQUIRE(err_val.error().message == "file not found");
    REQUIRE(err_val.error().native_code == -2);
    REQUIRE(err_val.value_or(99) == 99);

    // Move-only payload
    auto ptr = std::make_unique<int>(123);
    Result<std::unique_ptr<int>> move_res = std::move(ptr);
    REQUIRE(move_res.is_ok());
    auto extracted = std::move(move_res).value();
    REQUIRE(*extracted == 123);

    // Same T and E types via explicit factories
    auto same_ok = Result<int, int>::ok(7);
    auto same_err = Result<int, int>::err(8);
    REQUIRE(same_ok.is_ok());
    REQUIRE(same_ok.value() == 7);
    REQUIRE(same_err.is_err());
    REQUIRE(same_err.error() == 8);

    // Result<void>
    Result<void> void_ok = Result<void>::ok();
    REQUIRE(void_ok.is_ok());
    Result<void> void_err = Error{ErrorCode::PoolExhausted, "pool empty"};
    REQUIRE(void_err.is_err());
    REQUIRE(void_err.error().code == ErrorCode::PoolExhausted);
}

TEST_CASE("FramePool pre-allocates fixed capacity and recycles slots via RAII", "[core][pool]") {
    FramePool<DummyFrame> pool(4);
    REQUIRE(pool.capacity() == 4);
    REQUIRE(pool.available() == 4);
    REQUIRE(pool.in_use() == 0);

    {
        auto h1 = pool.acquire();
        auto h2 = pool.acquire();
        auto h3 = pool.acquire();
        auto h4 = pool.acquire();
        REQUIRE(h1);
        REQUIRE(h2);
        REQUIRE(h3);
        REQUIRE(h4);
        REQUIRE(pool.available() == 0);
        REQUIRE(pool.in_use() == 4);

        // Exhaustion returns an empty handle without allocating.
        auto h5 = pool.acquire();
        REQUIRE_FALSE(h5);

        h1->pts_ns = 100;
        auto moved = std::move(h1);
        REQUIRE_FALSE(h1);
        REQUIRE(moved);
        REQUIRE(moved->pts_ns == 100);

        moved.reset();
        REQUIRE(pool.available() == 1);
    }

    REQUIRE(pool.available() == 4);
    REQUIRE(pool.in_use() == 0);
}

TEST_CASE("FramePool concurrent acquire/release across threads", "[core][pool][concurrency]") {
    constexpr size_t kCapacity = 16;
    constexpr uint64_t kFrames = 200'000;

    FramePool<DummyFrame> pool(kCapacity);
    std::vector<FramePool<DummyFrame>::Handle> slots(kCapacity);
    // Transfer indices via SPSC queue to mirror Decoder -> Render thread ownership handoff.
    SpscRingBuffer<size_t, 32> ready_indices;
    SpscRingBuffer<size_t, 32> free_indices;
    for (size_t i = 0; i < kCapacity; ++i) {
        REQUIRE(free_indices.try_push(i));
    }

    uint64_t mismatches = 0;

    std::thread decoder([&]() {
        for (uint64_t f = 0; f < kFrames; ++f) {
            size_t slot_idx = 0;
            while (!free_indices.try_pop(slot_idx)) {
                std::this_thread::yield();
            }

            auto handle = pool.acquire();
            while (!handle) {
                std::this_thread::yield();
                handle = pool.acquire();
            }
            handle->pts_ns = f;
            handle->width = 1920;
            handle->height = 1080;
            slots[slot_idx] = std::move(handle);

            while (!ready_indices.try_push(slot_idx)) {
                std::this_thread::yield();
            }
        }
    });

    std::thread renderer([&]() {
        for (uint64_t expected = 0; expected < kFrames; ++expected) {
            size_t slot_idx = 0;
            while (!ready_indices.try_pop(slot_idx)) {
                std::this_thread::yield();
            }

            auto handle = std::move(slots[slot_idx]);
            if (!handle || handle->pts_ns != expected || handle->width != 1920) {
                ++mismatches;
            }
            handle.reset();

            while (!free_indices.try_push(slot_idx)) {
                std::this_thread::yield();
            }
        }
    });

    decoder.join();
    renderer.join();

    REQUIRE(mismatches == 0);
    REQUIRE(pool.available() == kCapacity);
}

TEST_CASE("Logger respects minimum level and custom sink", "[core][logger]") {
    g_captured_logs.store(0, std::memory_order_relaxed);
    Logger::set_sink(&test_log_sink);
    Logger::set_level(LogLevel::Warn);

    Logger::trace("test", "ignored");
    Logger::debug("test", "ignored");
    Logger::info("test", "ignored");
    REQUIRE(g_captured_logs.load(std::memory_order_relaxed) == 0);

    Logger::warn("test", "captured");
    REQUIRE(g_captured_logs.load(std::memory_order_relaxed) == 1);
    REQUIRE(g_last_level == LogLevel::Warn);

    Logger::error("test", "captured");
    REQUIRE(g_captured_logs.load(std::memory_order_relaxed) == 2);
    REQUIRE(g_last_level == LogLevel::Error);

    // Restore default sink and level.
    Logger::set_sink(nullptr);
    Logger::set_level(LogLevel::Info);
}
