#include "app/time_text.hpp"
#include "app/ui/icons.hpp"
#include "app/ui/player_ui.hpp"
#include "app/ui/widgets.hpp"

#include <algorithm>
#include <cstdio>

namespace koyuki::app::ui {

namespace {

constexpr float kMargin = 18.0f;
constexpr float kButton = 38.0f;
constexpr float kPlayButton = 46.0f;
constexpr float kGap = 6.0f;

} // namespace

void PlayerUi::draw_control_bar(const UiView& view, ActionList& actions) {
    const ImGuiViewport& viewport = *ImGui::GetMainViewport();
    const float height = px(kControlBarHeight);
    const ImVec2 min(viewport.Pos.x, viewport.Pos.y + viewport.Size.y - height);
    const ImVec2 max(viewport.Pos.x + viewport.Size.x, viewport.Pos.y + viewport.Size.y);

    ImDrawList& behind = *ImGui::GetBackgroundDrawList();
    if (view.settings.always_show_controls && !view.floating) {
        insets_.bottom = height;
        behind.AddRectFilled(min, max, faded(color::kShade));
    } else {
        // Two steps, so that it starts softly instead of with a visible edge.
        const float fade = px(56.0f);
        const ImU32 clear = color::kShade & ~IM_COL32_A_MASK;
        const ImU32 middle = faded(color::kShade, 0.62f);
        draw_vertical_gradient(
            behind, ImVec2(min.x, min.y - fade), ImVec2(max.x, min.y + px(20.0f)), clear, middle);
        draw_vertical_gradient(
            behind, ImVec2(min.x, min.y + px(20.0f)), max, middle, faded(color::kShade, 0.94f));
    }

    ImGui::SetNextWindowPos(min);
    ImGui::SetNextWindowSize(ImVec2(viewport.Size.x, height));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, px(kMargin, 8.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, px(kGap, 4.0f));
    ImGui::Begin("##controls",
                 nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    draw_seek_bar(view, actions, width);

    const Playlist& playlist = view.playlist;
    const RepeatMode repeat = view.settings.repeat;
    const float row = origin.y + px(32.0f);
    const float small_offset = px((kPlayButton - kButton) * 0.5f);
    ImGui::SetCursorScreenPos(ImVec2(origin.x, row));

    Icon main_icon = Icon::Play;
    const char* main_label = "Play";
    if (view.state == PlayerState::Playing) {
        main_icon = Icon::Pause;
        main_label = "Pause";
    } else if (view.state == PlayerState::Ended) {
        main_icon = Icon::Replay;
        main_label = "Play again";
    }
    if (icon_button("##play",
                    main_icon,
                    kPlayButton,
                    main_label,
                    view.key(Command::PlayPause),
                    true,
                    IconStyle::Tile)) {
        // Without anything to play, the button leads to picking a file.
        const bool nothing = view.state == PlayerState::Empty && view.session.path().empty();
        actions.push_back({nothing ? Command::OpenFile : Command::PlayPause});
    }

    const auto next_small = [&](float gap = kGap) {
        ImGui::SameLine(0.0f, px(gap));
        ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, row + small_offset));
    };
    next_small(12.0f);
    if (icon_button("##previous",
                    Icon::Previous,
                    kButton,
                    "Previous file",
                    view.key(Command::PreviousFile),
                    playlist.previous(repeat).has_value())) {
        actions.push_back({Command::PreviousFile});
    }
    next_small();
    if (icon_button("##stop", Icon::Stop, kButton, "Stop", view.key(Command::Stop), view.has_media())) {
        actions.push_back({Command::Stop});
    }
    next_small();
    if (icon_button("##next",
                    Icon::Next,
                    kButton,
                    "Next file",
                    view.key(Command::NextFile),
                    playlist.next(repeat).has_value())) {
        actions.push_back({Command::NextFile});
    }
    next_small(12.0f);
    draw_volume(view, actions, viewport.Size.x > px(700.0f) ? 110.0f : 0.0f);

    // Right side, laid out from the edge.
    float right = origin.x + width;
    const auto place = [&](float button_width) {
        right -= button_width;
        ImGui::SetCursorScreenPos(ImVec2(right, row + small_offset));
        right -= px(kGap);
    };
    place(px(kButton));
    if (icon_button("##fullscreen",
                    view.fullscreen ? Icon::ExitFullscreen : Icon::Fullscreen,
                    kButton,
                    view.fullscreen ? "Leave fullscreen" : "Fullscreen",
                    view.key(Command::ToggleFullscreen))) {
        actions.push_back({Command::ToggleFullscreen});
    }
    if (!view.floating && viewport.Size.x > px(540.0f)) {
        place(px(kButton));
        if (icon_button("##floating",
                        Icon::Floating,
                        kButton,
                        "Floating window",
                        view.key(Command::ToggleFloating))) {
            actions.push_back({Command::ToggleFloating});
        }
    }

    const auto& tracks = view.session.engine().subtitle_tracks();
    const bool subtitles_on = view.has_media() && view.stats.active_subtitle_track >= 0;
    place(px(kButton));
    if (icon_button("##subtitles",
                    Icon::Subtitles,
                    kButton,
                    subtitles_on || tracks.empty() ? "Subtitles" : "Subtitles (off)",
                    view.key(Command::NextSubtitleTrack),
                    view.has_media(),
                    subtitles_on ? IconStyle::Active : IconStyle::Plain)) {
        ImGui::OpenPopup("##subtitle_popup");
    }
    if (ImGui::BeginPopup("##subtitle_popup")) {
        draw_subtitle_menu(view, actions);
        ImGui::EndPopup();
    }

    // Panels do not fit in the floating window; the menus still lead to them.
    if (!view.floating) {
        place(px(kButton));
    }
    if (!view.floating &&
        icon_button("##playlist",
                    Icon::Playlist,
                    kButton,
                    "Playlist",
                    view.key(Command::TogglePlaylist),
                    true,
                    playlist_visible_ ? IconStyle::Active : IconStyle::Plain)) {
        actions.push_back({Command::TogglePlaylist});
    }

    if (!view.floating) {
        place(px(kButton));
    }
    if (!view.floating &&
        icon_button("##settings",
                    Icon::Settings,
                    kButton,
                    "Settings",
                    view.key(Command::ShowSettings),
                    true,
                    panel_ == Panel::Settings ? IconStyle::Active : IconStyle::Plain)) {
        actions.push_back({Command::ShowSettings});
    }

    char speed[16];
    std::snprintf(speed, sizeof(speed), "%.2fx", view.stats.speed);
    const float speed_width = ImGui::CalcTextSize("0.00x").x + px(16.0f);
    if (viewport.Size.x > px(view.floating ? 560.0f : 600.0f)) {
        place(speed_width);
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32_BLACK_TRANS);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGui::GetStyleColorVec4(ImGuiCol_Button));
        ImGui::PushStyleColor(ImGuiCol_Text,
                              view.stats.speed == 1.0 ? color::kText : color::kAccent);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
        ImGui::PushID("speed");
        if (ImGui::Button(speed, ImVec2(speed_width, px(kButton)))) {
            ImGui::OpenPopup("##speed_popup");
        }
        item_tooltip("Playback speed");
        if (ImGui::BeginPopup("##speed_popup")) {
            draw_speed_menu(view, actions);
            ImGui::EndPopup();
        }
        ImGui::PopID();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(3);
    }

    ImGui::End();
    ImGui::PopStyleVar(3);
}

void PlayerUi::draw_floating_bar(const UiView& view, ActionList& actions) {
    constexpr float kSize = 32.0f;
    const ImGuiViewport& viewport = *ImGui::GetMainViewport();
    const float height = px(kSize + 12.0f);
    const ImVec2 min = viewport.Pos;
    draw_vertical_gradient(*ImGui::GetBackgroundDrawList(),
                           min,
                           ImVec2(min.x + viewport.Size.x, min.y + height + px(20.0f)),
                           faded(color::kShade, 0.9f),
                           color::kShade & ~IM_COL32_A_MASK);

    // As wide as the buttons, so that the rest still moves the window.
    const float width = px(3.0f * kSize + 2.0f * kGap + 16.0f);
    ImGui::SetNextWindowPos(ImVec2(min.x + viewport.Size.x - width, min.y));
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, px(8.0f, 6.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
    ImGui::Begin("##floating_bar",
                 nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    if (icon_button("##pin",
                    Icon::Pin,
                    kSize,
                    view.on_top ? "Unpin" : "Pin on top of other windows",
                    view.key(Command::ToggleOnTop),
                    true,
                    view.on_top ? IconStyle::Active : IconStyle::Plain)) {
        actions.push_back({Command::ToggleOnTop});
    }
    ImGui::SameLine(0.0f, px(kGap));
    if (icon_button("##normal",
                    Icon::ExitFullscreen,
                    kSize,
                    "Back to the normal window",
                    view.key(Command::ToggleFloating))) {
        actions.push_back({Command::ToggleFloating});
    }
    ImGui::SameLine(0.0f, px(kGap));
    if (icon_button("##close", Icon::Close, kSize, "Quit", view.key(Command::Quit))) {
        actions.push_back({Command::Quit});
    }
    ImGui::End();
    ImGui::PopStyleVar(3);
}

void PlayerUi::draw_seek_bar(const UiView& view, ActionList& actions, float width) {
    const demux::MediaInfo& media = view.session.media_info();
    const bool usable = view.has_media() && media.duration_ns > 0;
    const int64_t duration = usable ? media.duration_ns : 0;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float row_height = px(24.0f);
    const float text_y = origin.y + (row_height - ImGui::GetTextLineHeight()) * 0.5f;

    ImDrawList& list = *ImGui::GetWindowDrawList();
    const TimeText total(duration);
    // The longest text decides the width, so the bar does not move while the time runs.
    const float time_width =
        std::max(ImGui::CalcTextSize("-00:00").x, ImGui::CalcTextSize(total.c_str()).x + px(8.0f));
    const float bar_x = origin.x + time_width + px(8.0f);
    const float bar_width = std::max(px(40.0f), width - 2.0f * (time_width + px(8.0f)));

    ImGui::SetCursorScreenPos(ImVec2(bar_x, origin.y));
    ImGui::BeginDisabled(!usable);
    ImGui::InvisibleButton("##seek", ImVec2(bar_width, row_height));
    const bool active = ImGui::IsItemActive();
    const bool hovered = ImGui::IsItemHovered() || active;
    const float mouse = std::clamp((ImGui::GetIO().MousePos.x - bar_x) / bar_width, 0.0f, 1.0f);
    const auto time_at = [duration](float position) {
        return static_cast<int64_t>(static_cast<double>(position) * static_cast<double>(duration));
    };
    if (active) {
        actions.push_back(
            {Command::Scrub, static_cast<double>(view.start_ns() + time_at(mouse))});
    } else if (scrubbing_) {
        actions.push_back({Command::EndScrub});
    }

    int64_t elapsed = view.elapsed_ns();
    float progress = 0.0f;
    if (usable) {
        if (active) {
            elapsed = time_at(mouse);
        }
        elapsed = view.state == PlayerState::Ended && !active ? duration
                                                              : std::min(elapsed, duration);
        progress = static_cast<float>(static_cast<double>(elapsed) / static_cast<double>(duration));
    }
    scrubbing_ = active;

    const float thickness = px(hovered ? 8.0f : 6.0f);
    const float top = origin.y + (row_height - thickness) * 0.5f;
    const float bottom = top + thickness;
    const float rounding = thickness * 0.5f;
    const float knob_x = bar_x + bar_width * progress;
    list.AddRectFilled(ImVec2(bar_x, top),
                       ImVec2(bar_x + bar_width, bottom),
                       faded(IM_COL32_WHITE, 0.25f),
                       rounding);
    if (progress > 0.0f) {
        list.AddRectFilled(ImVec2(bar_x, top),
                           ImVec2(std::max(knob_x, bar_x + thickness), bottom),
                           faded(color::kAccent),
                           rounding);
    }
    if (usable) {
        for (const demux::ChapterInfo& chapter : media.chapters) {
            const double at = static_cast<double>(chapter.start_ns - view.start_ns()) /
                              static_cast<double>(duration);
            if (at > 0.002 && at < 0.998) {
                const float x = bar_x + bar_width * static_cast<float>(at);
                list.AddRectFilled(ImVec2(x - px(1.5f), top), ImVec2(x + px(1.5f), bottom),
                                   faded(color::kShade));
            }
        }
        // The section that is being repeated
        const auto x_of = [&](int64_t time_ns) {
            const double at = static_cast<double>(time_ns - view.start_ns()) /
                              static_cast<double>(duration);
            return bar_x + bar_width * static_cast<float>(std::clamp(at, 0.0, 1.0));
        };
        const int64_t repeat_start = view.session.repeat_start_ns();
        const int64_t repeat_end = view.session.repeat_end_ns();
        const auto mark = [&](int64_t time_ns) {
            const float x = x_of(time_ns);
            list.AddRectFilled(ImVec2(x - px(1.5f), top - px(5.0f)),
                               ImVec2(x + px(1.5f), bottom + px(5.0f)),
                               faded(color::kWarning),
                               px(1.5f));
        };
        if (repeat_end != demux::kNoPtsNs) {
            list.AddRectFilled(ImVec2(x_of(repeat_start), top - px(4.0f)),
                               ImVec2(x_of(repeat_end), top - px(2.0f)),
                               faded(color::kWarning));
            mark(repeat_end);
        }
        if (repeat_start != demux::kNoPtsNs) {
            mark(repeat_start);
        }
        list.AddCircleFilled(ImVec2(knob_x, origin.y + row_height * 0.5f),
                             px(hovered ? 9.0f : 8.0f),
                             faded(IM_COL32_WHITE));
    }
    ImGui::EndDisabled();

    if (usable && hovered) {
        const int64_t time = time_at(mouse);
        const char* chapter_title = nullptr;
        for (const demux::ChapterInfo& chapter : media.chapters) {
            if (chapter.start_ns - view.start_ns() <= time) {
                chapter_title = chapter.title.c_str();
            }
        }
        const bool preview = view.settings.seek_preview && media.width > 0;
        if (preview && mouse != preview_at_) {
            preview_at_ = mouse;
            actions.push_back({Command::ShowPreview, static_cast<double>(time)});
        }
        const TimeText text(time);
        // Kept clear of the edges of the window
        const float half = preview ? px(Thumbnail::kMaxWidth * 0.5f + 16.0f) : px(60.0f);
        const float window = ImGui::GetMainViewport()->Size.x;
        const float tooltip_x =
            window > 2.0f * half ? std::clamp(bar_x + bar_width * mouse, half, window - half)
                                 : window * 0.5f;
        ImGui::SetNextWindowPos(
            ImVec2(tooltip_x, origin.y - px(6.0f)), ImGuiCond_Always, ImVec2(0.5f, 1.0f));
        if (ImGui::BeginTooltip()) {
            if (preview && thumbnail_ && thumbnail_size_.x > 0.0f) {
                // Half a pixel in, so that nothing beside the picture is mixed in
                const ImVec2 last((thumbnail_size_.x - 0.5f) / Thumbnail::kMaxWidth,
                                  (thumbnail_size_.y - 0.5f) / Thumbnail::kMaxHeight);
                ImGui::Image(thumbnail_->GetTexRef(),
                             px(thumbnail_size_.x, thumbnail_size_.y),
                             ImVec2(0.5f / Thumbnail::kMaxWidth, 0.5f / Thumbnail::kMaxHeight),
                             last);
            }
            ImGui::TextUnformatted(text.c_str());
            if (chapter_title != nullptr && chapter_title[0] != '\0') {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", chapter_title);
            }
            ImGui::EndTooltip();
        }
    }

    const TimeText now(elapsed);
    list.AddText(ImVec2(origin.x, text_y), faded(color::kText), now.c_str());

    // The right end shows the length, or after a click the time that is left.
    ImGui::SetCursorScreenPos(ImVec2(origin.x + width - time_width, origin.y));
    if (ImGui::InvisibleButton("##total", ImVec2(time_width, row_height))) {
        actions.push_back({Command::ToggleRemainingTime});
    }
    const bool remaining = view.settings.show_remaining_time && usable;
    item_tooltip(remaining ? "Time left" : "Length");
    char right_text[48];
    std::snprintf(right_text,
                  sizeof(right_text),
                  "%s%s",
                  remaining ? "-" : "",
                  TimeText(remaining ? duration - elapsed : duration).c_str());
    list.AddText(
        ImVec2(origin.x + width - ImGui::CalcTextSize(right_text).x, text_y),
        faded(color::kDim),
        right_text);
}

void PlayerUi::draw_volume(const UiView& view, ActionList& actions, float slider_width) {
    const double volume = view.settings.volume;
    const bool muted = view.settings.muted || volume <= 0.0;
    if (icon_button("##mute",
                    muted           ? Icon::VolumeMuted
                    : volume < 0.5 ? Icon::VolumeLow
                                   : Icon::VolumeHigh,
                    kButton,
                    view.settings.muted ? "Unmute" : "Mute",
                    view.key(Command::ToggleMute))) {
        actions.push_back({Command::ToggleMute});
    }
    if (slider_width <= 0.0f) {
        return;
    }
    const ImVec2 origin(ImGui::GetItemRectMax().x + px(4.0f), ImGui::GetItemRectMin().y);
    ImGui::SetCursorScreenPos(origin);
    const float width = px(slider_width);
    const float height = px(kButton);
    ImGui::InvisibleButton("##volume", ImVec2(width, height));
    const bool active = ImGui::IsItemActive();
    const bool hovered = ImGui::IsItemHovered() || active;
    if (active) {
        const float at = std::clamp((ImGui::GetIO().MousePos.x - origin.x) / width, 0.0f, 1.0f);
        // Whole percent
        const auto percent =
            static_cast<int>(static_cast<double>(at) * PlaybackEngine::kMaxVolume * 100.0 + 0.5);
        actions.push_back({Command::SetVolume, percent / 100.0});
    }
    if (hovered && ImGui::GetIO().MouseWheel != 0.0f) {
        actions.push_back(
            {Command::ChangeVolume, static_cast<double>(ImGui::GetIO().MouseWheel) * 0.05});
    }

    ImDrawList& list = *ImGui::GetWindowDrawList();
    const float middle = origin.y + height * 0.5f;
    const float half = px(2.5f);
    const float filled =
        width * static_cast<float>(std::clamp(volume / PlaybackEngine::kMaxVolume, 0.0, 1.0));
    const float normal = width * static_cast<float>(1.0 / PlaybackEngine::kMaxVolume);
    const ImU32 fill = muted ? color::kDim : color::kAccent;
    list.AddRectFilled(ImVec2(origin.x, middle - half),
                       ImVec2(origin.x + width, middle + half),
                       faded(IM_COL32_WHITE, 0.25f),
                       half);
    list.AddRectFilled(ImVec2(origin.x, middle - half),
                       ImVec2(origin.x + filled, middle + half),
                       faded(fill),
                       half);
    // Beyond this mark the sound is louder than in the file.
    list.AddRectFilled(ImVec2(origin.x + normal - px(1.0f), middle - px(5.0f)),
                       ImVec2(origin.x + normal + px(1.0f), middle + px(5.0f)),
                       faded(IM_COL32_WHITE, 0.4f));
    list.AddCircleFilled(
        ImVec2(origin.x + filled, middle), px(hovered ? 7.0f : 6.0f), faded(IM_COL32_WHITE));

    char text[8];
    std::snprintf(text, sizeof(text), "%d%%", static_cast<int>(volume * 100.0 + 0.5));
    const ImVec2 text_pos(origin.x + width + px(12.0f), middle - ImGui::GetTextLineHeight() * 0.5f);
    list.AddText(text_pos, faded(muted ? color::kDim : color::kText), text);
}

} // namespace koyuki::app::ui
