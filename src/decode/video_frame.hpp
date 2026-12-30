#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace koyuki::decode {

// Pre-allocated planar YUV420P video frame stored inside FramePool<VideoFrame>.
// Steady-state playback reuses the backing vector capacity with zero per-frame heap allocations.
struct VideoFrame {
    int64_t pts_ns{0};
    int64_t duration_ns{0};
    uint64_t seek_epoch{0};

    int width{0};
    int height{0};
    int y_stride{0};
    int u_stride{0};
    int v_stride{0};

    size_t u_offset{0};
    size_t v_offset{0};
    std::vector<uint8_t> data{};

    void ensure_yuv420p(int w, int h) {
        if (w <= 0 || h <= 0) {
            return;
        }
        const int chroma_w = (w + 1) / 2;
        const int chroma_h = (h + 1) / 2;
        const size_t y_size = static_cast<size_t>(w) * static_cast<size_t>(h);
        const size_t uv_size = static_cast<size_t>(chroma_w) * static_cast<size_t>(chroma_h);
        const size_t total = y_size + uv_size * 2;

        width = w;
        height = h;
        y_stride = w;
        u_stride = chroma_w;
        v_stride = chroma_w;
        u_offset = y_size;
        v_offset = y_size + uv_size;

        if (data.size() < total) {
            data.resize(total);
        }
    }

    [[nodiscard]] uint8_t* y_plane() noexcept { return data.data(); }
    [[nodiscard]] const uint8_t* y_plane() const noexcept { return data.data(); }

    [[nodiscard]] uint8_t* u_plane() noexcept { return data.data() + u_offset; }
    [[nodiscard]] const uint8_t* u_plane() const noexcept { return data.data() + u_offset; }

    [[nodiscard]] uint8_t* v_plane() noexcept { return data.data() + v_offset; }
    [[nodiscard]] const uint8_t* v_plane() const noexcept { return data.data() + v_offset; }
};

enum class DecodeStatus : uint8_t {
    FrameReady = 0,
    NeedMoreData = 1,
    EndOfStream = 2,
};

} // namespace koyuki::decode
