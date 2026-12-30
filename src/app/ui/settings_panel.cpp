#include "app/file_types.hpp"
#include "app/ui/icons.hpp"
#include "app/ui/panels.hpp"
#include "app/ui/widgets.hpp"

#include <array>

namespace koyuki::app::ui {

namespace {

// A switch with a dimmed explanation below it.
bool explained_switch(const char* label, bool& value, const char* explanation) {
    const bool changed = toggle_switch(label, value);
    ImGui::PushFont(nullptr, kSmallTextSize);
    ImGui::Indent(px(48.0f));
    ImGui::PushTextWrapPos(0.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, color::kDim);
    ImGui::TextUnformatted(explanation);
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
    ImGui::Unindent(px(48.0f));
    ImGui::PopFont();
    ImGui::Dummy(px(0.0f, 2.0f));
    return changed;
}

// Each tab scrolls on its own when the window is small.
bool begin_tab(const char* name) {
    if (!ImGui::BeginTabItem(name)) {
        return false;
    }
    ImGui::BeginChild("##tab", ImVec2(0.0f, 0.0f), 0, ImGuiWindowFlags_NoBackground);
    ImGui::Dummy(px(0.0f, 4.0f));
    return true;
}

void end_tab() {
    ImGui::EndChild();
    ImGui::EndTabItem();
}

void draw_general(Settings& settings, bool& changed, ActionList& actions) {
    changed |= explained_switch("Always show controls",
                                settings.always_show_controls,
                                "The video sits between the bars instead of below them.");
    changed |= explained_switch("Play the next file",
                                settings.play_next_file,
                                "Goes on with the playlist or the next episode in the folder.");
    if (explained_switch("Remember files",
                         settings.remember_files,
                         "Keeps a list of recent files and where each was left, on this computer.")) {
        changed = true;
        if (!settings.remember_files) {
            actions.push_back({Command::ClearHistory});
        }
    }
    ImGui::BeginDisabled(!settings.remember_files);
    changed |= explained_switch("Continue where a file was left",
                                settings.resume_playback,
                                "Press Home to start over.");
    ImGui::EndDisabled();
    if (ImGui::Button("Clear recent files")) {
        actions.push_back({Command::ClearHistory});
    }

    if (can_register_file_types()) {
        ImGui::Dummy(px(0.0f, 4.0f));
        ImGui::Separator();
        ImGui::Dummy(px(0.0f, 4.0f));
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted("List KoyukiPlay under \"Open with\" for video and audio files");
        ImGui::PopTextWrapPos();
        if (ImGui::Button("Add to the list")) {
            actions.push_back({Command::RegisterFileTypes});
        }
        ImGui::SameLine();
        if (ImGui::Button("Remove")) {
            actions.push_back({Command::UnregisterFileTypes});
        }
    }
}

void draw_video(Settings& settings, bool& changed, ActionList& actions) {
    changed |= explained_switch("Hardware decoding",
                                settings.hardware_decoding,
                                "Lets the graphics card do the work. Used from the next file on.");
    changed |= explained_switch("Smooth motion",
                                settings.smooth_motion,
                                "Blends pictures for displays that are faster than the video.");
    changed |= explained_switch("Pictures above the seek bar",
                                settings.seek_preview,
                                "Shows what is there before you jump.");

    constexpr std::array<const char*, 3> kNames = {"Off", "Sharpen (CAS)", "Anime upscaler"};
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Upscaler");
    ImGui::SameLine(px(130.0f));
    ImGui::SetNextItemWidth(px(220.0f));
    if (ImGui::BeginCombo("##upscaler", kNames[static_cast<size_t>(settings.upscaler)])) {
        for (int i = 0; i < static_cast<int>(kNames.size()); ++i) {
            if (ImGui::Selectable(kNames[static_cast<size_t>(i)],
                                  static_cast<int>(settings.upscaler) == i)) {
                settings.upscaler = static_cast<gpu::ShaderMode>(i);
                changed = true;
            }
        }
        ImGui::EndCombo();
    }

    ImGui::Dummy(px(0.0f, 4.0f));
    ImGui::Separator();
    ImGui::Dummy(px(0.0f, 4.0f));
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Screenshots");
    ImGui::SameLine(px(130.0f));
    if (ImGui::Button("Choose folder...")) {
        actions.push_back({Command::PickScreenshotFolder});
    }
    if (!settings.screenshot_folder.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("Reset")) {
            settings.screenshot_folder.clear();
            changed = true;
        }
    }
    ImGui::PushTextWrapPos(0.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, color::kDim);
    ImGui::TextUnformatted(settings.screenshot_folder.empty()
                               ? "Saved in the folder KoyukiPlay among your pictures"
                               : settings.screenshot_folder.c_str());
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
    changed |= toggle_switch("Include subtitles", settings.screenshot_subtitles);
}

} // namespace

void PlayerUi::draw_settings(const UiView& view, ActionList& actions) {
    bool changed = false;
    if (ImGui::BeginTabBar("##tabs")) {
        if (begin_tab("General")) {
            draw_general(view.settings, changed, actions);
            end_tab();
        }
        if (begin_tab("Video")) {
            draw_video(view.settings, changed, actions);
            end_tab();
        }
        if (begin_tab("Audio")) {
            draw_sound(view, actions);
            end_tab();
        }
        if (begin_tab("Subtitles")) {
            changed |= explained_switch(
                "Load subtitles by themselves",
                view.settings.load_subtitles,
                "Files in the same folder with the name of the video, such as Show 01.srt or "
                "Show 01.en.ass.");
            draw_delay_row("Move subtitles",
                           view.stats.subtitle_delay_ns,
                           Command::SubtitleDelayUp,
                           Command::SubtitleDelayDown,
                           Command::SetSubtitleDelay,
                           view.has_media() && view.stats.active_subtitle_track >= 0,
                           actions);
            end_tab();
        }
        if (ImGui::BeginTabItem("Keys")) {
            draw_key_settings(view, actions);
            ImGui::EndTabItem();
        } else {
            key_wanted_.reset();
        }
        ImGui::EndTabBar();
    }
    if (changed) {
        actions.push_back({Command::ApplySettings});
    }
}

void PlayerUi::draw_key_settings(const UiView& view, ActionList& actions) {
    KeyMap& keys = view.settings.keys;
    ImGui::Dummy(px(0.0f, 2.0f));
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled(key_wanted_ ? "Press the new key, or Escape to keep the old one"
                                    : "Click a key to change it");
    const float reset = ImGui::CalcTextSize("Reset all").x + ImGui::GetStyle().FramePadding.x * 2.0f;
    ImGui::SameLine(ImGui::GetContentRegionMax().x - reset);
    if (ImGui::Button("Reset all")) {
        keys.reset();
        key_wanted_.reset();
        actions.push_back({Command::ApplySettings});
    }

    if (!ImGui::BeginTable("##keys",
                           2,
                           ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                           ImVec2(0.0f, 0.0f))) {
        return;
    }
    ImGui::TableSetupColumn("command", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("key", ImGuiTableColumnFlags_WidthFixed, px(220.0f));
    for (size_t i = 0; i < kKeyCommandCount; ++i) {
        const auto command = static_cast<Command>(i);
        const bool waiting = key_wanted_ == command;
        const std::string& key = keys.text(command);
        ImGui::PushID(static_cast<int>(i));
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(command_info(command).label);
        ImGui::TableNextColumn();
        const float side = ImGui::GetFrameHeight();
        ImGui::PushStyleColor(ImGuiCol_Text, waiting ? color::kWarning : color::kAccent);
        if (ImGui::Button(waiting ? "..." : (key.empty() ? "none" : key.c_str()),
                          ImVec2(px(170.0f), 0.0f))) {
            key_wanted_ = waiting ? std::nullopt : std::optional(command);
        }
        ImGui::PopStyleColor();
        if (!key.empty()) {
            ImGui::SameLine();
            if (icon_button("##clear", Icon::Close, side / px(1.0f), "No key", "")) {
                keys.set(command, {});
                actions.push_back({Command::ApplySettings});
            }
        }
        ImGui::PopID();
    }
    ImGui::EndTable();
}

} // namespace koyuki::app::ui
