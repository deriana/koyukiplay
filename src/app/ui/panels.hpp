#pragma once

#include "app/ui/player_ui.hpp"

namespace koyuki::app::ui {

// Contents shared by the small panels and the settings window.

// A line with buttons that move sound or subtitles in time.
void draw_delay_row(const char* label,
                    int64_t delay_ns,
                    Command later,
                    Command earlier,
                    Command set,
                    bool enabled,
                    ActionList& actions);

void draw_sound(const UiView& view, ActionList& actions);

} // namespace koyuki::app::ui
