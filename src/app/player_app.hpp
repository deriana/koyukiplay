#pragma once

#include "app/player_session.hpp"
#include "app/telemetry_hud.hpp"
#include "app/ui/theme.hpp"
#include "core/frame_pool.hpp"
#include "gpu/vulkan_renderer.hpp"

#include <SDL3/SDL.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace koyuki::app {

struct PlayerAppConfig {
    bool force_software_decode{false};
    // Size of the UI, where 1 fits a display at 100 %. 0 follows the display.
    float ui_scale{0.0f};
    // Runs right before the UI of each frame is built. Lets a test feed input.
    std::function<void()> before_ui_frame{};
};

// The window: turns input into session calls and draws the picture with the UI on top.
class PlayerApp {
public:
    explicit PlayerApp(std::unique_ptr<audio::IAudioSink> audio_sink = nullptr);
    ~PlayerApp() noexcept;

    PlayerApp(const PlayerApp&) = delete;
    PlayerApp& operator=(const PlayerApp&) = delete;

    // On failure the error message describes the step that failed.
    [[nodiscard]] core::Result<void> initialize(PlayerAppConfig config);
    void open_file(const std::string& utf8_path);

    // Runs until the user quits.
    void run();
    // Handles pending events and presents one frame. Returns false once the user has quit.
    bool run_frame();

    [[nodiscard]] PlayerSession& session() noexcept { return session_; }
    [[nodiscard]] gpu::VulkanRenderer& renderer() noexcept { return renderer_; }
    [[nodiscard]] SDL_Window* window() const noexcept { return window_.get(); }

private:
    using FrameHandle = core::FramePool<decode::VideoFrame>::Handle;

    struct SdlLibrary {
        bool ok{false};
        SdlLibrary() = default;
        ~SdlLibrary() noexcept;
        SdlLibrary(const SdlLibrary&) = delete;
        SdlLibrary& operator=(const SdlLibrary&) = delete;
    };
    struct SdlWindowDeleter {
        void operator()(SDL_Window* window) const noexcept { SDL_DestroyWindow(window); }
    };

    void process_event(const SDL_Event& event);
    void handle_key(const SDL_KeyboardEvent& key);
    void toggle_fullscreen();
    void release_pictures() noexcept;
    void fit_window_to_video();
    void update_display_rate();
    // Window units per design pixel.
    [[nodiscard]] float ui_scale() const;
    void update_ui_scale();
    void update_title();
    void build_ui(const PlaybackStats& stats);
    static void record_ui(void* vk_command_buffer, void* user_data);

    // Declaration order is teardown order in reverse: the session releases its pictures while the
    // renderer still exists, and the renderer goes before the window it draws to.
    PlayerAppConfig config_{};
    SdlLibrary sdl_{};
    std::unique_ptr<SDL_Window, SdlWindowDeleter> window_{};
    gpu::VulkanRenderer renderer_{};
    // Presented pictures stay referenced for more refreshes than the renderer has frames in
    // flight, so the decoder never overwrites a surface the GPU is still reading.
    std::array<FrameHandle, 3> in_flight_frames_{};
    size_t in_flight_index_{0};
    // Newest picture that could not be shown because the window is minimized.
    FrameHandle held_frame_{};
    PlayerSession session_;
    TelemetryHud hud_{};
    ui::Theme theme_{};
    float applied_ui_scale_{0.0f};
    double ui_ms_{0.0}; // CPU time of building the UI, smoothed

    bool running_{true};
    bool ui_ready_{false};
    bool window_fitted_{false};
    std::string title_{};

    uint64_t fps_window_start_ms_{0};
    uint32_t fps_frames_{0};
    double render_fps_{0.0};
    uint64_t last_input_ms_{0};
};

} // namespace koyuki::app
