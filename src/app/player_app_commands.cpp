// The part of PlayerApp that carries out what the user asks for.
#include "app/player_app.hpp"

#include "app/media_files.hpp"
#include "app/text_file.hpp"
#include "app/time_text.hpp"
#include "app/utf8_path.hpp"
#include "core/logger.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <system_error>
#include <utility>

namespace koyuki::app {

namespace {

constexpr int64_t kNsPerSec = 1'000'000'000LL;
constexpr double kSpeedStep = 0.25;
constexpr double kVolumeStep = 0.05;
constexpr const char* kSettingsFile = "settings.txt";
constexpr uint64_t kSaveDelayMs = 2000;
constexpr size_t kMaxSettingsBytes = 256 * 1024;

[[nodiscard]] const char* on_off(bool value) noexcept {
    return value ? "on" : "off";
}

[[nodiscard]] const char* upscaler_name(gpu::ShaderMode mode) noexcept {
    switch (mode) {
        case gpu::ShaderMode::Off:
            return "Upscaler: off";
        case gpu::ShaderMode::Cas:
            return "Upscaler: sharpen (CAS)";
        case gpu::ShaderMode::AnimeUpscale:
            return "Upscaler: anime";
    }
    return "";
}

// Text for a short message, built without the heap.
struct MessageText {
    char text[200]{};

    template <typename... Args> explicit MessageText(const char* format, Args... args) noexcept {
        (void)std::snprintf(text, sizeof(text), format, args...);
    }
    operator std::string_view() const noexcept { return text; }
};

} // namespace

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------
void PlayerApp::open_files(const std::vector<std::string>& utf8_paths) {
    if (utf8_paths.empty()) {
        return;
    }
    std::error_code ignored;
    if (utf8_paths.size() > 1 ||
        std::filesystem::is_directory(path_from_utf8(utf8_paths[0]), ignored)) {
        const std::vector<std::string> files = expand_folders(utf8_paths);
        if (files.empty()) {
            ui_.show_message("No video or audio files found");
            return;
        }
        playlist_.assign(files, 0, true);
    } else {
        const std::vector<std::string> files = media_files_beside(utf8_paths[0]);
        const auto self = std::find(files.begin(), files.end(), utf8_paths[0]);
        playlist_.assign(files, static_cast<size_t>(self - files.begin()), false);
    }
    (void)play_item(*playlist_.current());
}

bool PlayerApp::play_item(size_t index) {
    if (index >= playlist_.items().size()) {
        return false;
    }
    playlist_.set_current(index);
    const bool opened = session_.open(playlist_.items()[index].path);
    playlist_.set_failed(index, !opened);
    if (opened) {
        session_.engine().set_speed(speed_);
        update_display_rate();
        if (!window_fitted_) {
            window_fitted_ = true;
            fit_window_to_video();
        }
    }
    last_state_ = session_.state();
    last_input_ms_ = SDL_GetTicks();
    update_title();
    return opened;
}

void PlayerApp::advance_after_end() {
    // Files that cannot be played are skipped, but only once around the list.
    for (size_t tries = 0; tries < playlist_.items().size(); ++tries) {
        const auto following = playlist_.after_end(settings_.repeat);
        if (!following) {
            return;
        }
        if (following == playlist_.current() && session_.state() == PlayerState::Ended) {
            session_.play();
            return;
        }
        if (play_item(*following)) {
            return;
        }
    }
}

void PlayerApp::open_file_dialog(FileDialog::Kind kind) {
    std::string folder;
    if (!session_.path().empty()) {
        // The separator at the end makes it a folder to start in instead of a file name.
        folder = path_to_utf8(path_from_utf8(session_.path()).parent_path() / "");
    }
    file_dialog_.open(kind, window_.get(), folder);
}

void PlayerApp::take_dialog_result() {
    const FileDialog::Result picked = file_dialog_.take_result();
    if (!picked.utf8_paths.empty()) {
        open_files(picked.utf8_paths);
    }
}

void PlayerApp::handle_file_drop(const SDL_Event& event) {
    if (event.type == SDL_EVENT_DROP_BEGIN) {
        dropped_files_.clear();
    } else if (event.type == SDL_EVENT_DROP_FILE && event.drop.data != nullptr) {
        dropped_files_.emplace_back(event.drop.data);
    } else if (event.type == SDL_EVENT_DROP_COMPLETE && !dropped_files_.empty()) {
        open_files(std::exchange(dropped_files_, {}));
        SDL_RaiseWindow(window_.get());
    }
}

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------
void PlayerApp::load_settings() {
    if (config_.config_dir.empty()) {
        return;
    }
    if (const auto text = read_text_file(config_.config_dir / kSettingsFile, kMaxSettingsBytes)) {
        saved_settings_ = *text;
        settings_ = settings_from_text(*text);
    }
}

void PlayerApp::save_settings() {
    save_settings_at_ms_ = 0;
    if (config_.config_dir.empty()) {
        return;
    }
    std::string text = settings_to_text(settings_);
    if (text == saved_settings_) {
        return;
    }
    if (write_text_file(config_.config_dir / kSettingsFile, text)) {
        saved_settings_ = std::move(text);
    } else {
        core::Logger::warn("app", "the settings could not be saved");
    }
}

void PlayerApp::apply_settings() {
    PlaybackEngine& engine = session_.engine();
    engine.set_volume(settings_.volume);
    engine.set_muted(settings_.muted);
    engine.set_night_mode(settings_.night_mode);
    engine.set_voice_clarity(settings_.voice_clarity);
    engine.set_temporal_interpolation(settings_.smooth_motion);
    renderer_.set_shader_mode(settings_.upscaler);
    playlist_.set_shuffle(settings_.shuffle);

    PlaybackOptions options{};
    options.enable_hw_decode = settings_.hardware_decoding && !config_.force_software_decode;
    options.prefer_zero_copy = renderer_.d3d11_interop_supported();
    session_.set_playback_options(options);

    save_settings_at_ms_ = SDL_GetTicks() + kSaveDelayMs;
}

void PlayerApp::remember_window_size() {
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window_.get());
    if ((flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN)) != 0) {
        return;
    }
    settings_.window_maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
    if (!settings_.window_maximized) {
        (void)SDL_GetWindowSize(
            window_.get(), &settings_.window_width, &settings_.window_height);
    }
    save_settings_at_ms_ = SDL_GetTicks() + kSaveDelayMs;
}

// ---------------------------------------------------------------------------
// Keys and commands
// ---------------------------------------------------------------------------
void PlayerApp::handle_key(const SDL_KeyboardEvent& key) {
    if (key.key == SDLK_ESCAPE) {
        if (!key.repeat && !(ui_ready_ && ui_.close_top()) && is_fullscreen()) {
            toggle_fullscreen();
        }
        return;
    }
    const KeyChord chord = chord_from_event(key);
    std::optional<Command> command = settings_.keys.find(chord);
    if (!command) {
        // Keys that mean the same everywhere.
        switch (key.key) {
            case SDLK_F11:
                command = Command::ToggleFullscreen;
                break;
            case SDLK_RETURN:
                if (chord.alt) {
                    command = Command::ToggleFullscreen;
                }
                break;
            case SDLK_MEDIA_PLAY_PAUSE:
            case SDLK_MEDIA_PLAY:
            case SDLK_MEDIA_PAUSE:
                command = Command::PlayPause;
                break;
            case SDLK_MEDIA_STOP:
                command = Command::Stop;
                break;
            case SDLK_MEDIA_NEXT_TRACK:
                command = Command::NextFile;
                break;
            case SDLK_MEDIA_PREVIOUS_TRACK:
                command = Command::PreviousFile;
                break;
            default:
                break;
        }
    }
    if (command && (!key.repeat || command_info(*command).repeats)) {
        run_command({*command});
    }
}

void PlayerApp::run_command(const Action& action) {
    PlaybackEngine& engine = session_.engine();
    const double number = action.number;

    switch (action.command) {
        case Command::OpenFile:
            open_file_dialog(FileDialog::Kind::Media);
            break;
        case Command::PlayPause:
            session_.toggle_pause();
            last_state_ = session_.state();
            break;
        case Command::Stop:
            session_.stop();
            update_title();
            break;
        case Command::PreviousFile:
            if (const auto index = playlist_.previous(settings_.repeat)) {
                (void)play_item(*index);
            }
            break;
        case Command::NextFile:
            if (const auto index = playlist_.next(settings_.repeat)) {
                (void)play_item(*index);
            }
            break;
        case Command::Restart:
            session_.seek_ns(session_.media_info().start_ns);
            show_position();
            break;
        case Command::SeekBackward:
        case Command::SeekForward:
        case Command::SeekBackwardShort:
        case Command::SeekForwardShort: {
            const bool brief = action.command == Command::SeekBackwardShort ||
                               action.command == Command::SeekForwardShort;
            const bool back = action.command == Command::SeekBackward ||
                              action.command == Command::SeekBackwardShort;
            session_.seek_relative_ns((brief ? 1 : 5) * (back ? -kNsPerSec : kNsPerSec));
            show_position();
            break;
        }
        case Command::PreviousChapter:
        case Command::NextChapter: {
            const bool next = action.command == Command::NextChapter;
            if (session_.has_media() && (next ? engine.next_chapter() : engine.previous_chapter())) {
                session_.resume_from_end();
                show_position();
            }
            break;
        }
        case Command::SpeedDown:
            change_speed(speed_ - kSpeedStep);
            break;
        case Command::SpeedUp:
            change_speed(speed_ + kSpeedStep);
            break;
        case Command::SpeedReset:
            change_speed(1.0);
            break;
        case Command::SetSpeed:
            change_speed(number);
            break;
        case Command::VolumeUp:
            change_volume(settings_.volume + kVolumeStep);
            break;
        case Command::VolumeDown:
            change_volume(settings_.volume - kVolumeStep);
            break;
        case Command::ChangeVolume:
            change_volume(settings_.volume + number);
            break;
        case Command::SetVolume:
            settings_.volume = std::clamp(number, 0.0, PlaybackEngine::kMaxVolume);
            settings_.muted = false;
            apply_settings();
            break;
        case Command::ToggleMute:
            settings_.muted = !settings_.muted;
            apply_settings();
            ui_.show_message(settings_.muted ? "Muted" : "Sound on");
            break;
        case Command::NextAudioTrack:
            if (const int32_t count = engine.stats().audio_track_count; count > 1) {
                run_command({Command::SetAudioTrack,
                             static_cast<double>((engine.stats().active_audio_track + 1) % count)});
            }
            break;
        case Command::SetAudioTrack:
            if (engine.set_audio_track(static_cast<int32_t>(number)).is_ok()) {
                const auto& track =
                    session_.media_info().audio_tracks[static_cast<size_t>(number)];
                show_track("Audio", static_cast<int32_t>(number), track.title, track.language);
            }
            break;
        case Command::NextSubtitleTrack: {
            const PlaybackStats stats = engine.stats();
            if (stats.subtitle_track_count == 0) {
                if (session_.has_media()) {
                    ui_.show_message("No subtitles");
                }
                break;
            }
            const int32_t next = stats.active_subtitle_track + 1;
            run_command({Command::SetSubtitleTrack,
                         static_cast<double>(next < stats.subtitle_track_count ? next : -1)});
            break;
        }
        case Command::SetSubtitleTrack:
            if (engine.set_subtitle_track(static_cast<int32_t>(number)).is_ok()) {
                if (number < 0.0) {
                    ui_.show_message("Subtitles off");
                    break;
                }
                const auto& track =
                    session_.media_info().subtitle_tracks[static_cast<size_t>(number)];
                show_track("Subtitle", static_cast<int32_t>(number), track.title, track.language);
            }
            break;
        case Command::ToggleNightMode:
            settings_.night_mode = !settings_.night_mode;
            apply_settings();
            ui_.show_message(MessageText("Night mode %s", on_off(settings_.night_mode)));
            break;
        case Command::ToggleVoiceClarity:
            settings_.voice_clarity = !settings_.voice_clarity;
            apply_settings();
            ui_.show_message(MessageText("Clearer voices %s", on_off(settings_.voice_clarity)));
            break;
        case Command::ToggleInterpolation:
            settings_.smooth_motion = !settings_.smooth_motion;
            apply_settings();
            ui_.show_message(MessageText("Smooth motion %s", on_off(settings_.smooth_motion)));
            break;
        case Command::NextUpscaler:
            run_command({Command::SetUpscaler,
                         static_cast<double>((static_cast<int>(settings_.upscaler) + 1) % 3)});
            break;
        case Command::SetUpscaler:
            settings_.upscaler = static_cast<gpu::ShaderMode>(static_cast<int>(number));
            apply_settings();
            ui_.show_message(upscaler_name(settings_.upscaler));
            break;
        case Command::ToggleFullscreen:
            toggle_fullscreen();
            break;
        case Command::FitWindow:
            if (!is_fullscreen()) {
                SDL_RestoreWindow(window_.get());
                fit_window_to_video();
            }
            break;
        case Command::ToggleStatistics:
            hud_.toggle();
            break;
        case Command::ToggleAlwaysShowControls:
            settings_.always_show_controls = !settings_.always_show_controls;
            apply_settings();
            break;
        case Command::ToggleRemainingTime:
            settings_.show_remaining_time = !settings_.show_remaining_time;
            apply_settings();
            break;
        case Command::ShowKeys:
            ui_.open_panel(ui::Panel::Keys);
            break;
        case Command::ShowAbout:
            ui_.open_panel(ui::Panel::About);
            break;
        case Command::Quit:
            running_ = false;
            break;
        case Command::SeekTo:
            session_.seek_ns(static_cast<int64_t>(number));
            break;
        case Command::Scrub:
            session_.scrub_ns(static_cast<int64_t>(number));
            break;
        case Command::EndScrub:
            session_.end_scrub();
            last_state_ = session_.state();
            break;
        case Command::ApplySettings:
            apply_settings();
            break;
    }
}

void PlayerApp::change_speed(double speed) {
    session_.engine().set_speed(speed);
    speed_ = session_.engine().stats().speed; // Within the supported range
    ui_.show_message(MessageText("Speed %.2fx", speed_));
}

void PlayerApp::change_volume(double volume) {
    // Steps land on whole percents, however often they are repeated.
    volume = std::round(std::clamp(volume, 0.0, PlaybackEngine::kMaxVolume) * 100.0) / 100.0;
    settings_.volume = volume;
    settings_.muted = false;
    apply_settings();
    ui_.show_message(MessageText("Volume %d%%", static_cast<int>(volume * 100.0 + 0.5)));
}

void PlayerApp::show_position() {
    if (!session_.has_media()) {
        return;
    }
    const demux::MediaInfo& media = session_.media_info();
    const TimeText position(session_.engine().stats().position_ns - media.start_ns);
    const TimeText duration(media.duration_ns);
    ui_.show_message(MessageText("%s / %s", position.c_str(), duration.c_str()));
}

void PlayerApp::show_track(const char* kind,
                           int32_t index,
                           const std::string& title,
                           const std::string& language) {
    const char* name = !title.empty()      ? title.c_str()
                       : !language.empty() ? language.c_str()
                                           : "unknown language";
    ui_.show_message(MessageText("%s %d: %s", kind, index + 1, name));
}

bool PlayerApp::is_fullscreen() const noexcept {
    return (SDL_GetWindowFlags(window_.get()) & SDL_WINDOW_FULLSCREEN) != 0;
}

void PlayerApp::toggle_fullscreen() {
    SDL_SetWindowFullscreen(window_.get(), !is_fullscreen());
    renderer_.notify_resize(0, 0);
}

void PlayerApp::allow_screen_saver(bool allow) {
    if (allow != screen_saver_allowed_) {
        screen_saver_allowed_ = allow;
        (void)(allow ? SDL_EnableScreenSaver() : SDL_DisableScreenSaver());
    }
}

} // namespace koyuki::app
