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

enum class ShaderMode : uint8_t {
    Off = 0,
    Cas = 1,
    AnimeUpscale = 2,
};

[[nodiscard]] constexpr std::string_view shader_mode_name(ShaderMode mode) noexcept {
    switch (mode) {
        case ShaderMode::Off:
            return "Off";
        case ShaderMode::Cas:
            return "CAS";
        case ShaderMode::AnimeUpscale:
            return "Anime Upscale";
    }
    return "Off";
}

struct GpuTelemetry {
    std::string adapter_name{};
    double yuv_pass_ms{0.0};
    double upscale_pass_ms{0.0};
    uint64_t validation_errors{0};
    ShaderMode shader_mode{ShaderMode::Off};
    bool validation_enabled{false};
    bool d3d11_interop_supported{false};
};

// Tightly packed 8-bit RGBA pixels, top row first.
struct RgbaImage {
    uint32_t width{0};
    uint32_t height{0};
    std::vector<uint8_t> pixels{};
};

// How the picture is placed in the window.
struct VideoView {
    // Pixels at the edges of the window that the picture stays clear of.
    uint32_t inset_top{0};
    uint32_t inset_right{0};
    uint32_t inset_bottom{0};
    double aspect{0.0}; // Width divided by height; 0 uses what the file says
    double zoom{1.0};   // 1 shows the whole picture; more cuts off its edges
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
    // Waits for the GPU, then forgets the current picture and every imported decoder texture. Call
    // before closing the media file the pictures came from.
    void clear_picture() noexcept;
    void set_video_view(const VideoView& view) noexcept;
    void set_shader_mode(ShaderMode mode) noexcept;
    void cycle_shader_mode() noexcept;
    [[nodiscard]] ShaderMode shader_mode() const noexcept;

    // Uploads `frame` (if non-null) via yuv_to_rgb.comp, runs optional anime_upscale.comp,
    // blends optional GPU subtitle overlay (`subtitle_blend.frag`), presents with optional
    // temporal interpolation (`blend_alpha`), and invokes optional Dear ImGui overlay recording.
    [[nodiscard]] core::Result<void> render_frame(
        const decode::VideoFrame* frame,
        const sub::SubtitleOverlay* subtitle = nullptr,
        float temporal_blend_alpha = 1.0f,
        OverlayRecordCallback overlay_cb = nullptr,
        void* overlay_user_data = nullptr);

    // Executes yuv_to_rgb.comp on a frame in headless mode (no swapchain) for automated verification.
    [[nodiscard]] core::Result<void> run_headless_convert(const decode::VideoFrame& frame);

    // Executes yuv_to_rgb.comp + anime_upscale.comp to (out_w, out_h) in headless mode and updates
    // telemetry().upscale_pass_ms via Vulkan GPU timestamp queries.
    [[nodiscard]] core::Result<void> run_headless_upscale(const decode::VideoFrame& frame,
                                                          uint32_t out_w,
                                                          uint32_t out_h,
                                                          ShaderMode mode);

    // Copies the current picture at its own resolution, without subtitles, scaling or UI. Waits for
    // the GPU.
    [[nodiscard]] core::Result<RgbaImage> read_picture();
    // Makes the next render_frame() keep a copy of everything it puts on screen.
    void request_window_capture() noexcept;
    // The requested copy; empty until that frame has been rendered.
    [[nodiscard]] RgbaImage take_window_capture() noexcept;

    [[nodiscard]] bool is_initialized() const noexcept;
    // Turns false for good once importing a D3D11 texture fails.
    [[nodiscard]] bool d3d11_interop_supported() const noexcept;
    // Size of the part of the window that shows the picture; subtitle overlays should be rendered
    // at this size.
    [[nodiscard]] uint32_t video_area_width() const noexcept;
    [[nodiscard]] uint32_t video_area_height() const noexcept;
    [[nodiscard]] uint32_t swapchain_width() const noexcept;
    [[nodiscard]] uint32_t swapchain_height() const noexcept;
    [[nodiscard]] GpuTelemetry telemetry() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace koyuki::gpu
