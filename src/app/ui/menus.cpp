#include "app/time_text.hpp"
#include "app/ui/player_ui.hpp"
#include "app/ui/widgets.hpp"

#include <algorithm>
#include <array>
#include <cstdio>

namespace koyuki::app::ui {

namespace {

void command_item(const UiView& view,
                  ActionList& actions,
                  Command command,
                  bool enabled = true,
                  bool checked = false) {
    if (ImGui::MenuItem(command_info(command).label, view.key(command), checked, enabled)) {
        actions.push_back({command});
    }
}

void draw_delay_items(const UiView& view,
                      ActionList& actions,
                      Command later,
                      Command earlier,
                      Command set,
                      int64_t delay_ns,
                      bool enabled) {
    command_item(view, actions, later, enabled);
    command_item(view, actions, earlier, enabled);
    if (delay_ns != 0) {
        char label[48];
        std::snprintf(label,
                      sizeof(label),
                      "Back to normal (now %+d ms)###reset",
                      static_cast<int>(delay_ns / 1'000'000));
        if (ImGui::MenuItem(label)) {
            actions.push_back({set, 0.0});
        }
    }
}

// The ID comes from `index`, because names of tracks and chapters may repeat.
bool numbered_item(int index, const char* label, const char* shortcut, bool checked) {
    ImGui::PushID(index);
    const bool chosen = ImGui::MenuItem(label, shortcut, checked);
    ImGui::PopID();
    return chosen;
}

template <typename Track>
void track_label(char* out, size_t size, int index, const Track& track) {
    const char* language = track.language.empty() ? "Unknown language" : track.language.c_str();
    if (track.title.empty() || track.language.empty()) {
        const char* name = track.title.empty() ? language : track.title.c_str();
        std::snprintf(out, size, "%d. %s (%s)", index + 1, name, track.codec.c_str());
    } else {
        std::snprintf(out,
                      size,
                      "%d. %s, %s (%s)",
                      index + 1,
                      track.title.c_str(),
                      language,
                      track.codec.c_str());
    }
}

} // namespace

void PlayerUi::draw_menu_bar(const UiView& view, ActionList& actions) {
    if (view.settings.always_show_controls) {
        insets_.top = ImGui::GetFrameHeight();
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const bool open = ImGui::BeginMainMenuBar();
    ImGui::PopStyleVar();
    if (open) {
        draw_menus(view, actions);
        ImGui::EndMainMenuBar();
    }
}

void PlayerUi::draw_context_menu(const UiView& view, ActionList& actions) {
    if (ImGui::BeginPopup("##context")) {
        command_item(view, actions, Command::PlayPause, view.has_media());
        command_item(view,
                     actions,
                     Command::ToggleFullscreen,
                     true,
                     view.fullscreen);
        command_item(view, actions, Command::ToggleFloating, true, view.floating);
        command_item(view, actions, Command::ToggleOnTop, true, view.on_top);
        ImGui::Separator();
        draw_menus(view, actions);
        ImGui::EndPopup();
    }
}

void PlayerUi::draw_menus(const UiView& view, ActionList& actions) {
    const bool media = view.has_media();
    const Settings& settings = view.settings;

    if (ImGui::BeginMenu("Media")) {
        command_item(view, actions, Command::OpenFile);
        const auto& recent = view.history.entries();
        if (ImGui::BeginMenu("Open recent", !recent.empty())) {
            for (size_t i = 0; i < std::min<size_t>(recent.size(), 12); ++i) {
                const TimeText time(recent[i].position_ns);
                if (numbered_item(static_cast<int>(i),
                                  recent[i].name.c_str(),
                                  recent[i].position_ns > 0 ? time.c_str() : nullptr,
                                  false)) {
                    actions.push_back({Command::OpenPath, 0.0, recent[i].path});
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Clear list")) {
                actions.push_back({Command::ClearHistory});
            }
            ImGui::EndMenu();
        }
        ImGui::Separator();
        command_item(view, actions, Command::Quit);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Playback")) {
        command_item(view, actions, Command::PlayPause, media);
        command_item(view, actions, Command::Stop, media);
        command_item(view, actions, Command::Restart, media);
        ImGui::Separator();
        command_item(view,
                     actions,
                     Command::PreviousFile,
                     view.playlist.previous(settings.repeat).has_value());
        command_item(
            view, actions, Command::NextFile, view.playlist.next(settings.repeat).has_value());
        ImGui::Separator();
        command_item(view, actions, Command::SeekBackward, media);
        command_item(view, actions, Command::SeekForward, media);
        command_item(view, actions, Command::SeekBackwardLong, media);
        command_item(view, actions, Command::SeekForwardLong, media);
        const bool picture = media && view.session.media_info().width > 0;
        command_item(view, actions, Command::StepBackward, picture);
        command_item(view, actions, Command::StepForward, picture);
        command_item(view,
                     actions,
                     Command::RepeatSection,
                     media,
                     view.session.repeat_start_ns() != demux::kNoPtsNs);
        const bool chapters = media && !view.session.media_info().chapters.empty();
        if (ImGui::BeginMenu("Chapter", chapters)) {
            draw_chapter_menu(view, actions);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Speed")) {
            draw_speed_menu(view, actions);
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::BeginMenu("Repeat")) {
            constexpr std::array<const char*, 3> kNames = {"Off", "All files", "This file"};
            for (int i = 0; i < static_cast<int>(kNames.size()); ++i) {
                const bool chosen = static_cast<int>(settings.repeat) == i;
                if (ImGui::MenuItem(kNames[static_cast<size_t>(i)], nullptr, chosen)) {
                    actions.push_back({Command::SetRepeat, static_cast<double>(i)});
                }
            }
            ImGui::EndMenu();
        }
        command_item(view, actions, Command::ToggleShuffle, true, settings.shuffle);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Audio")) {
        if (ImGui::BeginMenu("Audio track",
                             media && !view.session.media_info().audio_tracks.empty())) {
            draw_audio_track_menu(view, actions);
            ImGui::EndMenu();
        }
        ImGui::Separator();
        command_item(view, actions, Command::VolumeUp);
        command_item(view, actions, Command::VolumeDown);
        command_item(view, actions, Command::ToggleMute, true, settings.muted);
        ImGui::Separator();
        command_item(view, actions, Command::ToggleNightMode, true, settings.night_mode);
        command_item(view, actions, Command::ToggleVoiceClarity, true, settings.voice_clarity);
        command_item(view, actions, Command::ShowSound);
        ImGui::Separator();
        const bool sound = media && !view.session.media_info().audio_tracks.empty();
        draw_delay_items(view,
                         actions,
                         Command::AudioDelayUp,
                         Command::AudioDelayDown,
                         Command::SetAudioDelay,
                         view.stats.audio_delay_ns,
                         sound);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Video")) {
        command_item(view, actions, Command::ToggleFullscreen, true, view.fullscreen);
        command_item(view, actions, Command::ToggleFloating, true, view.floating);
        command_item(view, actions, Command::ToggleOnTop, true, view.on_top);
        command_item(view,
                     actions,
                     Command::FitWindow,
                     media && !view.fullscreen && !view.floating);
        ImGui::Separator();
        if (ImGui::BeginMenu("Upscaler")) {
            constexpr std::array<const char*, 3> kNames = {
                "Off", "Sharpen (CAS)", "Anime upscaler"};
            for (int i = 0; i < static_cast<int>(kNames.size()); ++i) {
                const bool chosen = static_cast<int>(settings.upscaler) == i;
                if (ImGui::MenuItem(kNames[static_cast<size_t>(i)], nullptr, chosen)) {
                    actions.push_back({Command::SetUpscaler, static_cast<double>(i)});
                }
            }
            ImGui::EndMenu();
        }
        command_item(view, actions, Command::ToggleInterpolation, true, settings.smooth_motion);
        ImGui::Separator();
        if (ImGui::BeginMenu("Aspect ratio")) {
            for (size_t i = 0; i < kAspects.size(); ++i) {
                if (ImGui::MenuItem(
                        i == 0 ? "As in the file" : kAspects[i].name, nullptr, view.aspect == i)) {
                    actions.push_back({Command::SetAspect, static_cast<double>(i)});
                }
            }
            ImGui::EndMenu();
        }
        command_item(view, actions, Command::ZoomIn);
        command_item(view, actions, Command::ZoomOut);
        command_item(view, actions, Command::ZoomReset, view.zoom != 1.0);
        ImGui::Separator();
        command_item(view,
                     actions,
                     Command::TakeScreenshot,
                     media && view.session.media_info().width > 0);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Subtitle")) {
        draw_subtitle_menu(view, actions);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Tools")) {
        command_item(view, actions, Command::ShowSound);
        command_item(view, actions, Command::ShowSettings);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("View")) {
        command_item(view,
                     actions,
                     Command::ToggleAlwaysShowControls,
                     true,
                     settings.always_show_controls);
        command_item(view, actions, Command::TogglePlaylist, true, playlist_visible_);
        command_item(view, actions, Command::ToggleStatistics, true, view.statistics_visible);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Help")) {
        command_item(view, actions, Command::ShowKeys);
        command_item(view, actions, Command::ShowAbout);
        ImGui::EndMenu();
    }
}

void PlayerUi::draw_speed_menu(const UiView& view, ActionList& actions) {
    for (const double speed : {0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0}) {
        char label[24];
        std::snprintf(label, sizeof(label), "%.2fx", speed);
        const char* key = speed == 1.0 ? view.key(Command::SpeedReset) : nullptr;
        if (ImGui::MenuItem(label, key, view.stats.speed == speed)) {
            actions.push_back({Command::SetSpeed, speed});
        }
    }
}

void PlayerUi::draw_audio_track_menu(const UiView& view, ActionList& actions) {
    const auto& tracks = view.session.media_info().audio_tracks;
    for (int i = 0; i < static_cast<int>(tracks.size()); ++i) {
        char label[160];
        track_label(label, sizeof(label), i, tracks[static_cast<size_t>(i)]);
        if (numbered_item(i, label, nullptr, view.stats.active_audio_track == i)) {
            actions.push_back({Command::SetAudioTrack, static_cast<double>(i)});
        }
    }
}

void PlayerUi::draw_subtitle_menu(const UiView& view, ActionList& actions) {
    const bool media = view.has_media();
    const auto& tracks = view.session.engine().subtitle_tracks();
    if (ImGui::MenuItem("Off", nullptr, media && view.stats.active_subtitle_track < 0, media)) {
        actions.push_back({Command::SetSubtitleTrack, -1.0});
    }
    for (int i = 0; media && i < static_cast<int>(tracks.size()); ++i) {
        char label[160];
        track_label(label, sizeof(label), i, tracks[static_cast<size_t>(i)]);
        if (numbered_item(i, label, nullptr, view.stats.active_subtitle_track == i)) {
            actions.push_back({Command::SetSubtitleTrack, static_cast<double>(i)});
        }
    }
    ImGui::Separator();
    command_item(view, actions, Command::OpenSubtitle, media);
    draw_delay_items(view,
                     actions,
                     Command::SubtitleDelayUp,
                     Command::SubtitleDelayDown,
                     Command::SetSubtitleDelay,
                     view.stats.subtitle_delay_ns,
                     media && view.stats.active_subtitle_track >= 0);
}

void PlayerUi::draw_chapter_menu(const UiView& view, ActionList& actions) {
    command_item(view, actions, Command::PreviousChapter);
    command_item(view, actions, Command::NextChapter);
    ImGui::Separator();
    const auto& chapters = view.session.media_info().chapters;
    for (int i = 0; i < static_cast<int>(chapters.size()); ++i) {
        const demux::ChapterInfo& chapter = chapters[static_cast<size_t>(i)];
        char label[160];
        if (chapter.title.empty()) {
            std::snprintf(label, sizeof(label), "Chapter %d", i + 1);
        } else {
            std::snprintf(label, sizeof(label), "%s", chapter.title.c_str());
        }
        const TimeText time(chapter.start_ns - view.start_ns());
        if (numbered_item(i, label, time.c_str(), view.stats.active_chapter == i)) {
            actions.push_back({Command::SeekTo, static_cast<double>(chapter.start_ns)});
        }
    }
}

} // namespace koyuki::app::ui
