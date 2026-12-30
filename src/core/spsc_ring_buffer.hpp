#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <span>
#include <type_traits>

namespace koyuki::core {

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324) // structure padded due to alignas(64) cache-line isolation
#endif

// Lock-free Single-Producer Single-Consumer ring buffer for hot-path audio PCM and frame handles.
// Monotonic cursors modulo power-of-two Capacity allow all Capacity slots to be utilized.
template <typename T, size_t Capacity>
class SpscRingBuffer {
    static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0,
                  "SpscRingBuffer Capacity must be a power of two >= 2");
    static_assert(std::is_trivially_copyable_v<T>,
                  "SpscRingBuffer requires trivially copyable element types");
    static_assert(std::atomic<size_t>::is_always_lock_free,
                  "std::atomic<size_t> must be lock-free");

public:
    static constexpr size_t kCapacity = Capacity;
    static constexpr size_t kMask = Capacity - 1;

    constexpr SpscRingBuffer() noexcept = default;
    SpscRingBuffer(const SpscRingBuffer&) = delete;
    SpscRingBuffer& operator=(const SpscRingBuffer&) = delete;
    SpscRingBuffer(SpscRingBuffer&&) = delete;
    SpscRingBuffer& operator=(SpscRingBuffer&&) = delete;

    // Producer-only. Returns number of elements actually written.
    [[nodiscard]] size_t push(std::span<const T> input) noexcept {
        if (input.empty()) {
            return 0;
        }

        const size_t w = write_pos_.load(std::memory_order_relaxed);
        // Acquire pairs with consumer's release store to read_pos_, guaranteeing previous
        // reads of recycled slots have completed before we overwrite them.
        const size_t r = read_pos_.load(std::memory_order_acquire);
        const size_t free_slots = Capacity - (w - r);
        const size_t count = std::min(input.size(), free_slots);
        if (count == 0) {
            return 0;
        }

        const size_t start = w & kMask;
        const size_t first = std::min(count, Capacity - start);
        std::memcpy(buffer_.data() + start, input.data(), first * sizeof(T));

        const size_t second = count - first;
        if (second > 0) {
            std::memcpy(buffer_.data(), input.data() + first, second * sizeof(T));
        }

        // Release publishes the copied elements before advancing write_pos_.
        write_pos_.store(w + count, std::memory_order_release);
        return count;
    }

    // Consumer-only. Returns number of elements actually read.
    [[nodiscard]] size_t pop(std::span<T> output) noexcept {
        if (output.empty()) {
            return 0;
        }

        const size_t r = read_pos_.load(std::memory_order_relaxed);
        // Acquire pairs with producer's release store to write_pos_, ensuring element writes
        // are visible before we copy them out.
        const size_t w = write_pos_.load(std::memory_order_acquire);
        const size_t avail = w - r;
        const size_t count = std::min(output.size(), avail);
        if (count == 0) {
            return 0;
        }

        const size_t start = r & kMask;
        const size_t first = std::min(count, Capacity - start);
        std::memcpy(output.data(), buffer_.data() + start, first * sizeof(T));

        const size_t second = count - first;
        if (second > 0) {
            std::memcpy(output.data() + first, buffer_.data(), second * sizeof(T));
        }

        // Release publishes freed slots back to the producer.
        read_pos_.store(r + count, std::memory_order_release);
        return count;
    }

    // Consumer-only. Drops up to `count` elements without copying; returns how many were dropped.
    size_t discard(size_t count) noexcept {
        const size_t r = read_pos_.load(std::memory_order_relaxed);
        const size_t w = write_pos_.load(std::memory_order_acquire);
        const size_t dropped = std::min(count, w - r);
        read_pos_.store(r + dropped, std::memory_order_release);
        return dropped;
    }

    [[nodiscard]] bool try_push(const T& item) noexcept {
        return push(std::span<const T>(&item, 1)) == 1;
    }

    [[nodiscard]] bool try_pop(T& out) noexcept {
        return pop(std::span<T>(&out, 1)) == 1;
    }

    [[nodiscard]] size_t available_read() const noexcept {
        const size_t w = write_pos_.load(std::memory_order_acquire);
        const size_t r = read_pos_.load(std::memory_order_acquire);
        return w - r;
    }

    [[nodiscard]] size_t available_write() const noexcept {
        return Capacity - available_read();
    }

    [[nodiscard]] static constexpr size_t capacity() noexcept { return Capacity; }
    [[nodiscard]] bool empty() const noexcept { return available_read() == 0; }
    [[nodiscard]] bool full() const noexcept { return available_write() == 0; }

    // Must only be called when both producer and consumer are quiesced (stream paused/flushed).
    void reset() noexcept {
        write_pos_.store(0, std::memory_order_release);
        read_pos_.store(0, std::memory_order_release);
    }

private:
    static constexpr size_t kCacheLineSize = 64;

    alignas(kCacheLineSize) std::atomic<size_t> write_pos_{0};
    alignas(kCacheLineSize) std::atomic<size_t> read_pos_{0};
    alignas(kCacheLineSize) std::array<T, Capacity> buffer_{};
};

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

} // namespace koyuki::core
