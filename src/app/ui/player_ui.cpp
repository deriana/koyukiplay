#include "app/ui/player_ui.hpp"

#include "app/time_text.hpp"
#include "app/ui/icons.hpp"
#include "app/ui/widgets.hpp"

#include <algorithm>
#include <cstring>

namespace koyuki::app::ui {

namespace {

constexpr double kHideCursorSeconds = 2.5;
constexpr double kLingerSeconds = 0.7; // How long a bar stays after the mouse has left it
constexpr float kTopEdge = 48.0f;      // Height of the area that brings up the menu bar
constexpr double kMessageSeconds = 1.6;
constexpr float kFadeInPerSecond = 8.0f;
constexpr float kFadeOutPerSecond = 4.0f;

} // namespace

int64_t UiView::elapsed_ns() const noexcept {
    return std::max<int64_t>(0, stats.position_ns - std::max<int64_t>(0, start_ns()));
}

void PlayerUi::draw(const UiView& view, ActionList& actions) {
    if (close_popups_) {
        close_popups_ = false;
        ImGui::ClosePopupToLevel(0, true);
    }
    update_visibility(view);
    handle_video_mouse(view, actions);

    insets_ = {};
    draw_playlist(view, actions);
    const bool picture = view.has_media() && view.session.media_info().width > 0;
    if (!picture) {
        draw_start_screen(view, actions);
    }
    if (menu_bar_.visible()) {
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, menu_bar_.alpha);
        if (view.floating) {
            draw_floating_bar(view, actions);
        } else {
            draw_menu_bar(view, actions);
        }
        ImGui::PopStyleVar();
    }
    if (control_bar_.visible()) {
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, control_bar_.alpha);
        draw_control_bar(view, actions);
        ImGui::PopStyleVar();
    }
    draw_context_menu(view, actions);
    draw_panel(view, actions);
    draw_message();
}

void PlayerUi::EdgeBar::update(bool wanted, bool hold, double now, float delta) {
    // A menu that is open keeps the bar it may have come from, but brings up no other.
    if (wanted || (hold && shown)) {
        shown_until = now + kLingerSeconds;
    }
    shown = now < shown_until;
    alpha = shown ? std::min(1.0f, alpha + delta * kFadeInPerSecond)
                  : std::max(0.0f, alpha - delta * kFadeOutPerSecond);
}

void PlayerUi::update_visibility(const UiView& view) {
    const ImGuiIO& io = ImGui::GetIO();
    const ImGuiViewport& viewport = *ImGui::GetMainViewport();
    const double now = ImGui::GetTime();
    if (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f || ImGui::IsAnyMouseDown()) {
        last_activity_ = now;
    }

    // During playback only the edge the mouse goes to shows its bar, so that a nudge in the middle
    // covers neither the picture nor its subtitles.
    const bool picture = view.has_media() && view.session.media_info().width > 0;
    const bool always = view.state != PlayerState::Playing || !picture ||
                        (view.settings.always_show_controls && !view.floating);
    const float x = io.MousePos.x - viewport.Pos.x;
    const float y = io.MousePos.y - viewport.Pos.y;
    const bool inside = x >= 0.0f && y >= 0.0f && x < viewport.Size.x && y < viewport.Size.y;
    const bool popup = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
    menu_bar_.update(always || (inside && !scrubbing_ && y < px(kTopEdge)),
                     popup,
                     now,
                     io.DeltaTime);
    control_bar_.update(always || scrubbing_ ||
                            (inside && y >= viewport.Size.y - px(kControlBarHeight)),
                        popup,
                        now,
                        io.DeltaTime);

    const bool cursor = always || popup || io.WantCaptureMouse || controls_visible() ||
                        now - last_activity_ < kHideCursorSeconds;
    if (!cursor) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_None);
    }
}

void PlayerUi::handle_video_mouse(const UiView& view, ActionList& actions) {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantCaptureMouse) {
        return;
    }
    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        actions.push_back({Command::ToggleFullscreen});
    } else if (view.floating && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        actions.push_back({Command::BeginMovingWindow});
    }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        ImGui::OpenPopup("##context");
    }
    if (io.MouseWheel != 0.0f && io.KeyCtrl) {
        actions.push_back({io.MouseWheel > 0.0f ? Command::ZoomIn : Command::ZoomOut});
    } else if (io.MouseWheel != 0.0f) {
        actions.push_back({Command::ChangeVolume, static_cast<double>(io.MouseWheel) * 0.05});
    }
}

bool PlayerUi::close_top() {
    if (ImGui::GetCurrentContext()->OpenPopupStack.Size > 0) {
        close_popups_ = true;
        return true;
    }
    if (panel_ != Panel::None) {
        panel_ = Panel::None;
        return true;
    }
    if (playlist_visible_) {
        playlist_visible_ = false;
        return true;
    }
    return false;
}

void PlayerUi::set_thumbnail(const Thumbnail& thumbnail) {
    if (!thumbnail_) {
        thumbnail_ = std::make_unique<ImTextureData>();
        thumbnail_->Create(ImTextureFormat_RGBA32, Thumbnail::kMaxWidth, Thumbnail::kMaxHeight);
        thumbnail_->UseColors = true;
        thumbnail_->SetStatus(ImTextureStatus_WantCreate);
        ImGui::RegisterUserTexture(thumbnail_.get());
    }
    const size_t row = static_cast<size_t>(thumbnail.width) * 4U;
    for (int y = 0; y < thumbnail.height; ++y) {
        std::memcpy(thumbnail_->GetPixelsAt(0, y),
                    thumbnail.rgba.data() + static_cast<size_t>(y) * row,
                    row);
    }
    if (thumbnail_->Status != ImTextureStatus_WantCreate) {
        const ImTextureRect changed{0,
                                    0,
                                    static_cast<unsigned short>(thumbnail.width),
                                    static_cast<unsigned short>(thumbnail.height)};
        thumbnail_->Updates.resize(0);
        thumbnail_->Updates.push_back(changed);
        thumbnail_->UpdateRect = changed;
        thumbnail_->SetStatus(ImTextureStatus_WantUpdates);
    }
    thumbnail_size_ =
        ImVec2(static_cast<float>(thumbnail.width), static_cast<float>(thumbnail.height));
}

void PlayerUi::show_message(std::string_view text) {
    size_t length = std::min(text.size(), message_.size() - 1);
    // Never cut a character in half.
    while (length > 0 && length < text.size() && (text[length] & 0xC0) == 0x80) {
        --length;
    }
    std::memcpy(message_.data(), text.data(), length);
    message_[length] = '\0';
    message_until_ = ImGui::GetTime() + kMessageSeconds;
}

void PlayerUi::draw_message() {
    const double left = message_until_ - ImGui::GetTime();
    if (left <= 0.0) {
        return;
    }
    const auto alpha = static_cast<float>(std::min(1.0, left * 5.0));
    const ImGuiViewport& viewport = *ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport.WorkPos.x + viewport.WorkSize.x * 0.5f,
                                   viewport.WorkPos.y + px(20.0f)),
                            ImGuiCond_Always,
                            ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f),
                                        ImVec2(viewport.WorkSize.x * 0.9f, viewport.WorkSize.y));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, px(18.0f, 9.0f));
    ImGui::Begin("##message",
                 nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoMove);
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    ImGui::TextUnformatted(message_.data());
    ImGui::End();
    ImGui::PopStyleVar(2);
}

void PlayerUi::draw_start_screen(const UiView& view, ActionList& actions) {
    const ImGuiViewport& viewport = *ImGui::GetMainViewport();
    draw_backdrop(*ImGui::GetBackgroundDrawList(),
                  viewport.Pos,
                  ImVec2(viewport.Pos.x + viewport.Size.x, viewport.Pos.y + viewport.Size.y));

    const bool failed = view.state == PlayerState::Failed;
    const bool sound_only = view.has_media();
    // The bars cover about this much at the top and bottom.
    const float top = px(36.0f);
    const float room = viewport.Size.y - top - px(112.0f);
    const float free_width = viewport.Size.x - insets_.right;
    const float logo = std::min(px(140.0f), room - px(170.0f));

    ImGui::SetNextWindowPos(
        ImVec2(viewport.Pos.x + free_width * 0.5f, viewport.Pos.y + top + room * 0.5f),
        ImGuiCond_Always,
        ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(free_width, px(620.0f)), 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("##start",
                 nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_AlwaysAutoResize |
                     (sound_only ? ImGuiWindowFlags_NoInputs : 0));
    const float width = ImGui::GetContentRegionAvail().x;
    const float text_width = std::min(width, px(460.0f));

    if (logo > px(40.0f)) {
        const ImVec2 cursor = ImGui::GetCursorScreenPos();
        draw_logo(*ImGui::GetWindowDrawList(),
                  ImVec2(cursor.x + (width - logo) * 0.5f, cursor.y),
                  logo);
        ImGui::Dummy(ImVec2(width, logo + px(10.0f)));
    }

    const char* title = "KoyukiPlay";
    const char* text = "Drop a video here, or open one";
    if (failed) {
        title = "This file cannot be played";
        text = view.session.error_message().c_str();
    } else if (sound_only) {
        title = view.session.filename().c_str();
        text = "";
    }
    ImGui::PushFont(theme_.heading_font(), failed || sound_only ? 24.0f : 32.0f);
    centered_text(title, color::kText, failed || sound_only ? text_width : 0.0f);
    ImGui::PopFont();
    if (failed) {
        centered_text(view.session.filename().c_str(), color::kDim, text_width);
    }
    if (text[0] != '\0') {
        centered_text(text, color::kDim, text_width);
    }

    if (!sound_only) {
        ImGui::Dummy(px(0.0f, 4.0f));
        const float button = ImGui::CalcTextSize("Open file").x + px(44.0f);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (width - button) * 0.5f);
        if (accent_button("Open file")) {
            actions.push_back({Command::OpenFile});
        }
        if (room > px(300.0f)) {
            ImGui::Dummy(px(0.0f, 10.0f));
            struct Hint {
                Command command;
                const char* text;
            };
            constexpr std::array<Hint, 4> kHints = {{
                {Command::OpenFile, "Open"},
                {Command::PlayPause, "Play / pause"},
                {Command::ToggleFullscreen, "Fullscreen"},
                {Command::ShowKeys, "All keys"},
            }};
            ImGui::PushFont(nullptr, kSmallTextSize);
            const float gap = px(22.0f);
            const float inner = px(7.0f);
            float total = -gap;
            for (const Hint& hint : kHints) {
                total += ImGui::CalcTextSize(view.key(hint.command)).x + inner +
                         ImGui::CalcTextSize(hint.text).x + gap;
            }
            if (total < width) {
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (width - total) * 0.5f);
                for (const Hint& hint : kHints) {
                    ImGui::TextUnformatted(view.key(hint.command));
                    ImGui::SameLine(0.0f, inner);
                    ImGui::TextDisabled("%s", hint.text);
                    ImGui::SameLine(0.0f, gap);
                }
                ImGui::NewLine();
            }
            ImGui::PopFont();
        }
        if (room > px(430.0f)) {
            draw_recent_files(view, actions, static_cast<size_t>((room - px(365.0f)) / px(36.0f)));
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

void PlayerUi::draw_recent_files(const UiView& view, ActionList& actions, size_t count) {
    const auto& entries = view.history.entries();
    count = std::min({count, entries.size(), size_t{5}});
    if (count == 0) {
        return;
    }
    const float width = std::min(ImGui::GetContentRegionAvail().x, px(460.0f));
    const float left =
        ImGui::GetCursorPosX() + (ImGui::GetContentRegionAvail().x - width) * 0.5f;
    ImGui::Dummy(px(0.0f, 6.0f));
    ImGui::SetCursorPosX(left);
    ImGui::PushFont(nullptr, kSmallTextSize);
    ImGui::TextDisabled("Recent files");
    ImGui::PopFont();
    for (size_t i = 0; i < count; ++i) {
        const History::Entry& entry = entries[i];
        ImGui::SetCursorPosX(left);
        ImGui::PushID(static_cast<int>(i));
        const TimeText time(entry.position_ns);
        if (list_row(entry.name.c_str(), width, entry.position_ns > 0 ? time.c_str() : "")) {
            actions.push_back({Command::OpenPath, 0.0, entry.path});
        }
        item_tooltip(entry.path.c_str());
        ImGui::PopID();
    }
}

} // namespace koyuki::app::ui
