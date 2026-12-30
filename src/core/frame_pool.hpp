#pragma once

#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <utility>

namespace koyuki::core {

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324) // structure padded due to alignas(64) cache-line isolation
#endif

// Pre-allocated lock-free object pool with RAII handles for decoded video/audio frames.
// Uses a 64-bit tagged freelist head (upper 32-bit ABA tag, lower 32-bit slot index)
// so acquire() and release() perform zero heap allocations and zero locks.
template <typename T>
class FramePool {
    static_assert(std::atomic<uint64_t>::is_always_lock_free,
                  "std::atomic<uint64_t> must be lock-free");

public:
    static constexpr uint32_t kInvalidIndex = std::numeric_limits<uint32_t>::max();

    class Handle {
    public:
        constexpr Handle() noexcept = default;
        ~Handle() noexcept { reset(); }

        Handle(const Handle&) = delete;
        Handle& operator=(const Handle&) = delete;

        Handle(Handle&& other) noexcept
            : pool_(std::exchange(other.pool_, nullptr)),
              index_(std::exchange(other.index_, kInvalidIndex)) {}

        Handle& operator=(Handle&& other) noexcept {
            if (this != &other) {
                reset();
                pool_ = std::exchange(other.pool_, nullptr);
                index_ = std::exchange(other.index_, kInvalidIndex);
            }
            return *this;
        }

        void reset() noexcept {
            if (pool_ != nullptr) {
                pool_->release(index_);
                pool_ = nullptr;
                index_ = kInvalidIndex;
            }
        }

        [[nodiscard]] explicit operator bool() const noexcept { return pool_ != nullptr; }
        [[nodiscard]] uint32_t slot_index() const noexcept { return index_; }

        [[nodiscard]] T* get() noexcept {
            return pool_ != nullptr ? &pool_->slots_[index_].value : nullptr;
        }

        [[nodiscard]] const T* get() const noexcept {
            return pool_ != nullptr ? &pool_->slots_[index_].value : nullptr;
        }

        [[nodiscard]] T& operator*() noexcept {
            assert(pool_ != nullptr);
            return pool_->slots_[index_].value;
        }

        [[nodiscard]] const T& operator*() const noexcept {
            assert(pool_ != nullptr);
            return pool_->slots_[index_].value;
        }

        [[nodiscard]] T* operator->() noexcept { return get(); }
        [[nodiscard]] const T* operator->() const noexcept { return get(); }

    private:
        friend class FramePool<T>;

        Handle(FramePool* pool, uint32_t index) noexcept : pool_(pool), index_(index) {}

        FramePool* pool_{nullptr};
        uint32_t index_{kInvalidIndex};
    };

    explicit FramePool(size_t capacity)
        : capacity_(capacity),
          available_(capacity) {
        assert(capacity < static_cast<size_t>(kInvalidIndex));
        if (capacity_ == 0) {
            head_.store(pack_head(0, kInvalidIndex), std::memory_order_relaxed);
            return;
        }

        slots_ = std::make_unique<Slot[]>(capacity_);
        for (size_t i = 0; i + 1 < capacity_; ++i) {
            slots_[i].next.store(static_cast<uint32_t>(i + 1), std::memory_order_relaxed);
        }
        slots_[capacity_ - 1].next.store(kInvalidIndex, std::memory_order_relaxed);
        head_.store(pack_head(0, 0), std::memory_order_release);
    }

    ~FramePool() noexcept {
        assert(available_.load(std::memory_order_acquire) == capacity_ &&
               "All FramePool handles must be released before destroying FramePool");
    }

    FramePool(const FramePool&) = delete;
    FramePool& operator=(const FramePool&) = delete;
    FramePool(FramePool&&) = delete;
    FramePool& operator=(FramePool&&) = delete;

    // Lock-free, zero-allocation borrow. Returns empty Handle when pool is exhausted.
    [[nodiscard]] Handle acquire() noexcept {
        uint64_t old_head = head_.load(std::memory_order_acquire);
        for (;;) {
            const uint32_t idx = unpack_index(old_head);
            if (idx == kInvalidIndex) {
                return Handle{};
            }

            // Atomic relaxed load avoids a TSan data race if another thread pops and
            // re-pushes this slot before our CAS fails on the ABA tag mismatch.
            const uint32_t next = slots_[idx].next.load(std::memory_order_relaxed);
            const uint32_t next_tag = unpack_tag(old_head) + 1;
            const uint64_t new_head = pack_head(next_tag, next);

            if (head_.compare_exchange_weak(old_head,
                                            new_head,
                                            std::memory_order_acquire,
                                            std::memory_order_acquire)) {
                available_.fetch_sub(1, std::memory_order_relaxed);
                return Handle{this, idx};
            }
        }
    }

    [[nodiscard]] size_t capacity() const noexcept { return capacity_; }

    [[nodiscard]] size_t available() const noexcept {
        return available_.load(std::memory_order_acquire);
    }

    [[nodiscard]] size_t in_use() const noexcept {
        const size_t avail = available();
        return avail <= capacity_ ? capacity_ - avail : 0;
    }

private:
    static constexpr size_t kCacheLineSize = 64;

    struct alignas(kCacheLineSize) Slot {
        T value{};
        std::atomic<uint32_t> next{kInvalidIndex};
    };

    [[nodiscard]] static constexpr uint64_t pack_head(uint32_t tag, uint32_t index) noexcept {
        return (static_cast<uint64_t>(tag) << 32) | static_cast<uint64_t>(index);
    }

    [[nodiscard]] static constexpr uint32_t unpack_tag(uint64_t head) noexcept {
        return static_cast<uint32_t>(head >> 32);
    }

    [[nodiscard]] static constexpr uint32_t unpack_index(uint64_t head) noexcept {
        return static_cast<uint32_t>(head & 0xFFFFFFFFULL);
    }

    void release(uint32_t idx) noexcept {
        uint64_t old_head = head_.load(std::memory_order_relaxed);
        for (;;) {
            const uint32_t old_idx = unpack_index(old_head);
            slots_[idx].next.store(old_idx, std::memory_order_relaxed);

            const uint32_t next_tag = unpack_tag(old_head) + 1;
            const uint64_t new_head = pack_head(next_tag, idx);

            // Release synchronizes-with acquire() so all writes to slots_[idx].value
            // happen-before the next borrower accesses the slot.
            if (head_.compare_exchange_weak(old_head,
                                            new_head,
                                            std::memory_order_release,
                                            std::memory_order_relaxed)) {
                available_.fetch_add(1, std::memory_order_relaxed);
                return;
            }
        }
    }

    size_t capacity_{0};
    std::unique_ptr<Slot[]> slots_{};
    alignas(kCacheLineSize) std::atomic<uint64_t> head_{pack_head(0, kInvalidIndex)};
    alignas(kCacheLineSize) std::atomic<size_t> available_{0};
};

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

} // namespace koyuki::core
