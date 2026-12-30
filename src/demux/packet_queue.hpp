#pragma once

#include "demux/ffmpeg_raii.hpp"

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>

namespace koyuki::demux {

enum class PacketKind : uint8_t {
    Media = 0,
    Flush = 1,
    EndOfStream = 2,
};

struct QueuedPacket {
    AVPacketPtr packet{};
    uint64_t seek_epoch{0};
    PacketKind kind{PacketKind::Media};
};

// Bounded thread-safe packet queue connecting Demuxer Thread -> Decoder Threads.
// Enforces both packet count and byte memory caps (PRD §4.2.5 read-ahead budget).
// Never used on the OS real-time audio callback thread or per-frame Vulkan render loop.
class BoundedPacketQueue {
public:
    BoundedPacketQueue(size_t max_packets, size_t max_bytes) noexcept
        : max_packets_(max_packets),
          max_bytes_(max_bytes) {}

    BoundedPacketQueue(const BoundedPacketQueue&) = delete;
    BoundedPacketQueue& operator=(const BoundedPacketQueue&) = delete;

    // Blocks if full until space becomes available, flushed, or aborted.
    // Returns false if aborted before pushing.
    bool push(QueuedPacket item) {
        const size_t item_bytes = packet_bytes(item);
        std::unique_lock lock(mutex_);
        not_full_cv_.wait(lock, [&]() {
            if (aborted_) {
                return true;
            }
            // Control markers (Flush/EOF) bypass capacity caps so seek/EOF never stalls.
            if (item.kind != PacketKind::Media) {
                return true;
            }
            return queue_.size() < max_packets_ &&
                   (total_bytes_ + item_bytes <= max_bytes_ || queue_.empty());
        });

        if (aborted_) {
            return false;
        }

        total_bytes_ += item_bytes;
        queue_.push_back(std::move(item));
        lock.unlock();
        not_empty_cv_.notify_one();
        return true;
    }

    // Blocks if empty until an item is available or queue is aborted.
    [[nodiscard]] std::optional<QueuedPacket> pop() {
        std::unique_lock lock(mutex_);
        not_empty_cv_.wait(lock, [&]() { return aborted_ || !queue_.empty(); });

        if (queue_.empty()) {
            return std::nullopt;
        }

        QueuedPacket item = std::move(queue_.front());
        queue_.pop_front();
        const size_t item_bytes = packet_bytes(item);
        total_bytes_ = total_bytes_ >= item_bytes ? total_bytes_ - item_bytes : 0;

        lock.unlock();
        not_full_cv_.notify_one();
        return item;
    }

    // Non-blocking pop for sparse streams (e.g. subtitle packets drained on the render thread).
    [[nodiscard]] std::optional<QueuedPacket> try_pop() {
        std::unique_lock lock(mutex_);
        if (queue_.empty()) {
            return std::nullopt;
        }
        QueuedPacket item = std::move(queue_.front());
        queue_.pop_front();
        const size_t item_bytes = packet_bytes(item);
        total_bytes_ = total_bytes_ >= item_bytes ? total_bytes_ - item_bytes : 0;

        lock.unlock();
        not_full_cv_.notify_one();
        return item;
    }

    // Clears all queued packets and wakes a blocked producer.
    void flush() {
        {
            std::scoped_lock lock(mutex_);
            queue_.clear();
            total_bytes_ = 0;
        }
        not_full_cv_.notify_all();
    }

    // Clears queued packets and pushes a control Flush marker atomically.
    void flush_and_push_marker(uint64_t seek_epoch) {
        {
            std::scoped_lock lock(mutex_);
            queue_.clear();
            total_bytes_ = 0;
            if (!aborted_) {
                queue_.push_back(QueuedPacket{nullptr, seek_epoch, PacketKind::Flush});
            }
        }
        not_full_cv_.notify_all();
        not_empty_cv_.notify_all();
    }

    void abort() {
        {
            std::scoped_lock lock(mutex_);
            aborted_ = true;
            queue_.clear();
            total_bytes_ = 0;
        }
        not_full_cv_.notify_all();
        not_empty_cv_.notify_all();
    }

    void reset_abort() {
        std::scoped_lock lock(mutex_);
        aborted_ = false;
    }

    [[nodiscard]] size_t size() const {
        std::scoped_lock lock(mutex_);
        return queue_.size();
    }

    [[nodiscard]] size_t bytes() const {
        std::scoped_lock lock(mutex_);
        return total_bytes_;
    }

private:
    [[nodiscard]] static size_t packet_bytes(const QueuedPacket& item) noexcept {
        if (!item.packet || item.packet->size <= 0) {
            return 0;
        }
        return static_cast<size_t>(item.packet->size);
    }

    size_t max_packets_{256};
    size_t max_bytes_{32U * 1024U * 1024U};

    mutable std::mutex mutex_;
    std::condition_variable not_empty_cv_;
    std::condition_variable not_full_cv_;
    std::deque<QueuedPacket> queue_;
    size_t total_bytes_{0};
    bool aborted_{false};
};

} // namespace koyuki::demux
