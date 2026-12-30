#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace koyuki::app {

// A small picture of a moment in the video.
struct Thumbnail {
    static constexpr int kMaxWidth = 240;
    static constexpr int kMaxHeight = 180;

    int width{0};
    int height{0};
    std::vector<uint8_t> rgba{}; // Tightly packed
};

// Reads small pictures from a video file on a thread of its own, with its own decoder, so that
// playback never waits. Only key frames are shown, which is what makes it quick.
class Thumbnailer {
public:
    Thumbnailer();
    ~Thumbnailer() noexcept;

    Thumbnailer(const Thumbnailer&) = delete;
    Thumbnailer& operator=(const Thumbnailer&) = delete;

    // The file that later requests are about; empty for none. Nothing is opened before the first
    // request.
    void set_file(const std::string& utf8_path);
    // Asks for the picture at a time since the start of the file. Only the newest request counts.
    void request(int64_t time_ns, int64_t duration_ns);
    // The newest picture, once.
    [[nodiscard]] std::optional<Thumbnail> take();

private:
    struct Source;
    struct Cached {
        int64_t slot{0};
        Thumbnail picture{};
    };

    void run();
    // True as soon as the work at hand is no longer wanted.
    [[nodiscard]] bool outdated() const noexcept;

    std::mutex mutex_{};
    std::condition_variable wake_{};
    std::string path_{};
    uint64_t file_number_{0};
    std::optional<int64_t> wanted_slot_{};
    int64_t slot_length_ns_{1};
    std::optional<Thumbnail> ready_{};

    // Read by FFmpeg while it waits for the disk.
    std::atomic<uint64_t> current_file_{0};
    std::atomic<bool> stop_{false};

    // Worker thread only
    std::deque<Cached> cache_{};
    uint64_t working_on_{0};

    std::thread worker_{};
};

} // namespace koyuki::app
