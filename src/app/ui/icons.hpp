#pragma once

#include "app/ui/imgui_include.hpp"

#include <cstdint>

namespace koyuki::app::ui {

// Line icons on a 24 x 24 grid, so no icon font has to be shipped.
enum class Icon : uint8_t {
    Play,
    Pause,
    Replay,
    Stop,
    Previous,
    Next,
    VolumeHigh,
    VolumeLow,
    VolumeMuted,
    Subtitles,
    Settings,
    Playlist,
    Fullscreen,
    ExitFullscreen,
    Repeat,
    RepeatOne,
    Shuffle,
    Close,
    Floating,
    Pin,
    Count,
};

void draw_icon(ImDrawList& list, Icon icon, ImVec2 center, float size, ImU32 color);

// The logo inside a square of `size` pixels.
void draw_logo(ImDrawList& list, ImVec2 top_left, float size);

// The outline of the logo tile: three round corners and a sharper one at the bottom left.
void draw_tile(ImDrawList& list, ImVec2 min, ImVec2 max, float rounding, ImU32 color);

} // namespace koyuki::app::ui
