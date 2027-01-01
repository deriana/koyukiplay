#include "app/fullscreen_switch.hpp"
#include "app/player_app.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string_view>

// The parts of PlayerApp that change the window: fullscreen, floating and on top of others.
namespace koyuki::app {

namespace {

constexpr float kFloatingWidth = 480.0f; // In design pixels, like the next two
constexpr float kFloatingMinHeight = 200.0f;
constexpr float kFloatingMargin = 24.0f; // Distance to the corner of the screen
constexpr float kResizeEdge = 6.0f;

} // namespace

bool PlayerApp::is_fullscreen() const noexcept {
    return (SDL_GetWindowFlags(window_.get()) & SDL_WINDOW_FULLSCREEN) != 0;
}

void PlayerApp::toggle_fullscreen() {
    set_floating(false);
    const bool leaving = is_fullscreen();
    {
        const FullscreenSwitch quiet(window_.get(), leaving && settings_.window_maximized);
        SDL_SetWindowFullscreen(window_.get(), !leaving);
    }
    renderer_.notify_resize(0, 0);
}

int PlayerApp::to_window_units(float length) const {
    return static_cast<int>(length * ui_scale() + 0.5f);
}

void PlayerApp::set_normal_minimum_size() {
    // Smaller than this, the controls no longer fit.
    SDL_SetWindowMinimumSize(window_.get(), to_window_units(480.0f), to_window_units(270.0f));
}

void PlayerApp::fit_window_to_video() {
    const demux::MediaInfo& info = session_.media_info();
    if (info.width <= 0 || info.height <= 0 || floating_) {
        return;
    }
    const double limit = ui_scale();
    const double scale = std::min({limit,
                                   1280.0 * limit / static_cast<double>(info.width),
                                   720.0 * limit / static_cast<double>(info.height)});
    SDL_SetWindowSize(window_.get(),
                      std::max(static_cast<int>(info.width * scale + 0.5), 1),
                      std::max(static_cast<int>(info.height * scale + 0.5), 1));
}

void PlayerApp::remember_window_size() {
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window_.get());
    if (floating_ ||
        (flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN)) != 0) {
        return;
    }
    settings_.window_maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
    if (!settings_.window_maximized) {
        (void)SDL_GetWindowSize(window_.get(), &settings_.window_width, &settings_.window_height);
    }
    save_settings_soon();
}

// ---------------------------------------------------------------------------
// On top of other windows, and the small floating window
// ---------------------------------------------------------------------------
bool PlayerApp::is_on_top() const noexcept {
    return floating_ ? settings_.floating_on_top : settings_.always_on_top;
}

void PlayerApp::toggle_on_top() {
    bool& on_top = floating_ ? settings_.floating_on_top : settings_.always_on_top;
    on_top = !on_top;
    SDL_SetWindowAlwaysOnTop(window_.get(), on_top);
    save_settings_soon();
    ui_.show_message(on_top ? "Stays on top of other windows" : "No longer on top");
}

double PlayerApp::floating_aspect() const {
    const demux::MediaInfo& info = session_.media_info();
    double aspect = ui::kAspects[aspect_].ratio;
    if (aspect <= 0.0) {
        aspect = info.width > 0 && info.height > 0
                     ? static_cast<double>(info.width) * static_cast<double>(sample_aspect_) /
                           static_cast<double>(info.height)
                     : 16.0 / 9.0;
    }
    // The controls need some room, so very tall and very wide pictures keep black bars.
    return std::clamp(aspect, 1.2, static_cast<double>(kFloatingWidth / kFloatingMinHeight));
}

void PlayerApp::shape_floating_window(int right, int bottom, int width) {
    SDL_Window* window = window_.get();
    floating_aspect_ = floating_aspect();
    if (SDL_Rect room{};
        SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window), &room)) {
        width = std::min({width, room.w, static_cast<int>(room.h * floating_aspect_)});
    }
    const int height = static_cast<int>(std::lround(width / floating_aspect_));
    const auto ratio = static_cast<float>(floating_aspect_);
    // The size comes last, because setting the ratio also asks for the size from before.
    SDL_SetWindowAspectRatio(window, ratio, ratio);
    SDL_SetWindowSize(window, width, height);
    SDL_SetWindowPosition(window, right - width, bottom - height);
}

void PlayerApp::correct_position_on_x11() {
    // The window manager makes the new frame a little later. Until SDL knows its size, the window
    // ends up lower by the height of the title bar, so ask again until it stays in its place.
    const char* driver = SDL_GetCurrentVideoDriver();
    if (driver == nullptr || std::string_view(driver) != "x11") {
        return;
    }
    SDL_Window* window = window_.get();
    constexpr uint64_t kGiveUpAfterMs = 300; // Some window managers choose the place themselves.
    const uint64_t give_up_at = SDL_GetTicks() + kGiveUpAfterMs;
    int times_right = 0;
    while (times_right < 3 && SDL_GetTicks() < give_up_at) {
        SDL_SyncWindow(window);
        SDL_Point now{};
        SDL_GetWindowPosition(window, &now.x, &now.y);
        if (now.x == normal_rect_.x && now.y == normal_rect_.y) {
            ++times_right;
        } else {
            times_right = 0;
            SDL_SetWindowPosition(window, normal_rect_.x, normal_rect_.y);
        }
        SDL_Delay(5);
    }
}

void PlayerApp::set_floating(bool floating) {
    if (floating == floating_) {
        return;
    }
    SDL_Window* window = window_.get();
    if (is_fullscreen()) {
        toggle_fullscreen();
        SDL_SyncWindow(window);
    }
    const FullscreenSwitch quiet(window, false);
    if (floating) {
        normal_maximized_ = (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) != 0;
        if (normal_maximized_) {
            SDL_RestoreWindow(window);
            SDL_SyncWindow(window);
        }
        SDL_GetWindowPosition(window, &normal_rect_.x, &normal_rect_.y);
        SDL_GetWindowSize(window, &normal_rect_.w, &normal_rect_.h);
        floating_ = true;
        if (ui_.playlist_visible()) {
            ui_.toggle_playlist(); // It would leave no room for the picture.
        }
        SDL_Rect room = normal_rect_;
        (void)SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window), &room);
        SDL_SetWindowBordered(window, false);
        SDL_SetWindowMinimumSize(
            window, to_window_units(kFloatingWidth), to_window_units(kFloatingMinHeight));
        const int margin = to_window_units(kFloatingMargin);
        shape_floating_window(room.x + room.w - margin,
                              room.y + room.h - margin,
                              std::max(settings_.floating_width, to_window_units(kFloatingWidth)));
        SDL_SetWindowHitTest(window, &PlayerApp::floating_edge_at, this);
    } else {
        (void)SDL_GetWindowSize(window, &settings_.floating_width, nullptr);
        floating_ = false;
        moving_window_ = false;
        SDL_SetWindowHitTest(window, nullptr, nullptr);
        SDL_SetWindowAspectRatio(window, 0.0f, 0.0f);
        SDL_SetWindowBordered(window, true);
        SDL_SyncWindow(window);
        set_normal_minimum_size();
        SDL_SetWindowSize(window, normal_rect_.w, normal_rect_.h);
        SDL_SetWindowPosition(window, normal_rect_.x, normal_rect_.y);
        correct_position_on_x11();
        if (normal_maximized_) {
            SDL_MaximizeWindow(window);
        }
        save_settings_soon();
    }
    SDL_SetWindowAlwaysOnTop(window, is_on_top());
    renderer_.notify_resize(0, 0);
}

void PlayerApp::update_floating_window() {
    if (!floating_) {
        return;
    }
    if (std::abs(floating_aspect() - floating_aspect_) > 0.001) {
        SDL_Rect now{};
        SDL_GetWindowPosition(window_.get(), &now.x, &now.y);
        SDL_GetWindowSize(window_.get(), &now.w, &now.h);
        shape_floating_window(now.x + now.w, now.y + now.h, now.w);
    }
    if (moving_window_) {
        SDL_FPoint mouse{};
        if ((SDL_GetGlobalMouseState(&mouse.x, &mouse.y) & SDL_BUTTON_LMASK) == 0) {
            moving_window_ = false;
            return;
        }
        SDL_SetWindowPosition(window_.get(),
                              static_cast<int>(std::lround(mouse.x - grabbed_at_.x)),
                              static_cast<int>(std::lround(mouse.y - grabbed_at_.y)));
    }
}

void PlayerApp::begin_moving_window() {
    SDL_Point corner{};
    if (!floating_ || !SDL_GetWindowPosition(window_.get(), &corner.x, &corner.y)) {
        return;
    }
    (void)SDL_GetGlobalMouseState(&grabbed_at_.x, &grabbed_at_.y);
    grabbed_at_.x -= static_cast<float>(corner.x);
    grabbed_at_.y -= static_cast<float>(corner.y);
    moving_window_ = true;
}

// A window without a frame has no edges to drag, so these stand in for them.
SDL_HitTestResult SDLCALL PlayerApp::floating_edge_at(SDL_Window* window,
                                                      const SDL_Point* at,
                                                      void* app) {
    const int edge = static_cast<const PlayerApp*>(app)->to_window_units(kResizeEdge);
    int width = 0;
    int height = 0;
    SDL_GetWindowSize(window, &width, &height);
    const bool left = at->x < edge;
    const bool right = at->x >= width - edge;
    if (at->y < edge) {
        return left    ? SDL_HITTEST_RESIZE_TOPLEFT
               : right ? SDL_HITTEST_RESIZE_TOPRIGHT
                       : SDL_HITTEST_RESIZE_TOP;
    }
    if (at->y >= height - edge) {
        return left    ? SDL_HITTEST_RESIZE_BOTTOMLEFT
               : right ? SDL_HITTEST_RESIZE_BOTTOMRIGHT
                       : SDL_HITTEST_RESIZE_BOTTOM;
    }
    return left    ? SDL_HITTEST_RESIZE_LEFT
           : right ? SDL_HITTEST_RESIZE_RIGHT
                   : SDL_HITTEST_NORMAL;
}

// Windows keeps SDL_PollEvent() from returning for as long as the user drags the window or its
// edge. Without this, the old picture would be stretched to the new size until they let go.
bool SDLCALL PlayerApp::draw_during_resize(void* app, SDL_Event* event) {
    const bool resized = event->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED;
    if ((!resized && event->type != SDL_EVENT_WINDOW_EXPOSED) || !SDL_IsMainThread()) {
        return true;
    }
    auto& self = *static_cast<PlayerApp*>(app);
    if (self.waiting_for_events_) {
        self.waiting_for_events_ = false;
        if (resized) {
            self.renderer_.notify_resize(static_cast<uint32_t>(event->window.data1),
                                         static_cast<uint32_t>(event->window.data2));
        }
        (void)self.draw_frame();
        self.waiting_for_events_ = true;
    }
    return true;
}

} // namespace koyuki::app
