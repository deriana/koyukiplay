#include "app/ui/widgets.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace koyuki::app::ui {

void item_tooltip(const char* label, const char* key) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) || !ImGui::BeginTooltip()) {
        return;
    }
    ImGui::TextUnformatted(label);
    if (key != nullptr && key[0] != '\0') {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", key);
    }
    ImGui::EndTooltip();
}

bool icon_button(const char* id,
                 Icon icon,
                 float size,
                 const char* label,
                 const char* key,
                 bool enabled,
                 IconStyle style) {
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const float side = px(size);
    const ImVec2 max(min.x + side, min.y + side);

    ImGui::BeginDisabled(!enabled);
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(side, side));
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();

    ImDrawList& list = *ImGui::GetWindowDrawList();
    ImU32 icon_color = color::kText;
    if (style == IconStyle::Tile) {
        draw_tile(list,
                  min,
                  max,
                  side * 0.3f,
                  faded(hovered && !held ? color::kAccentHover : color::kAccent));
        icon_color = color::kOnAccent;
    } else {
        if (hovered || held) {
            list.AddRectFilled(min, max, faded(color::kSelected, held ? 0.9f : 0.6f), px(8.0f));
        }
        if (style == IconStyle::Active) {
            icon_color = color::kAccent;
        }
    }
    draw_icon(list,
              icon,
              ImVec2((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f),
              side * (style == IconStyle::Tile ? 0.62f : 0.63f),
              faded(icon_color));
    ImGui::EndDisabled();
    item_tooltip(label, key);
    return pressed;
}

bool accent_button(const char* label) {
    ImGui::PushStyleColor(ImGuiCol_Button, color::kAccent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, color::kAccentHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, color::kAccent);
    ImGui::PushStyleColor(ImGuiCol_Text, color::kOnAccent);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, px(22.0f, 9.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, px(10.0f));
    const bool pressed = ImGui::Button(label);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(4);
    return pressed;
}

namespace {

[[nodiscard]] float text_width(std::string_view text) {
    return text.empty() ? 0.0f : ImGui::CalcTextSize(text.data(), text.data() + text.size()).x;
}

[[nodiscard]] bool is_continuation(char c) noexcept {
    return (static_cast<unsigned char>(c) & 0xC0U) == 0x80U; // Inside a UTF-8 character
}

void draw_shortened(ImDrawList& list, ImVec2 at, ImVec2 max, std::string_view text, size_t keep) {
    constexpr std::string_view kDots = "...";
    constexpr float kTailShare = 0.45f;    // Of the width, for the text after the dots
    constexpr float kMaxTailShare = 0.65f; // When the part to keep needs more
    const auto draw = [&](float x, std::string_view part) {
        ImGui::RenderTextEllipsis(&list,
                                  ImVec2(x, at.y),
                                  max,
                                  max.x,
                                  part.data(),
                                  part.data() + part.size(),
                                  nullptr);
    };
    const float room = max.x - at.x;
    const float dots = text_width(kDots);
    keep = std::min(keep, text.size());
    const size_t keep_end = std::min(text.find_first_of(" _.[(", keep), text.size());
    if (text_width(text) <= room || text_width(text.substr(0, keep_end)) + dots <= room) {
        draw(at.x, text);
        return;
    }

    // Some of what comes before the part to keep, as far as there is room
    size_t tail = keep;
    float tail_width = text_width(text.substr(tail));
    while (tail > 0) {
        size_t before = tail - 1;
        while (before > 0 && is_continuation(text[before])) {
            --before;
        }
        const float wider = tail_width + text_width(text.substr(before, tail - before));
        if (wider > room * kTailShare) {
            break;
        }
        tail = before;
        tail_width = wider;
    }
    tail_width = std::min(tail_width, room * kMaxTailShare);

    const char* head_end = text.data();
    (void)ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(),
                                          std::max(0.0f, room - dots - tail_width),
                                          0.0f,
                                          text.data(),
                                          text.data() + tail,
                                          &head_end);
    std::string_view head(text.data(), static_cast<size_t>(head_end - text.data()));
    while (!head.empty() && head.back() == ' ') {
        head.remove_suffix(1);
    }
    draw(at.x, head);
    const float dots_x = at.x + text_width(head);
    draw(dots_x, kDots);
    draw(dots_x + dots, text.substr(tail));
}

} // namespace

bool list_row(const char* text, float width, const char* detail, RowStyle style) {
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const float height = ImGui::GetTextLineHeight() + px(10.0f);
    const ImVec2 max(min.x + width, min.y + height);
    const bool pressed = ImGui::InvisibleButton("##row", ImVec2(width, height));
    if (!ImGui::IsItemVisible()) {
        return pressed;
    }
    ImDrawList& list = *ImGui::GetWindowDrawList();
    if (style.selected || ImGui::IsItemHovered()) {
        list.AddRectFilled(min, max, faded(color::kSelected, style.selected ? 1.0f : 0.6f), px(6.0f));
    }
    const float text_y = min.y + px(5.0f);
    const float detail_width = detail[0] != '\0' ? ImGui::CalcTextSize(detail).x + px(16.0f) : 0.0f;
    const float text_end = max.x - px(8.0f) - detail_width;
    ImGui::PushStyleColor(ImGuiCol_Text, style.color);
    draw_shortened(
        list, ImVec2(min.x + px(style.left), text_y), ImVec2(text_end, max.y), text, style.keep);
    ImGui::PopStyleColor();
    if (detail_width > 0.0f) {
        list.AddText(ImVec2(text_end + px(16.0f), text_y), faded(color::kDim), detail);
    }
    return pressed;
}

void centered_text(const char* text, ImU32 color, float wrap_width) {
    const float available = ImGui::GetContentRegionAvail().x;
    const ImVec2 size = ImGui::CalcTextSize(text, nullptr, false, wrap_width);
    const float left = ImGui::GetCursorPosX();
    ImGui::SetCursorPosX(left + std::max(0.0f, (available - size.x) * 0.5f));
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    if (wrap_width > 0.0f) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap_width);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
    } else {
        ImGui::TextUnformatted(text);
    }
    ImGui::PopStyleColor();
}

bool toggle_switch(const char* label, bool& value) {
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const float height = px(20.0f);
    const float width = px(36.0f);
    const float gap = px(12.0f);
    const float row = std::max(height, ImGui::GetTextLineHeight()) + px(6.0f);
    const ImVec2 text_size = ImGui::CalcTextSize(label, nullptr, true);

    const bool pressed = ImGui::InvisibleButton(label, ImVec2(width + gap + text_size.x, row));
    if (pressed) {
        value = !value;
    }
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList& list = *ImGui::GetWindowDrawList();
    const float top = min.y + (row - height) * 0.5f;
    const float radius = height * 0.5f;
    const ImU32 track = value ? (hovered ? color::kAccentHover : color::kAccent)
                              : (hovered ? color::kBorder : color::kSelected);
    list.AddRectFilled(
        ImVec2(min.x, top), ImVec2(min.x + width, top + height), faded(track), radius);
    list.AddCircleFilled(ImVec2(value ? min.x + width - radius : min.x + radius, top + radius),
                         radius - px(3.0f),
                         faded(value ? color::kOnAccent : color::kText));
    list.AddText(ImVec2(min.x + width + gap, min.y + (row - text_size.y) * 0.5f),
                 faded(color::kText),
                 label,
                 ImGui::FindRenderedTextEnd(label));
    return pressed;
}

void draw_vertical_gradient(ImDrawList& list, ImVec2 min, ImVec2 max, ImU32 top, ImU32 bottom) {
    list.AddRectFilledMultiColor(min, max, top, top, bottom, bottom);
}

void draw_backdrop(ImDrawList& list, ImVec2 min, ImVec2 max) {
    constexpr int kSegments = 48;
    list.AddRectFilled(min, max, color::kBackground);

    const ImVec2 center((min.x + max.x) * 0.5f, min.y + (max.y - min.y) * 0.4f);
    const float radius = std::max(max.x - min.x, max.y - min.y) * 0.6f;
    list.PushClipRect(min, max, true);
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    list.PrimReserve(kSegments * 3, kSegments + 1);
    const auto first = static_cast<ImDrawIdx>(list._VtxCurrentIdx);
    list.PrimWriteVtx(center, uv, color::kBackgroundGlow);
    for (int i = 0; i < kSegments; ++i) {
        const float angle = static_cast<float>(i) * 2.0f * IM_PI / static_cast<float>(kSegments);
        list.PrimWriteVtx(ImVec2(center.x + std::cos(angle) * radius,
                                 center.y + std::sin(angle) * radius),
                          uv,
                          color::kBackground);
    }
    for (int i = 0; i < kSegments; ++i) {
        list.PrimWriteIdx(first);
        list.PrimWriteIdx(static_cast<ImDrawIdx>(first + 1 + i));
        list.PrimWriteIdx(static_cast<ImDrawIdx>(first + 1 + (i + 1) % kSegments));
    }
    list.PopClipRect();
}

} // namespace koyuki::app::ui
