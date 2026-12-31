#pragma once

#include "app/ui/icons.hpp"
#include "app/ui/theme.hpp"

namespace koyuki::app::ui {

enum class IconStyle : uint8_t {
    Plain,
    Active, // A toggle that is on
    Tile,   // The main button, shaped like the logo
};

// A square button of px(size). The tooltip shows `label` and, if it has one, the key.
bool icon_button(const char* id,
                 Icon icon,
                 float size,
                 const char* label,
                 const char* key,
                 bool enabled = true,
                 IconStyle style = IconStyle::Plain);

// The one button per screen that matters most.
bool accent_button(const char* label);

// Shows `label` and, dimmed, `key` for the last item.
void item_tooltip(const char* label, const char* key = "");

struct RowStyle {
    ImU32 color{color::kText};
    float left{8.0f}; // Space before the text, in design pixels
    bool selected{false};
    size_t keep{0}; // Where the part of the text starts that has to stay readable
};

// A clickable line of a list. Text that is too long gets dots, at the end or before the part to
// keep; `detail` sits at the right end.
bool list_row(const char* text, float width, const char* detail = "", RowStyle style = {});

void centered_text(const char* text, ImU32 color, float wrap_width = 0.0f);

// Like ImGui::Checkbox, drawn as a switch. Returns true when it has been changed.
bool toggle_switch(const char* label, bool& value);

void draw_vertical_gradient(ImDrawList& list, ImVec2 min, ImVec2 max, ImU32 top, ImU32 bottom);
// The background of the start screen: lighter towards a point above the middle.
void draw_backdrop(ImDrawList& list, ImVec2 min, ImVec2 max);

} // namespace koyuki::app::ui
