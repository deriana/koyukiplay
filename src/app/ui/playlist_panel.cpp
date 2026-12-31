#include "app/media_files.hpp"
#include "app/ui/icons.hpp"
#include "app/ui/player_ui.hpp"
#include "app/ui/widgets.hpp"

#include <algorithm>
#include <cstdio>
#include <string_view>

namespace koyuki::app::ui {

namespace {

constexpr float kWidth = 330.0f;
constexpr float kTop = 34.0f;     // Below the menu bar
constexpr float kBottom = 104.0f; // Above the control bar

} // namespace

// Sits beside the video instead of on top of it, so both can be seen.
void PlayerUi::draw_playlist(const UiView& view, ActionList& actions) {
    if (!playlist_visible_) {
        playlist_scrolled_to_ = SIZE_MAX;
        return;
    }
    const ImGuiViewport& viewport = *ImGui::GetMainViewport();
    const float width = std::min(px(kWidth), viewport.Size.x * 0.45f);
    const ImVec2 min(viewport.Pos.x + viewport.Size.x - width, viewport.Pos.y);
    const ImVec2 max(viewport.Pos.x + viewport.Size.x, viewport.Pos.y + viewport.Size.y);
    insets_.right = width;
    ImGui::GetBackgroundDrawList()->AddRectFilled(min, max, color::kShade);

    ImGui::SetNextWindowPos(ImVec2(min.x, min.y + px(kTop)));
    ImGui::SetNextWindowSize(ImVec2(width, viewport.Size.y - px(kTop) - px(kBottom)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, px(10.0f, 6.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, px(4.0f, 2.0f));
    ImGui::Begin("##playlist",
                 nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);

    constexpr float kButton = 32.0f;
    const auto& items = view.playlist.items();
    const ImVec2 header = ImGui::GetCursorScreenPos();
    const float right = header.x + ImGui::GetContentRegionAvail().x;
    ImGui::SetCursorScreenPos(
        ImVec2(header.x + px(4.0f),
               header.y + (px(kButton) - ImGui::GetTextLineHeight()) * 0.5f));
    ImGui::TextUnformatted("Playlist");
    ImGui::SameLine();
    ImGui::TextDisabled("%d", static_cast<int>(items.size()));

    const RepeatMode repeat = view.settings.repeat;
    ImGui::SetCursorScreenPos(ImVec2(right - 3.0f * px(kButton) - 2.0f * px(4.0f), header.y));
    if (icon_button("##shuffle",
                    Icon::Shuffle,
                    kButton,
                    view.settings.shuffle ? "Shuffle: on" : "Shuffle: off",
                    view.key(Command::ToggleShuffle),
                    true,
                    view.settings.shuffle ? IconStyle::Active : IconStyle::Plain)) {
        actions.push_back({Command::ToggleShuffle});
    }
    ImGui::SameLine();
    if (icon_button("##repeat",
                    repeat == RepeatMode::One ? Icon::RepeatOne : Icon::Repeat,
                    kButton,
                    repeat == RepeatMode::Off   ? "Repeat: off"
                    : repeat == RepeatMode::All ? "Repeat: all files"
                                                : "Repeat: this file",
                    view.key(Command::ToggleRepeat),
                    true,
                    repeat == RepeatMode::Off ? IconStyle::Plain : IconStyle::Active)) {
        actions.push_back({Command::ToggleRepeat});
    }
    ImGui::SameLine();
    if (icon_button("##close",
                    Icon::Close,
                    kButton,
                    "Hide playlist",
                    view.key(Command::TogglePlaylist))) {
        actions.push_back({Command::TogglePlaylist});
    }

    const float footer = ImGui::GetFrameHeight() + px(8.0f);
    ImGui::BeginChild("##items", ImVec2(0.0f, -footer), 0, ImGuiWindowFlags_NoBackground);
    if (items.empty()) {
        ImGui::Dummy(px(0.0f, 12.0f));
        centered_text("Nothing here yet", color::kDim);
    }
    const float row_width = ImGui::GetContentRegionAvail().x;
    const float row_height = ImGui::GetTextLineHeight() + px(10.0f);
    const std::optional<size_t> current = view.playlist.current();
    if (current && playlist_scrolled_to_ != *current) {
        const float row_top =
            static_cast<float>(*current) * (row_height + ImGui::GetStyle().ItemSpacing.y);
        ImGui::SetScrollFromPosY(ImGui::GetCursorStartPos().y + row_top - ImGui::GetScrollY(), 0.4f);
        playlist_scrolled_to_ = *current;
    }
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(items.size()));
    while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const auto index = static_cast<size_t>(i);
            const Playlist::Item& item = items[index];
            const bool playing = current == index;
            ImGui::PushID(i);
            const ImVec2 row = ImGui::GetCursorScreenPos();
            const bool under_mouse =
                ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                ImGui::IsMouseHoveringRect(row, ImVec2(row.x + row_width, row.y + row_height));
            const float remove_width = under_mouse ? row_height : 0.0f;
            RowStyle style{};
            style.color = item.failed ? color::kWarning : playing ? color::kAccent : color::kText;
            style.left = 26.0f;
            style.selected = playing;
            style.keep = distinct_part(
                item.name,
                index > 0 ? std::string_view(items[index - 1].name) : std::string_view(),
                index + 1 < items.size() ? std::string_view(items[index + 1].name)
                                         : std::string_view());
            const bool chosen =
                list_row(item.name.c_str(), row_width - remove_width, item.failed ? "!" : "", style);
            item_tooltip(item.failed ? "This file cannot be played" : item.name.c_str());
            if (playing) {
                draw_icon(*ImGui::GetWindowDrawList(),
                          Icon::Play,
                          ImVec2(row.x + px(14.0f), row.y + row_height * 0.5f),
                          px(15.0f),
                          color::kAccent);
            }
            if (chosen) {
                actions.push_back({Command::PlayItem, static_cast<double>(i)});
            }
            if (under_mouse) {
                ImGui::SameLine(0.0f, 0.0f);
                if (icon_button("##remove",
                                Icon::Close,
                                row_height / px(1.0f),
                                "Remove from the playlist",
                                "")) {
                    actions.push_back({Command::RemoveItem, static_cast<double>(i)});
                }
            }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    ImGui::Dummy(px(0.0f, 2.0f));
    if (ImGui::Button("Add files...", ImVec2(-1.0f, 0.0f))) {
        actions.push_back({Command::AddFiles});
    }
    ImGui::End();
    ImGui::PopStyleVar(3);
}

} // namespace koyuki::app::ui
