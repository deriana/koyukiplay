#pragma once

#include "app/commands.hpp"
#include "app/file_dialog.hpp"
#include "app/history.hpp"
#include "app/player_session.hpp"
#include "app/playlist.hpp"
#include "app/settings.hpp"
#include "app/single_instance.hpp"
#include "app/taskbar_buttons.hpp"
#include "app/telemetry_hud.hpp"
#include "app/thumbnailer.hpp"
#include "app/ui/player_ui.hpp"
#include "core/frame_pool.hpp"
#include "gpu/vulkan_renderer.hpp"

#include <SDL3/SDL.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <vector>

namespace koyuki::app {

struct PlayerAppConfig {
    bool force_software_decode{false};
    // Size of the UI, where 1 fits a display at 100 %. 0 follows the display.
    float ui_scale{0.0f};
    // Where settings are kept. Empty remembers nothing.
    std::filesystem::path config_dir{};
    // Where other starts of the player hand over their files. Has to outlive the window.
    SingleInstance* instance{nullptr};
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
    // Plays the first file. Folders stand for the media files in them; a single file brings the
    // others from its folder along as the playlist. Subtitle files are added to what plays.
    void open_files(const std::vector<std::string>& utf8_paths);
    void run_command(const Action& action);

    // Runs until the user quits.
    void run();
    // Handles pending events and presents one frame. Returns false once the user has quit.
    bool run_frame();

    [[nodiscard]] PlayerSession& session() noexcept { return session_; }
    [[nodiscard]] const Playlist& playlist() const noexcept { return playlist_; }
    [[nodiscard]] const Settings& settings() const noexcept { return settings_; }
    [[nodiscard]] const History& history() const noexcept { return history_; }
    [[nodiscard]] const ui::PlayerUi& ui() const noexcept { return ui_; }
    [[nodiscard]] gpu::VulkanRenderer& renderer() noexcept { return renderer_; }
    [[nodiscard]] SDL_Window* window() const noexcept { return window_.get(); }
    [[nodiscard]] const TaskbarButtons& taskbar() const noexcept { return taskbar_; }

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
    // The part of run_frame() that comes after the events.
    bool draw_frame();
    static bool SDLCALL draw_during_resize(void* app, SDL_Event* event);
    void handle_key(const SDL_KeyboardEvent& key);
    void handle_key_up(const SDL_KeyboardEvent& key);
    void handle_file_drop(const SDL_Event& event);
    void open_file_dialog(FileDialog::Kind kind);
    void take_dialog_result();
    void take_handed_over_files();
    void update_taskbar();
    // Plays the first file and keeps the playlist, which gets the files that it does not have yet.
    void play_with_playlist(const std::vector<std::string>& utf8_paths);
    void add_files(const std::vector<std::string>& utf8_paths);
    void load_subtitle_file(const std::string& utf8_path);
    // Loads the subtitle files that belong to the video and shows the first one.
    void load_subtitles_beside();

    // Plays an entry of the playlist. Returns false when it cannot be opened.
    bool play_item(size_t index);
    void advance_after_end();

    void load_settings();
    // Makes the player follow the settings and saves them soon.
    void apply_settings();
    void save_settings();
    void save_settings_soon() noexcept;
    // Notes where the current file is, for the next time it is opened.
    void remember_position();
    void save_history();
    void remember_window_size();

    [[nodiscard]] bool is_fullscreen() const noexcept;
    void toggle_fullscreen();
    // A small window without a frame in the corner of the screen, on top of the others.
    void correct_position_on_x11();
    void set_floating(bool floating);
    void shape_floating_window(int right, int bottom, int width);
    [[nodiscard]] double floating_aspect() const;
    void update_floating_window();
    void begin_moving_window();
    static SDL_HitTestResult SDLCALL floating_edge_at(SDL_Window* window,
                                                      const SDL_Point* at,
                                                      void* app);
    [[nodiscard]] bool is_on_top() const noexcept;
    void toggle_on_top();
    void change_speed(double speed);
    void change_volume(double volume);
    void change_audio_delay(int64_t delay_ns);
    void change_subtitle_delay(int64_t delay_ns);
    void change_zoom(double zoom);
    void mark_repeat();
    void seek_by(int64_t delta_ns);
    void take_screenshot();
    void report_screenshot();
    [[nodiscard]] std::filesystem::path screenshot_folder() const;
    // Gives a command the key the user just pressed in the settings.
    void assign_key(Command command, const SDL_KeyboardEvent& key);
    void show_position();
    void show_track(const char* kind,
                    int32_t index,
                    const std::string& title,
                    const std::string& language);
    void release_pictures() noexcept;
    void fit_window_to_video();
    void update_display_rate();
    // Window units per design pixel.
    [[nodiscard]] float ui_scale() const;
    [[nodiscard]] int to_window_units(float length) const;
    void set_normal_minimum_size();
    void update_ui_scale();
    void update_title();
    void allow_screen_saver(bool allow);
    void build_ui(const PlaybackStats& stats);
    static void record_ui(void* vk_command_buffer, void* user_data);

    // Declaration order is teardown order in reverse: the session releases its pictures while the
    // renderer still exists, and the renderer goes before the window it draws to.
    PlayerAppConfig config_{};
    SdlLibrary sdl_{};
    std::unique_ptr<SDL_Window, SdlWindowDeleter> window_{};
    TaskbarButtons taskbar_{};
    gpu::VulkanRenderer renderer_{};
    // Presented pictures stay referenced for more refreshes than the renderer has frames in
    // flight, so the decoder never overwrites a surface the GPU is still reading.
    std::array<FrameHandle, 3> in_flight_frames_{};
    size_t in_flight_index_{0};
    // Newest picture that could not be shown because the window is minimized.
    FrameHandle held_frame_{};
    PlayerSession session_;
    TelemetryHud hud_{};
    ui::PlayerUi ui_{};
    ActionList actions_{};
    FileDialog file_dialog_{};
    Thumbnailer thumbnailer_{};
    bool thumbnail_expected_{false};
    // The name of the file once it has been written; empty when that failed.
    std::future<std::string> screenshot_{};
    size_t aspect_{0}; // Index in ui::kAspects
    double zoom_{1.0};
    float sample_aspect_{1.0f}; // Of the picture on screen
    std::vector<std::string> dropped_files_{};

    Playlist playlist_{};
    Settings settings_{};
    std::string saved_settings_{}; // As in the file, to skip writing the same text again
    uint64_t save_settings_at_ms_{0}; // 0 while there is nothing to save
    History history_{};
    std::string saved_history_{};
    uint64_t save_history_at_ms_{0};
    double speed_{1.0};               // Kept from file to file, but not between runs
    PlayerState last_state_{PlayerState::Empty};
    bool screen_saver_allowed_{false};

    float applied_ui_scale_{0.0f};
    double ui_ms_{0.0}; // CPU time of building the UI, smoothed

    bool running_{true};
    bool ui_ready_{false};
    bool window_fitted_{false};
    bool waiting_for_events_{false}; // Inside SDL_PollEvent() or the like

    bool floating_{false};
    double floating_aspect_{0.0}; // That the floating window has now
    SDL_Rect normal_rect_{};      // Of the window before it floated
    bool normal_maximized_{false};
    bool moving_window_{false};
    SDL_FPoint grabbed_at_{}; // Where in the window the mouse holds it
    std::string title_{};

    uint64_t fps_window_start_ms_{0};
    uint32_t fps_frames_{0};
    double render_fps_{0.0};
    uint64_t last_input_ms_{0};
    SDL_Keycode skimming_key_{SDLK_UNKNOWN}; // Held down to run through the file
};

} // namespace koyuki::app
