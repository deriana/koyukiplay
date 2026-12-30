#include "app/ui/panels.hpp"

#include "app/ui/icons.hpp"
#include "app/ui/player_ui.hpp"
#include "app/ui/widgets.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <tuple>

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

} // namespace

void draw_delay_row(const char* label,
                    int64_t delay_ns,
                    Command later,
                    Command earlier,
                    Command set,
                    bool enabled,
                    ActionList& actions) {
    ImGui::PushID(label);
    ImGui::BeginDisabled(!enabled);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(px(130.0f));
    const float side = ImGui::GetFrameHeight();
    ImGui::PushItemFlag(ImGuiItemFlags_ButtonRepeat, true);
    if (ImGui::Button("-", ImVec2(side, side))) {
        actions.push_back({earlier});
    }
    item_tooltip("50 ms earlier");
    ImGui::SameLine();
    const float text_x = ImGui::GetCursorPosX();
    ImGui::Text("%+d ms", static_cast<int>(delay_ns / 1'000'000));
    ImGui::SameLine(text_x + px(84.0f) - ImGui::GetStyle().WindowPadding.x);
    ImGui::SetCursorPosX(text_x + px(84.0f));
    if (ImGui::Button("+", ImVec2(side, side))) {
        actions.push_back({later});
    }
    ImGui::PopItemFlag();
    item_tooltip("50 ms later");
    if (delay_ns != 0) {
        ImGui::SameLine();
        if (ImGui::Button("Reset")) {
            actions.push_back({set, 0.0});
        }
    }
    ImGui::EndDisabled();
    ImGui::PopID();
}

namespace {

using Gains = decltype(Settings::equalizer_gains_db);

struct Preset {
    const char* name;
    Gains gains_db;
};

constexpr std::array<Preset, 6> kPresets = {{
    {"Flat", {}},
    {"More bass", {6, 5, 4, 2, 0, 0, 0, 0, 0, 0}},
    {"Less bass", {-8, -6, -4, -2, 0, 0, 0, 0, 0, 0}},
    {"More treble", {0, 0, 0, 0, 0, 0, 2, 4, 5, 6}},
    {"Speech", {-6, -4, -2, 0, 2, 3, 4, 3, 0, -2}},
    {"Small speakers", {-10, -4, 3, 4, 2, 0, 0, 1, 2, 2}},
}};

void draw_equalizer(Settings& settings, bool& changed) {
    changed |= toggle_switch("Equalizer", settings.equalizer);
    ImGui::SameLine();
    const auto preset = std::find_if(kPresets.begin(), kPresets.end(), [&](const Preset& p) {
        return p.gains_db == settings.equalizer_gains_db;
    });
    const float combo = px(170.0f);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - combo);
    ImGui::SetNextItemWidth(combo);
    if (ImGui::BeginCombo("##preset", preset == kPresets.end() ? "My own" : preset->name)) {
        for (const Preset& p : kPresets) {
            if (ImGui::Selectable(p.name, &p == &*preset)) {
                settings.equalizer_gains_db = p.gains_db;
                settings.equalizer = true;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }

    constexpr std::array<const char*, std::tuple_size_v<Gains>> kNames = {
        "31", "62", "125", "250", "500", "1k", "2k", "4k", "8k", "16k"};
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const auto count = static_cast<float>(kNames.size());
    const float width = (ImGui::GetContentRegionAvail().x - spacing * (count - 1.0f)) / count;
    ImGui::PushFont(nullptr, kSmallTextSize - 2.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha,
                        ImGui::GetStyle().Alpha * (settings.equalizer ? 1.0f : 0.5f));
    for (size_t i = 0; i < kNames.size(); ++i) {
        if (i > 0) {
            ImGui::SameLine();
        }
        ImGui::BeginGroup();
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::VSliderFloat("##gain",
                                ImVec2(width, px(130.0f)),
                                &settings.equalizer_gains_db[i],
                                -12.0f,
                                12.0f,
                                "%+.0f",
                                ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput)) {
            // Whole decibels, which the number shows
            settings.equalizer_gains_db[i] = std::round(settings.equalizer_gains_db[i]);
            settings.equalizer = true;
            changed = true;
        }
        const float text = ImGui::CalcTextSize(kNames[i]).x;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (width - text) * 0.5f);
        ImGui::TextDisabled("%s", kNames[i]);
        ImGui::PopID();
        ImGui::EndGroup();
    }
    ImGui::PopStyleVar();
    ImGui::PopFont();
}

} // namespace

void draw_sound(const UiView& view, ActionList& actions) {
    bool changed = toggle_switch("Night mode", view.settings.night_mode);
    item_tooltip("Quiet parts louder, loud parts quieter", view.key(Command::ToggleNightMode));
    changed |= toggle_switch("Clearer voices", view.settings.voice_clarity);
    item_tooltip("Lifts speech above music and effects", view.key(Command::ToggleVoiceClarity));
    ImGui::Separator();
    draw_equalizer(view.settings, changed);
    ImGui::Separator();
    draw_delay_row("Move sound",
                   view.stats.audio_delay_ns,
                   Command::AudioDelayUp,
                   Command::AudioDelayDown,
                   Command::SetAudioDelay,
                   view.has_media() && !view.session.media_info().audio_tracks.empty(),
                   actions);
    if (changed) {
        actions.push_back({Command::ApplySettings});
    }
}

namespace {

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

void PlayerUi::draw_panel(const UiView& view, ActionList& actions) {
    bool open = true;
    switch (panel_) {
        case Panel::None:
            key_wanted_.reset();
            return;
        case Panel::Settings:
            if (begin_panel("Settings", open, 640.0f, 500.0f)) {
                draw_settings(view, actions);
            }
            ImGui::End();
            break;
        case Panel::Sound:
            if (begin_panel("Sound", open, 520.0f, 0.0f)) {
                draw_sound(view, actions);
            }
            ImGui::End();
            break;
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
    if (panel_ != Panel::Settings) {
        key_wanted_.reset();
    }
}

} // namespace koyuki::app::ui
