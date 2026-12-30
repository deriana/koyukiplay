#include "app/ui/icons.hpp"
#include "app/ui/player_ui.hpp"
#include "app/ui/widgets.hpp"

#include <algorithm>

namespace koyuki::app::ui {

namespace {

// Starts a window in the middle of the video. Returns false when nothing inside it is visible;
// call ImGui::End() either way.
bool begin_panel(const char* title, bool& open, float width, float height) {
    const ImGuiViewport& viewport = *ImGui::GetMainViewport();
    const ImVec2 room(viewport.WorkSize.x - px(24.0f), viewport.WorkSize.y - px(24.0f));
    ImGui::SetNextWindowPos(ImVec2(viewport.WorkPos.x + viewport.WorkSize.x * 0.5f,
                                   viewport.WorkPos.y + viewport.WorkSize.y * 0.5f),
                            ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(
        ImVec2(std::min(px(width), room.x), height > 0.0f ? std::min(px(height), room.y) : 0.0f));
    return ImGui::Begin(title,
                        &open,
                        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav);
}

void draw_keys(const UiView& view) {
    const auto row = [](const char* label, const char* key) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(label);
        ImGui::TableNextColumn();
        ImGui::PushStyleColor(ImGuiCol_Text, color::kAccent);
        ImGui::TextUnformatted(key);
        ImGui::PopStyleColor();
    };
    if (ImGui::BeginTable("##keys", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("command", ImGuiTableColumnFlags_WidthStretch, 1.5f);
        ImGui::TableSetupColumn("key", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        row("Play / pause", "Click");
        row("Fullscreen", "Double click");
        row("Menu", "Right click");
        row("Volume", "Mouse wheel");
        row("Close a menu, leave fullscreen", "Escape");
        for (size_t i = 0; i < kKeyCommandCount; ++i) {
            const auto command = static_cast<Command>(i);
            if (view.key(command)[0] != '\0') {
                row(command_info(command).label, view.key(command));
            }
        }
        ImGui::EndTable();
    }
}

void draw_about() {
    const float width = ImGui::GetContentRegionAvail().x;
    const float logo = px(96.0f);
    const ImVec2 cursor = ImGui::GetCursorScreenPos();
    draw_logo(*ImGui::GetWindowDrawList(), ImVec2(cursor.x + (width - logo) * 0.5f, cursor.y), logo);
    ImGui::Dummy(ImVec2(width, logo + px(6.0f)));
    centered_text("KoyukiPlay " KOYUKI_VERSION, color::kText);
    centered_text("Plays video and audio files on this computer.", color::kDim);
    ImGui::Dummy(px(0.0f, 4.0f));
    ImGui::PushFont(nullptr, kSmallTextSize);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Made with FFmpeg, libass, SDL, Vulkan, Dear ImGui and miniaudio.");
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
}

} // namespace

void PlayerUi::draw_panel(const UiView& view, ActionList& /*actions*/) {
    bool open = true;
    switch (panel_) {
        case Panel::None:
            return;
        case Panel::Keys:
            if (begin_panel("Keyboard shortcuts", open, 520.0f, 520.0f)) {
                draw_keys(view);
            }
            ImGui::End();
            break;
        case Panel::About:
            if (begin_panel("About", open, 400.0f, 0.0f)) {
                draw_about();
            }
            ImGui::End();
            break;
    }
    if (!open) {
        panel_ = Panel::None;
    }
}

} // namespace koyuki::app::ui
