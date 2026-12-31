#pragma once

struct SDL_Window;

namespace koyuki::app {

// Exists while a window enters or leaves fullscreen. On Windows, SDL restores a maximized window by
// making it small and then maximizing it, and Windows animates that: the picture would zoom out and
// in again. This turns the animation off and skips the small size.
class FullscreenSwitch {
public:
    FullscreenSwitch(SDL_Window* window, bool back_to_maximized) noexcept;
    ~FullscreenSwitch() noexcept;
    FullscreenSwitch(const FullscreenSwitch&) = delete;
    FullscreenSwitch& operator=(const FullscreenSwitch&) = delete;

private:
    struct SkippedSize {
        int x{0};
        int y{0};
        int width{0};
        int height{0};
        bool skipped{false};
    };
    struct Hook;

    void* hwnd_{nullptr};
    SkippedSize size_{};
};

} // namespace koyuki::app
