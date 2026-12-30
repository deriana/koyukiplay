#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace koyuki::decode {

enum class PixelFormat : uint8_t {
    YUV420P8 = 0,    // 8-bit 3-plane (R8, R8, R8)
    YUV420P10 = 1,   // 10-bit LSB-aligned 3-plane (R16, R16, R16) — Hi10P native
    NV12 = 2,        // 8-bit 2-plane (R8 Y + R8G8 UV)
    P010 = 3,        // 10-bit MSB-aligned 2-plane (R16 Y + R16G16 UV) — HEVC/AV1 10-bit
    D3D11Shared = 4, // Windows zero-copy VRAM shared NT handle (NV12 or P010)
};

enum class ColorSpace : uint8_t {
    BT709 = 0,
    BT2020 = 1,
    BT601 = 2,
};

enum class ColorTransfer : uint8_t {
    SDR = 0,
    PQ = 1,  // HDR10 / SMPTE ST 2084
    HLG = 2, // ARIB STD-B67
};

enum class ColorRange : uint8_t {
    Limited = 0, // TV (16..235 / 16..240)
    Full = 1,    // PC (0..255)
};

[[nodiscard]] constexpr std::string_view pixel_format_name(PixelFormat fmt) noexcept {
    switch (fmt) {
        case PixelFormat::YUV420P8:
            return "YUV420P";
        case PixelFormat::YUV420P10:
            return "YUV420P10 (Hi10P)";
        case PixelFormat::NV12:
            return "NV12";
        case PixelFormat::P010:
            return "P010 (10-bit)";
        case PixelFormat::D3D11Shared:
            return "D3D11 Zero-Copy";
    }
    return "Unknown";
}

[[nodiscard]] constexpr std::string_view color_space_name(ColorSpace cs) noexcept {
    switch (cs) {
        case ColorSpace::BT709:
            return "BT.709";
        case ColorSpace::BT2020:
            return "BT.2020";
        case ColorSpace::BT601:
            return "BT.601";
    }
    return "BT.709";
}

[[nodiscard]] constexpr std::string_view color_transfer_name(ColorTransfer trc) noexcept {
    switch (trc) {
        case ColorTransfer::SDR:
            return "SDR";
        case ColorTransfer::PQ:
            return "HDR10 (PQ)";
        case ColorTransfer::HLG:
            return "HLG";
    }
    return "SDR";
}

// Pre-allocated GPU-ready video frame stored inside FramePool<VideoFrame>.
// Supports both zero-copy HW handles and zero-reallocation SW/transfer YUV planes.
struct VideoFrame {
    int64_t pts_ns{0};
    int64_t duration_ns{0};
    uint64_t seek_epoch{0};

    int width{0};
    int height{0};
    PixelFormat format{PixelFormat::YUV420P8};
    PixelFormat hw_surface_format{PixelFormat::NV12}; // Underlying format for D3D11Shared
    ColorSpace color_space{ColorSpace::BT709};
    ColorTransfer color_transfer{ColorTransfer::SDR};
    ColorRange color_range{ColorRange::Limited};
    float sample_aspect{1.0f}; // Width of one pixel divided by its height

    bool hw_decoded{false};
    bool zero_copy{false};

    // Plane strides in bytes for CPU-backed formats (YUV420P8/10, NV12, P010).
    int y_stride{0};
    int u_stride{0};
    int v_stride{0};

    size_t u_offset{0};
    size_t v_offset{0};
    std::vector<uint8_t> data{};

    // Zero-copy D3D11VA -> Vulkan shared NT handle (non-owning; owned by HwContext surface ring).
    void* shared_nt_handle{nullptr};
    uint32_t shared_slot_index{0};
    uint64_t shared_generation{0};

    void ensure_yuv420p(int w, int h) { ensure_yuv420p8(w, h); }

    void ensure_yuv420p8(int w, int h) {
        if (w <= 0 || h <= 0) {
            return;
        }
        const int cw = (w + 1) / 2;
        const int ch = (h + 1) / 2;
        const size_t y_bytes = static_cast<size_t>(w) * static_cast<size_t>(h);
        const size_t uv_bytes = static_cast<size_t>(cw) * static_cast<size_t>(ch);
        const size_t total = y_bytes + uv_bytes * 2;

        format = PixelFormat::YUV420P8;
        width = w;
        height = h;
        y_stride = w;
        u_stride = cw;
        v_stride = cw;
        u_offset = y_bytes;
        v_offset = y_bytes + uv_bytes;
        shared_nt_handle = nullptr;
        zero_copy = false;
        if (data.size() < total) {
            data.resize(total);
        }
    }

    void ensure_yuv420p10(int w, int h) {
        if (w <= 0 || h <= 0) {
            return;
        }
        const int cw = (w + 1) / 2;
        const int ch = (h + 1) / 2;
        const int y_row = w * 2;
        const int uv_row = cw * 2;
        const size_t y_bytes = static_cast<size_t>(y_row) * static_cast<size_t>(h);
        const size_t uv_bytes = static_cast<size_t>(uv_row) * static_cast<size_t>(ch);
        const size_t total = y_bytes + uv_bytes * 2;

        format = PixelFormat::YUV420P10;
        width = w;
        height = h;
        y_stride = y_row;
        u_stride = uv_row;
        v_stride = uv_row;
        u_offset = y_bytes;
        v_offset = y_bytes + uv_bytes;
        shared_nt_handle = nullptr;
        zero_copy = false;
        if (data.size() < total) {
            data.resize(total);
        }
    }

    void ensure_nv12(int w, int h) {
        if (w <= 0 || h <= 0) {
            return;
        }
        const int cw = (w + 1) / 2;
        const int ch = (h + 1) / 2;
        const int uv_row = cw * 2; // interleaved U8V8
        const size_t y_bytes = static_cast<size_t>(w) * static_cast<size_t>(h);
        const size_t uv_bytes = static_cast<size_t>(uv_row) * static_cast<size_t>(ch);
        const size_t total = y_bytes + uv_bytes;

        format = PixelFormat::NV12;
        width = w;
        height = h;
        y_stride = w;
        u_stride = uv_row;
        v_stride = 0;
        u_offset = y_bytes;
        v_offset = total;
        shared_nt_handle = nullptr;
        zero_copy = false;
        if (data.size() < total) {
            data.resize(total);
        }
    }

    void ensure_p010(int w, int h) {
        if (w <= 0 || h <= 0) {
            return;
        }
        const int cw = (w + 1) / 2;
        const int ch = (h + 1) / 2;
        const int y_row = w * 2;   // 16-bit Y
        const int uv_row = cw * 4; // interleaved U16V16
        const size_t y_bytes = static_cast<size_t>(y_row) * static_cast<size_t>(h);
        const size_t uv_bytes = static_cast<size_t>(uv_row) * static_cast<size_t>(ch);
        const size_t total = y_bytes + uv_bytes;

        format = PixelFormat::P010;
        width = w;
        height = h;
        y_stride = y_row;
        u_stride = uv_row;
        v_stride = 0;
        u_offset = y_bytes;
        v_offset = total;
        shared_nt_handle = nullptr;
        zero_copy = false;
        if (data.size() < total) {
            data.resize(total);
        }
    }

    [[nodiscard]] size_t total_plane_bytes() const noexcept {
        if (format == PixelFormat::D3D11Shared) {
            return 0;
        }
        const int ch = (height + 1) / 2;
        if (format == PixelFormat::NV12 || format == PixelFormat::P010) {
            return u_offset + static_cast<size_t>(u_stride) * static_cast<size_t>(ch);
        }
        return v_offset + static_cast<size_t>(v_stride) * static_cast<size_t>(ch);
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
