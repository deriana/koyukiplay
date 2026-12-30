#pragma once

#include "core/result.hpp"
#include "decode/video_frame.hpp"
#include "demux/ffmpeg_raii.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>

namespace koyuki::decode {

enum class HwBackend : uint8_t {
    None = 0,
    D3D11VA = 1,
    VAAPI = 2,
};

[[nodiscard]] constexpr std::string_view hw_backend_name(HwBackend backend) noexcept {
    switch (backend) {
        case HwBackend::None:
            return "SW";
        case HwBackend::D3D11VA:
            return "D3D11VA";
        case HwBackend::VAAPI:
            return "VA-API";
    }
    return "SW";
}

struct AdapterLuid {
    std::array<uint8_t, 8> bytes{};
    bool valid{false};
};

// Cross-platform hardware video decode context (D3D11VA on Windows, VA-API on Linux).
// On Windows, also manages a pre-allocated ring of shared VRAM-only ID3D11Texture2D surfaces
// for zero-copy D3D11VA -> Vulkan interop (VK_KHR_external_memory_win32).
class HwContext {
public:
    // Must be >= PlaybackEngine::kVideoPoolSize so every FramePool slot owns a unique
    // shared VRAM texture and the decoder can never overwrite an unpresented frame.
    static constexpr uint32_t kSharedSurfaceCount = 16;

    HwContext() noexcept;
    ~HwContext() noexcept;

    HwContext(const HwContext&) = delete;
    HwContext& operator=(const HwContext&) = delete;

    // Attempts to initialize the platform hardware decode device.
    // Returns ok even if HW unavailable? No: returns Err when HW init fails so caller can fall back.
    [[nodiscard]] core::Result<void> initialize();
    void shutdown() noexcept;

    [[nodiscard]] bool is_valid() const noexcept { return backend_ != HwBackend::None; }
    [[nodiscard]] HwBackend backend() const noexcept { return backend_; }
    [[nodiscard]] AVPixelFormat hw_pixel_format() const noexcept { return hw_pix_fmt_; }
    [[nodiscard]] AVBufferRef* device_ref() const noexcept;
    [[nodiscard]] AdapterLuid adapter_luid() const noexcept { return adapter_luid_; }

    // GPU-to-GPU VRAM copy from FFmpeg D3D11VA decoder slice into the dedicated shared
    // NT-handle texture bound to `pool_slot_index`, synchronized via D3D11 event query.
    // Returns false if zero-copy export is unsupported or fails (caller falls back safely).
    [[nodiscard]] bool export_d3d11_frame(const AVFrame* hw_frame,
                                          uint32_t pool_slot_index,
                                          VideoFrame& out_frame) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    HwBackend backend_{HwBackend::None};
    AVPixelFormat hw_pix_fmt_{AV_PIX_FMT_NONE};
    AdapterLuid adapter_luid_{};
};

} // namespace koyuki::decode
