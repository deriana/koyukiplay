#pragma once

#include "core/result.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace koyuki::sub {

struct DirtyRect {
    uint32_t x{0};
    uint32_t y{0};
    uint32_t width{0};
    uint32_t height{0};
};

// Pre-allocated premultiplied RGBA8 subtitle overlay rasterized by libass for GPU blending.
struct SubtitleOverlay {
    uint32_t width{0};
    uint32_t height{0};
    uint64_t generation{0}; // Increments only when libass reports detect_change != 0
    bool has_content{false};
    DirtyRect dirty{};
    std::vector<uint8_t> rgba{}; // Premultiplied RGBA8, width * height * 4 bytes

    void ensure_size(uint32_t w, uint32_t h) {
        if (w == 0 || h == 0) {
            return;
        }
        const size_t needed = static_cast<size_t>(w) * static_cast<size_t>(h) * 4U;
        if (width != w || height != h || rgba.size() < needed) {
            width = w;
            height = h;
            rgba.assign(needed, 0);
        }
    }
};

// RAII libass wrapper rendering ASS/SSA (and SRT/UTF-8 text) subtitles into a GPU-ready
// premultiplied RGBA8 overlay at native display resolution without touching video pixels on CPU.
class AssRenderer {
public:
    AssRenderer() noexcept;
    ~AssRenderer() noexcept;

    AssRenderer(const AssRenderer&) = delete;
    AssRenderer& operator=(const AssRenderer&) = delete;

    [[nodiscard]] core::Result<void> initialize();
    void shutdown() noexcept;

    void add_font(std::string_view name, std::span<const uint8_t> data) noexcept;

    // Starts a new ASS/SSA track using FFmpeg codecpar extradata, or a clean default style for SRT.
    [[nodiscard]] core::Result<void> open_track(std::span<const uint8_t> codec_private,
                                                bool is_ass,
                                                int video_width = 1920,
                                                int video_height = 1080);
    void clear_track() noexcept;
    void flush_events() noexcept;

    // Feeds one demuxed subtitle packet (ASS Matroska chunk or SRT UTF-8 text).
    void process_packet(std::span<const uint8_t> payload,
                        int64_t pts_ns,
                        int64_t duration_ns) noexcept;

    // Rasterizes subtitles for `pts_ns` at native display dimensions `(frame_w, frame_h)`.
    // Returns true if `out_overlay` changed and should be uploaded to GPU; false if unchanged.
    [[nodiscard]] bool render(int64_t pts_ns,
                              uint32_t frame_w,
                              uint32_t frame_h,
                              SubtitleOverlay& out_overlay) noexcept;

    [[nodiscard]] bool is_initialized() const noexcept;
    [[nodiscard]] bool has_track() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace koyuki::sub
