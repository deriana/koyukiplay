#pragma once

#include "app/commands.hpp"
#include "app/history.hpp"
#include "app/player_session.hpp"
#include "app/playlist.hpp"
#include "app/settings.hpp"
#include "app/thumbnailer.hpp"
#include "app/ui/theme.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace koyuki::app::ui {

struct Aspect {
    const char* name;
    double ratio; // 0 follows the file
};
inline constexpr std::array<Aspect, 6> kAspects = {{
    {"as in the file", 0.0},
    {"16:9", 16.0 / 9.0},
    {"4:3", 4.0 / 3.0},
    {"21:9", 21.0 / 9.0},
    {"2.39:1", 2.39},
    {"1:1", 1.0},
}};

// What the UI shows. Valid for one frame.
struct UiView {
    PlayerState state{PlayerState::Empty};
    const PlayerSession& session;
    const PlaybackStats& stats;
    const Playlist& playlist;
    const History& history;
    Settings& settings; // After changing it, send Command::ApplySettings.
    size_t aspect{0}; // Index in kAspects
    double zoom{1.0};
    bool fullscreen{false};
    bool floating{false}; // A small window without a frame
    bool on_top{false};   // Of other windows
    bool statistics_visible{false};

    [[nodiscard]] bool has_media() const noexcept { return session.has_media(); }
    [[nodiscard]] int64_t start_ns() const noexcept { return session.media_info().start_ns; }
    // Time since the start of the file, for display.
    [[nodiscard]] int64_t elapsed_ns() const noexcept;
    [[nodiscard]] const char* key(Command command) const noexcept {
        return settings.keys.text(command).c_str();
    }
};

enum class Panel : uint8_t {
    None,
    Sound,
    Settings,
    Keys,
    About,
};

// Space at the window edges taken by controls that are always shown, in ImGui units.
struct Insets {
    float top{0.0f};
    float right{0.0f};
    float bottom{0.0f};
};

// Bars, menus and panels on top of the video. Reads the state of the player and answers with
// actions; it never changes the player itself.
class PlayerUi {
public:
    // Call once after the ImGui context exists.
    void load_fonts() { theme_.load_fonts(); }
    void set_scale(float scale) { theme_.apply(scale); }

    // Call between ImGui::NewFrame() and ImGui::Render().
    void draw(const UiView& view, ActionList& actions);

    // Closes the topmost menu or panel. Returns false when none is open.
    bool close_top();
    void open_panel(Panel panel) noexcept { panel_ = panel_ == panel ? Panel::None : panel; }

    void toggle_playlist() noexcept { playlist_visible_ = !playlist_visible_; }
    [[nodiscard]] bool playlist_visible() const noexcept { return playlist_visible_; }

    // The picture to show above the seek bar.
    void set_thumbnail(const Thumbnail& thumbnail);
    void clear_thumbnail() noexcept { thumbnail_size_ = {}; }
    [[nodiscard]] bool has_thumbnail() const noexcept { return thumbnail_size_.x > 0.0f; }

    // The command that gets the next key the user presses.
    [[nodiscard]] std::optional<Command> waiting_for_key() const noexcept { return key_wanted_; }
    void stop_waiting_for_key() noexcept { key_wanted_.reset(); }

    // Shows a short message for a moment.
    void show_message(std::string_view text);

    [[nodiscard]] bool menu_bar_visible() const noexcept { return menu_bar_.visible(); }
    [[nodiscard]] bool control_bar_visible() const noexcept { return control_bar_.visible(); }
    [[nodiscard]] bool controls_visible() const noexcept {
        return menu_bar_visible() || control_bar_visible();
    }
    [[nodiscard]] Insets insets() const noexcept { return insets_; }

private:
    static constexpr float kControlBarHeight = 104.0f;

    // A bar at an edge of the window that fades in and out.
    struct EdgeBar {
        float alpha{1.0f};
        bool shown{true};
        double shown_until{0.0};

        [[nodiscard]] bool visible() const noexcept { return alpha > 0.0f; }
        void update(bool wanted, bool hold, double now, float delta);
    };

    void update_visibility(const UiView& view);
    void handle_video_mouse(const UiView& view, ActionList& actions);
    void draw_start_screen(const UiView& view, ActionList& actions);
    void draw_recent_files(const UiView& view, ActionList& actions, size_t count);
    void draw_message();

    void draw_control_bar(const UiView& view, ActionList& actions);
    void draw_seek_bar(const UiView& view, ActionList& actions, float width);
    void draw_volume(const UiView& view, ActionList& actions, float slider_width);

    void draw_menu_bar(const UiView& view, ActionList& actions);
    // Takes the place of the menu bar and the title bar in the floating window.
    void draw_floating_bar(const UiView& view, ActionList& actions);
    void draw_context_menu(const UiView& view, ActionList& actions);
    void draw_menus(const UiView& view, ActionList& actions);
    void draw_speed_menu(const UiView& view, ActionList& actions);
    void draw_subtitle_menu(const UiView& view, ActionList& actions);
    void draw_audio_track_menu(const UiView& view, ActionList& actions);
    void draw_chapter_menu(const UiView& view, ActionList& actions);

    void draw_playlist(const UiView& view, ActionList& actions);
    void draw_panel(const UiView& view, ActionList& actions);
    void draw_settings(const UiView& view, ActionList& actions);
    void draw_key_settings(const UiView& view, ActionList& actions);

    Theme theme_{};
    Panel panel_{Panel::None};
    Insets insets_{};
    EdgeBar menu_bar_{};
    EdgeBar control_bar_{};
    double last_activity_{0.0}; // ImGui time of the last mouse movement
    bool close_popups_{false};
    bool scrubbing_{false};
    bool playlist_visible_{false};
    size_t playlist_scrolled_to_{SIZE_MAX}; // The entry that has been brought into view

    std::optional<Command> key_wanted_{};
    // Registered with ImGui, whose renderer copies it to the GPU.
    std::unique_ptr<ImTextureData> thumbnail_{};
    ImVec2 thumbnail_size_{}; // Of the part in use; zero while there is no picture
    float preview_at_{-1.0f}; // Where on the seek bar the last picture was asked for

    std::array<char, 256> message_{};
    double message_until_{0.0};
};

} // namespace koyuki::app::ui
