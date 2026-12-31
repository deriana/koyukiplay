#include "app/fullscreen_switch.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <commctrl.h>
#include <dwmapi.h>
#endif

#include <SDL3/SDL_video.h>

namespace koyuki::app {

#if defined(_WIN32)
namespace {

constexpr UINT_PTR kHookId = 1;

void disable_animation(HWND hwnd, BOOL disabled) noexcept {
    (void)DwmSetWindowAttribute(
        hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &disabled, sizeof(disabled));
}

} // namespace

struct FullscreenSwitch::Hook {
    static LRESULT CALLBACK handle(HWND hwnd,
                                   UINT message,
                                   WPARAM wparam,
                                   LPARAM lparam,
                                   UINT_PTR /*id*/,
                                   DWORD_PTR data) noexcept {
        auto& size = *reinterpret_cast<SkippedSize*>(data);
        if (message == WM_WINDOWPOSCHANGING && !size.skipped) {
            auto& change = *reinterpret_cast<WINDOWPOS*>(lparam);
            if ((change.flags & (SWP_NOSIZE | SWP_NOMOVE)) == 0) {
                size = {change.x, change.y, change.cx, change.cy, true};
                change.flags |= SWP_NOSIZE | SWP_NOMOVE;
            }
        }
        return DefSubclassProc(hwnd, message, wparam, lparam);
    }
};

FullscreenSwitch::FullscreenSwitch(SDL_Window* window, bool back_to_maximized) noexcept
    : hwnd_(SDL_GetPointerProperty(
          SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr)) {
    if (hwnd_ == nullptr) {
        return;
    }
    const auto hwnd = static_cast<HWND>(hwnd_);
    disable_animation(hwnd, TRUE);
    if (back_to_maximized) {
        (void)SetWindowSubclass(
            hwnd, &Hook::handle, kHookId, reinterpret_cast<DWORD_PTR>(&size_));
    }
}

FullscreenSwitch::~FullscreenSwitch() noexcept {
    if (hwnd_ == nullptr) {
        return;
    }
    const auto hwnd = static_cast<HWND>(hwnd_);
    (void)RemoveWindowSubclass(hwnd, &Hook::handle, kHookId);
    if (size_.skipped) {
        WINDOWPLACEMENT placement{};
        placement.length = sizeof(placement);
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        if (IsZoomed(hwnd) != FALSE && GetWindowPlacement(hwnd, &placement) != FALSE &&
            GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor) != FALSE) {
            // The size that the window takes when it is no longer maximized. Placements count from
            // the corner of the area without the taskbar.
            const int x = size_.x - static_cast<int>(monitor.rcWork.left - monitor.rcMonitor.left);
            const int y = size_.y - static_cast<int>(monitor.rcWork.top - monitor.rcMonitor.top);
            placement.rcNormalPosition = {x, y, x + size_.width, y + size_.height};
            (void)SetWindowPlacement(hwnd, &placement);
        } else {
            (void)SetWindowPos(hwnd,
                               nullptr,
                               size_.x,
                               size_.y,
                               size_.width,
                               size_.height,
                               SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    disable_animation(hwnd, FALSE);
}
#else
FullscreenSwitch::FullscreenSwitch(SDL_Window* /*window*/, bool /*back_to_maximized*/) noexcept {}
FullscreenSwitch::~FullscreenSwitch() noexcept = default;
#endif

} // namespace koyuki::app
