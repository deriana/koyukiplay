#include "app/taskbar_buttons.hpp"

#include <utility>

#if defined(_WIN32)
#include "core/logger.hpp"

#include <SDL3/SDL_video.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <commctrl.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cwchar>
#endif

namespace koyuki::app {

#if defined(_WIN32)

namespace {

constexpr UINT_PTR kHookId = 2;

enum Picture : size_t { kPrevious, kPlay, kPause, kNext, kPictureCount };

[[nodiscard]] bool in_box(float x, float y, float left, float right) noexcept {
    return x >= left && x <= right && y >= 0.2f && y <= 0.8f;
}

// A triangle that is 0.6 high at `base` and ends in a point at `tip`.
[[nodiscard]] bool in_triangle(float x, float y, float base, float tip) noexcept {
    const float along = (x - base) / (tip - base);
    const float off_center = y < 0.5f ? 0.5f - y : y - 0.5f;
    return along >= 0.0f && along <= 1.0f && off_center <= 0.3f * (1.0f - along);
}

// Whether the picture covers this point of a square with sides of 1.
[[nodiscard]] bool covers(Picture picture, float x, float y) noexcept {
    switch (picture) {
        case kPrevious:
            return in_box(x, y, 0.18f, 0.28f) || in_triangle(x, y, 0.82f, 0.3f);
        case kPlay:
            return in_triangle(x, y, 0.26f, 0.82f);
        case kPause:
            return in_box(x, y, 0.25f, 0.42f) || in_box(x, y, 0.58f, 0.75f);
        case kNext:
            return in_box(x, y, 0.72f, 0.82f) || in_triangle(x, y, 0.18f, 0.7f);
        case kPictureCount:
            break;
    }
    return false;
}

[[nodiscard]] bool taskbar_is_light() noexcept {
    DWORD light = 0;
    DWORD size = sizeof(light);
    return RegGetValueW(HKEY_CURRENT_USER,
                        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        L"SystemUsesLightTheme",
                        RRF_RT_REG_DWORD,
                        nullptr,
                        &light,
                        &size) == ERROR_SUCCESS &&
           light != 0;
}

// Returns null on failure, which leaves the button empty.
[[nodiscard]] HICON draw_icon(Picture picture, int size, uint8_t gray) noexcept {
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = size;
    info.bmiHeader.biHeight = -size; // From the top down
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    const HBITMAP color = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    const HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    HICON icon = nullptr;
    if (color != nullptr && mask != nullptr) {
        constexpr int kSamples = 8; // In each direction, for smooth edges
        auto* pixel = static_cast<uint32_t*>(bits);
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                int covered = 0;
                for (int i = 0; i < kSamples * kSamples; ++i) {
                    const float at_x = static_cast<float>(x) +
                                       (static_cast<float>(i % kSamples) + 0.5f) / kSamples;
                    const float at_y = static_cast<float>(y) +
                                       (static_cast<float>(i / kSamples) + 0.5f) / kSamples;
                    covered += covers(picture,
                                      at_x / static_cast<float>(size),
                                      at_y / static_cast<float>(size))
                                   ? 1
                                   : 0;
                }
                const auto alpha =
                    static_cast<uint32_t>(covered * 255 / (kSamples * kSamples));
                *pixel++ = (alpha << 24) | (uint32_t{gray} << 16) | (uint32_t{gray} << 8) | gray;
            }
        }
        ICONINFO parts{};
        parts.fIcon = TRUE;
        parts.hbmColor = color;
        parts.hbmMask = mask;
        icon = CreateIconIndirect(&parts);
    }
    if (color != nullptr) {
        DeleteObject(color);
    }
    if (mask != nullptr) {
        DeleteObject(mask);
    }
    return icon;
}

} // namespace

struct TaskbarButtons::Impl {
    HWND hwnd{nullptr};
    bool com_started{false};
    UINT created_message{0};
    Microsoft::WRL::ComPtr<ITaskbarList3> taskbar{};
    std::array<HICON, kPictureCount> icons{};
    State state{};
    std::vector<Command> clicks{};
    bool visible{false};

    ~Impl() noexcept {
        if (hwnd != nullptr) {
            (void)RemoveWindowSubclass(hwnd, &Impl::handle, kHookId);
        }
        free_icons();
        taskbar.Reset();
        if (com_started) {
            CoUninitialize();
        }
    }

    void free_icons() noexcept {
        for (HICON& icon : icons) {
            if (icon != nullptr) {
                DestroyIcon(std::exchange(icon, nullptr));
            }
        }
    }

    void draw_icons() noexcept {
        free_icons();
        const int size = GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForWindow(hwnd));
        const uint8_t gray = taskbar_is_light() ? 0x20 : 0xF0;
        for (size_t i = 0; i < icons.size(); ++i) {
            icons[i] = draw_icon(static_cast<Picture>(i), size, gray);
        }
    }

    [[nodiscard]] std::array<THUMBBUTTON, 3> buttons() const noexcept {
        const auto button = [&](UINT place, Picture picture, const wchar_t* tip, bool enabled) {
            THUMBBUTTON result{};
            result.dwMask = THB_ICON | THB_TOOLTIP | THB_FLAGS;
            result.iId = kFirstButtonId + place;
            result.hIcon = icons[picture];
            (void)wcscpy_s(result.szTip, tip);
            result.dwFlags = enabled ? THBF_ENABLED : THBF_DISABLED;
            return result;
        };
        return {button(0, kPrevious, L"Previous file", state.can_go_back),
                button(1,
                       state.playing ? kPause : kPlay,
                       state.playing ? L"Pause" : L"Play",
                       state.can_play),
                button(2, kNext, L"Next file", state.can_go_on)};
    }

    void add() noexcept {
        draw_icons();
        auto all = buttons();
        const HRESULT added =
            taskbar->ThumbBarAddButtons(hwnd, static_cast<UINT>(all.size()), all.data());
        visible = SUCCEEDED(added);
        if (!visible) {
            core::Logger::warn("app", "The taskbar did not accept the buttons");
        }
    }

    void show_state() noexcept {
        if (visible) {
            auto all = buttons();
            (void)taskbar->ThumbBarUpdateButtons(hwnd, static_cast<UINT>(all.size()), all.data());
        }
    }

    void clicked(UINT id) {
        constexpr std::array kCommands{
            Command::PreviousFile, Command::PlayPause, Command::NextFile};
        clicks.push_back(kCommands[id - kFirstButtonId]);
    }

    static LRESULT CALLBACK handle(HWND window,
                                   UINT message,
                                   WPARAM wparam,
                                   LPARAM lparam,
                                   UINT_PTR /*id*/,
                                   DWORD_PTR data) noexcept {
        auto& self = *reinterpret_cast<Impl*>(data);
        if (message == self.created_message) {
            self.add(); // Also comes again after Explorer has been restarted.
        } else if (message == WM_COMMAND && HIWORD(wparam) == THBN_CLICKED) {
            if (const UINT id = LOWORD(wparam); id >= kFirstButtonId && id < kFirstButtonId + 3) {
                self.clicked(id);
                return 0;
            }
        } else if (self.visible && (message == WM_SETTINGCHANGE || message == WM_DPICHANGED)) {
            self.draw_icons(); // The taskbar may have turned light or dark.
            self.show_state();
        }
        return DefSubclassProc(window, message, wparam, lparam);
    }
};

TaskbarButtons::TaskbarButtons() noexcept = default;
TaskbarButtons::~TaskbarButtons() noexcept = default;

void TaskbarButtons::attach(SDL_Window* window) {
    auto impl = std::make_unique<Impl>();
    const auto hwnd = static_cast<HWND>(SDL_GetPointerProperty(
        SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    impl->com_started = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
    impl->created_message = RegisterWindowMessageW(L"TaskbarButtonCreated");
    if (hwnd == nullptr || impl->created_message == 0 ||
        FAILED(CoCreateInstance(CLSID_TaskbarList,
                                nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(impl->taskbar.GetAddressOf()))) ||
        FAILED(impl->taskbar->HrInit())) {
        core::Logger::warn("app", "No buttons on the taskbar");
        return;
    }
    if (SetWindowSubclass(
            hwnd, &Impl::handle, kHookId, reinterpret_cast<DWORD_PTR>(impl.get())) == FALSE) {
        return;
    }
    impl->hwnd = hwnd;
    impl_ = std::move(impl);
}

void TaskbarButtons::update(const State& state) noexcept {
    if (impl_ && state != impl_->state) {
        impl_->state = state;
        impl_->show_state();
    }
}

std::vector<Command> TaskbarButtons::take_clicks() noexcept {
    return impl_ ? std::exchange(impl_->clicks, {}) : std::vector<Command>{};
}

bool TaskbarButtons::visible() const noexcept {
    return impl_ && impl_->visible;
}

#else

struct TaskbarButtons::Impl {};

TaskbarButtons::TaskbarButtons() noexcept = default;
TaskbarButtons::~TaskbarButtons() noexcept = default;
void TaskbarButtons::attach(SDL_Window* /*window*/) {}
void TaskbarButtons::update(const State& /*state*/) noexcept {}
std::vector<Command> TaskbarButtons::take_clicks() noexcept {
    return {};
}
bool TaskbarButtons::visible() const noexcept {
    return false;
}

#endif

} // namespace koyuki::app
