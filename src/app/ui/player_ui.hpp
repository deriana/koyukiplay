#pragma once

#include "app/commands.hpp"
#include "app/history.hpp"
#include "app/player_session.hpp"
#include "app/playlist.hpp"
#include "app/settings.hpp"
#include "app/ui/theme.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace koyuki::app::ui {

// What the UI shows. Valid for one frame.
struct UiView {
    PlayerState state{PlayerState::Empty};
    const PlayerSession& session;
    const PlaybackStats& stats;
    const Playlist& playlist;
    const History& history;
    Settings& settings; // After changing it, send Command::ApplySettings.
    bool fullscreen{false};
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

    // Shows a short message for a moment.
    void show_message(std::string_view text);

    [[nodiscard]] bool controls_visible() const noexcept { return alpha_ > 0.0f; }
    [[nodiscard]] Insets insets() const noexcept { return insets_; }

private:
    void update_visibility(const UiView& view);
    void handle_video_mouse(const UiView& view, ActionList& actions);
    void draw_start_screen(const UiView& view, ActionList& actions);
    void draw_recent_files(const UiView& view, ActionList& actions, size_t count);
    void draw_message();

    void draw_control_bar(const UiView& view, ActionList& actions);
    void draw_seek_bar(const UiView& view, ActionList& actions, float width);
    void draw_volume(const UiView& view, ActionList& actions, float slider_width);

    void draw_menu_bar(const UiView& view, ActionList& actions);
    void draw_context_menu(const UiView& view, ActionList& actions);
    void draw_menus(const UiView& view, ActionList& actions);
    void draw_speed_menu(const UiView& view, ActionList& actions);
    void draw_subtitle_menu(const UiView& view, ActionList& actions);
    void draw_audio_track_menu(const UiView& view, ActionList& actions);
    void draw_chapter_menu(const UiView& view, ActionList& actions);

    void draw_playlist(const UiView& view, ActionList& actions);
    void draw_panel(const UiView& view, ActionList& actions);

    Theme theme_{};
    Panel panel_{Panel::None};
    Insets insets_{};
    float alpha_{1.0f};        // Of the bars
    double last_activity_{0.0}; // ImGui time of the last mouse movement
    bool close_popups_{false};
    bool scrubbing_{false};
    bool playlist_visible_{false};
    size_t playlist_scrolled_to_{SIZE_MAX}; // The entry that has been brought into view

    std::array<char, 256> message_{};
    double message_until_{0.0};
};

} // namespace koyuki::app::ui
