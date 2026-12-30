#pragma once

#include "app/playback_engine.hpp"
#include "gpu/vulkan_renderer.hpp"

#include <string_view>

namespace koyuki::app {

// Minimal monochrome Koyuki Technical Telemetry HUD toggled with `I` (PRD §2 & §8 Phase 2).
class TelemetryHud {
public:
    void set_visible(bool visible) noexcept { visible_ = visible; }
    void toggle() noexcept { visible_ = !visible_; }
    [[nodiscard]] bool is_visible() const noexcept { return visible_; }

    void build_frame(std::string_view filename,
                     const demux::MediaInfo& media_info,
                     const PlaybackStats& playback_stats,
                     const gpu::GpuTelemetry& gpu_telemetry,
                     double render_fps) const;

    static void record_vulkan_draw_data(void* vk_command_buffer, void* user_data);

private:
    bool visible_{false};
};

} // namespace koyuki::app
