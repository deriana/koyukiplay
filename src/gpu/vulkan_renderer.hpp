#pragma once

#include "core/result.hpp"
#include "decode/hw_context.hpp"
#include "decode/video_frame.hpp"
#include "subtitles/ass_renderer.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct SDL_Window;

namespace koyuki::gpu {

struct VulkanInitConfig {
    SDL_Window* window{nullptr}; // nullptr for headless compute-only validation mode
    decode::AdapterLuid preferred_luid{};
    bool enable_validation{
#if defined(NDEBUG)
        false
#else
        true
#endif
    };
};

struct GpuTelemetry {
    std::string adapter_name{};
    double yuv_pass_ms{0.0};
    uint64_t validation_errors{0};
    bool validation_enabled{false};
    bool d3d11_interop_supported{false};
};

// Callback invoked inside Vulkan 1.3 dynamic rendering pass to draw Dear ImGui overlay.
using OverlayRecordCallback = void (*)(void* vk_command_buffer, void* user_data);

// Vulkan 1.3 native GPU renderer:
// - Dynamic rendering + Synchronization2 (zero VkRenderPass/VkFramebuffer boilerplate)
// - Compute shader yuv_to_rgb.comp (NV12, P010, YUV420P8, YUV420P10 Hi10P, BT.709/BT.2020 + HDR->SDR)
// - Zero-copy D3D11VA -> Vulkan shared NT handle import (Windows)
// - Pre-allocated persistently mapped staging ring buffer (zero per-frame allocations)
class VulkanRenderer {
public:
    VulkanRenderer() noexcept;
    ~VulkanRenderer() noexcept;

    VulkanRenderer(const VulkanRenderer&) = delete;
    VulkanRenderer& operator=(const VulkanRenderer&) = delete;

    [[nodiscard]] core::Result<void> initialize(const VulkanInitConfig& config);
    void shutdown() noexcept;

    // Initializes Dear ImGui Vulkan 1.3 backend bound to this renderer's device and swapchain format.
    [[nodiscard]] core::Result<void> init_imgui(SDL_Window* window);
    void shutdown_imgui() noexcept;

    void notify_resize(uint32_t width, uint32_t height) noexcept;

    // Uploads `frame` (if non-null) via yuv_to_rgb.comp, blends optional GPU subtitle overlay
    // (`subtitle_blend.frag`), presents with optional temporal interpolation (`blend_alpha`),
    // and invokes optional Dear ImGui overlay recording inside the dynamic rendering pass.
    [[nodiscard]] core::Result<void> render_frame(
        const decode::VideoFrame* frame,
        const sub::SubtitleOverlay* subtitle = nullptr,
        float temporal_blend_alpha = 1.0f,
        OverlayRecordCallback overlay_cb = nullptr,
        void* overlay_user_data = nullptr);

    // Executes yuv_to_rgb.comp on a frame in headless mode (no swapchain) for automated verification.
    [[nodiscard]] core::Result<void> run_headless_convert(const decode::VideoFrame& frame);

    [[nodiscard]] bool is_initialized() const noexcept;
    [[nodiscard]] bool d3d11_interop_supported() const noexcept;
    [[nodiscard]] uint32_t swapchain_width() const noexcept;
    [[nodiscard]] uint32_t swapchain_height() const noexcept;
    [[nodiscard]] GpuTelemetry telemetry() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace koyuki::gpu
