#include "core/spsc_ring_buffer.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

using koyuki::core::SpscRingBuffer;

TEST_CASE("SpscRingBuffer basic push, pop, wraparound, and reset", "[core][spsc]") {
    SpscRingBuffer<int32_t, 8> rb;

    REQUIRE(rb.capacity() == 8);
    REQUIRE(rb.empty());
    REQUIRE_FALSE(rb.full());
    REQUIRE(rb.available_read() == 0);
    REQUIRE(rb.available_write() == 8);

    std::array<int32_t, 5> in1{10, 20, 30, 40, 50};
    REQUIRE(rb.push(in1) == 5);
    REQUIRE(rb.available_read() == 5);
    REQUIRE(rb.available_write() == 3);

    // Partial push when remaining capacity is smaller than input span.
    std::array<int32_t, 5> in2{60, 70, 80, 90, 100};
    REQUIRE(rb.push(in2) == 3);
    REQUIRE(rb.full());
    REQUIRE(rb.available_read() == 8);
    REQUIRE(rb.available_write() == 0);
    REQUIRE_FALSE(rb.try_push(999));

    // Pop 4 elements to advance read cursor, then push 4 to force wraparound.
    std::array<int32_t, 4> out1{};
    REQUIRE(rb.pop(out1) == 4);
    REQUIRE(out1 == std::array<int32_t, 4>{10, 20, 30, 40});

    std::array<int32_t, 4> in3{90, 100, 110, 120};
    REQUIRE(rb.push(in3) == 4);
    REQUIRE(rb.full());

    std::array<int32_t, 10> out2{};
    REQUIRE(rb.pop(out2) == 8);
    REQUIRE(rb.empty());
    for (size_t i = 0; i < 8; ++i) {
        REQUIRE(out2[i] == static_cast<int32_t>(50 + i * 10));
    }

    int32_t single = 0;
    REQUIRE_FALSE(rb.try_pop(single));
    REQUIRE(rb.try_push(777));
    REQUIRE(rb.try_pop(single));
    REQUIRE(single == 777);

    REQUIRE(rb.push(in1) == 5);
    rb.reset();
    REQUIRE(rb.empty());
    REQUIRE(rb.available_write() == 8);
}

TEST_CASE("SpscRingBuffer survives 10 million concurrent producer/consumer ops", "[core][spsc][stress]") {
    constexpr uint64_t kTotalItems = 10'000'000ULL;
    SpscRingBuffer<uint64_t, 4096> rb;

    std::atomic<bool> start{false};
    uint64_t consumer_mismatch = 0;
    uint64_t consumer_count = 0;

    std::thread producer([&]() {
        while (!start.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        std::array<uint64_t, 64> chunk{};
        uint64_t next = 0;
        size_t chunk_len = 1;

        while (next < kTotalItems) {
            const uint64_t remaining = kTotalItems - next;
            const size_t n = static_cast<size_t>(std::min<uint64_t>(chunk_len, remaining));
            for (size_t i = 0; i < n; ++i) {
                chunk[i] = next + i;
            }

            size_t pushed = 0;
            while (pushed < n) {
                const size_t written = rb.push(std::span<const uint64_t>(chunk.data() + pushed, n - pushed));
                pushed += written;
                if (written == 0) {
                    std::this_thread::yield();
                }
            }

            next += n;
            // Vary chunk size between 1..64 to exercise every wraparound alignment.
            chunk_len = (chunk_len % chunk.size()) + 1;
        }
    });

    std::thread consumer([&]() {
        while (!start.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        std::array<uint64_t, 47> chunk{};
        uint64_t expected = 0;

        while (expected < kTotalItems) {
            const size_t read = rb.pop(chunk);
            if (read == 0) {
                std::this_thread::yield();
                continue;
            }
            for (size_t i = 0; i < read; ++i) {
                if (chunk[i] != expected) {
                    ++consumer_mismatch;
                }
                ++expected;
            }
            consumer_count += read;
        }
    });

    start.store(true, std::memory_order_release);
    producer.join();
    consumer.join();

    REQUIRE(consumer_count == kTotalItems);
    REQUIRE(consumer_mismatch == 0);
    REQUIRE(rb.empty());
}
