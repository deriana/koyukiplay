// The part of PlayerApp that carries out what the user asks for.
#include "app/player_app.hpp"

#include "app/file_types.hpp"
#include "app/image_writer.hpp"
#include "app/media_files.hpp"
#include "app/screenshot.hpp"
#include "app/text_file.hpp"
#include "app/time_text.hpp"
#include "app/utf8_path.hpp"
#include "core/logger.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <system_error>
#include <utility>

namespace koyuki::app {

namespace {

constexpr int64_t kNsPerSec = 1'000'000'000LL;
constexpr double kSpeedStep = 0.25;
constexpr double kVolumeStep = 0.05;
constexpr double kZoomStep = 0.1;
constexpr int64_t kDelayStepNs = 50'000'000LL;
constexpr const char* kSettingsFile = "settings.txt";
constexpr const char* kHistoryFile = "history.txt";
constexpr size_t kMaxSettingsBytes = 256 * 1024;
constexpr size_t kMaxHistoryBytes = 4 * 1024 * 1024;

[[nodiscard]] const char* on_off(bool value) noexcept {
    return value ? "on" : "off";
}

[[nodiscard]] const char* repeat_name(RepeatMode mode) noexcept {
    switch (mode) {
        case RepeatMode::Off:
            return "Repeat: off";
        case RepeatMode::All:
            return "Repeat: all files";
        case RepeatMode::One:
            return "Repeat: this file";
    }
    return "";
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
        if constexpr (sizeof...(Args) == 0) {
            (void)std::snprintf(text, sizeof(text), "%s", format);
        } else {
            (void)std::snprintf(text, sizeof(text), format, args...);
        }
    }
    operator std::string_view() const noexcept { return text; }
};

// How far a seek command jumps; 0 for every other command.
[[nodiscard]] int64_t seek_step_ns(Command command) noexcept {
    switch (command) {
        case Command::SeekBackward:
            return -10 * kNsPerSec;
        case Command::SeekForward:
            return 10 * kNsPerSec;
        case Command::SeekBackwardShort:
            return -3 * kNsPerSec;
        case Command::SeekForwardShort:
            return 3 * kNsPerSec;
        case Command::SeekBackwardLong:
            return -60 * kNsPerSec;
        case Command::SeekForwardLong:
            return 60 * kNsPerSec;
        default:
            return 0;
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------
void PlayerApp::open_files(const std::vector<std::string>& all_paths) {
    std::vector<std::string> utf8_paths = all_paths;
    const auto subtitles =
        std::stable_partition(utf8_paths.begin(), utf8_paths.end(), [](const std::string& path) {
            return !is_subtitle_file(path);
        });
    if (subtitles != utf8_paths.end()) {
        const std::vector<std::string> subtitle_paths(subtitles, utf8_paths.end());
        utf8_paths.erase(subtitles, utf8_paths.end());
        open_files(utf8_paths);
        if (!session_.has_media()) {
            ui_.show_message("Open a video before its subtitles");
            return;
        }
        for (const std::string& path : subtitle_paths) {
            load_subtitle_file(path);
        }
        return;
    }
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
    remember_position();
    playlist_.set_current(index);
    const std::string path = playlist_.items()[index].path;
    const bool opened = session_.open(path);
    playlist_.set_failed(index, !opened);
    if (opened) {
        session_.engine().set_speed(speed_);
        const demux::MediaInfo& media = session_.media_info();
        const int64_t position =
            settings_.resume_playback && settings_.remember_files ? history_.position_ns(path) : 0;
        if (position > 0 && position < media.duration_ns) {
            session_.seek_ns(media.start_ns + position);
            ui_.show_message(MessageText("Continuing at %s", TimeText(position).c_str()));
        }
        if (settings_.remember_files) {
            history_.remember(path, position, media.duration_ns);
        }
        if (settings_.load_subtitles) {
            load_subtitles_beside();
        }
        update_display_rate();
        if (!window_fitted_) {
            window_fitted_ = true;
            fit_window_to_video();
        }
    }
    thumbnailer_.set_file(opened && session_.media_info().width > 0 ? path : std::string{});
    ui_.clear_thumbnail();
    last_state_ = session_.state();
    last_input_ms_ = SDL_GetTicks();
    update_title();
    return opened;
}

void PlayerApp::advance_after_end() {
    if (!settings_.play_next_file && settings_.repeat == RepeatMode::Off) {
        return;
    }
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
    if (picked.utf8_paths.empty()) {
        return;
    }
    switch (picked.kind) {
        case FileDialog::Kind::Media:
            open_files(picked.utf8_paths);
            break;
        case FileDialog::Kind::MoreMedia:
            add_files(picked.utf8_paths);
            break;
        case FileDialog::Kind::Subtitle:
            for (const std::string& path : picked.utf8_paths) {
                load_subtitle_file(path);
            }
            break;
        case FileDialog::Kind::Folder:
            settings_.screenshot_folder = picked.utf8_paths.front();
            apply_settings();
            break;
    }
}

void PlayerApp::take_handed_over_files() {
    if (config_.instance == nullptr) {
        return;
    }
    const auto paths = config_.instance->take_request();
    if (!paths) {
        return;
    }
    play_with_playlist(*paths);
    if ((SDL_GetWindowFlags(window_.get()) & SDL_WINDOW_MINIMIZED) != 0) {
        SDL_RestoreWindow(window_.get());
    }
    SDL_RaiseWindow(window_.get());
}

void PlayerApp::play_with_playlist(const std::vector<std::string>& utf8_paths) {
    std::vector<std::string> media;
    std::vector<std::string> subtitles;
    for (const std::string& path : utf8_paths) {
        (is_subtitle_file(path) ? subtitles : media).push_back(path);
    }
    if (media.empty() || playlist_.items().empty()) {
        open_files(utf8_paths);
        return;
    }
    const std::vector<std::string> files = expand_folders(media);
    if (files.empty()) {
        ui_.show_message("No video or audio files found");
        return;
    }
    // The same file may be in the list with a path from the folder the player was started in.
    const auto full_path = [](const std::string& path) {
        std::error_code ignored;
        return std::filesystem::absolute(path_from_utf8(path), ignored).lexically_normal();
    };
    std::map<std::filesystem::path, size_t> known;
    for (size_t i = 0; i < playlist_.items().size(); ++i) {
        known.emplace(full_path(playlist_.items()[i].path), i);
    }
    std::vector<std::string> added;
    for (const std::string& file : files) {
        if (known.emplace(full_path(file), playlist_.items().size() + added.size()).second) {
            added.push_back(file);
        }
    }
    const size_t first = known.at(full_path(files.front()));
    if (!added.empty()) {
        playlist_.append(added);
    }
    if (play_item(first)) {
        for (const std::string& path : subtitles) {
            load_subtitle_file(path);
        }
    }
}

void PlayerApp::add_files(const std::vector<std::string>& utf8_paths) {
    const std::vector<std::string> files = expand_folders(utf8_paths);
    const size_t first = playlist_.items().size();
    playlist_.append(files);
    if (!session_.has_media() && !files.empty()) {
        (void)play_item(first);
    }
}

void PlayerApp::load_subtitle_file(const std::string& utf8_path) {
    if (!session_.has_media()) {
        return;
    }
    const auto track = session_.engine().add_subtitle_file(utf8_path);
    if (track.is_err()) {
        const std::string reason(track.error().message);
        ui_.show_message(MessageText("No subtitles loaded: %s", reason.c_str()));
        return;
    }
    run_command({Command::SetSubtitleTrack, static_cast<double>(track.value())});
}

void PlayerApp::load_subtitles_beside() {
    PlaybackEngine& engine = session_.engine();
    std::optional<int32_t> first;
    for (const std::string& path : subtitles_beside(session_.path())) {
        if (const auto track = engine.add_subtitle_file(path); track.is_ok() && !first) {
            first = track.value();
        }
    }
    if (first) {
        (void)engine.set_subtitle_track(*first);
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
    if (const auto text = read_text_file(config_.config_dir / kHistoryFile, kMaxHistoryBytes)) {
        saved_history_ = *text;
        history_ = History::from_text(*text);
    }
}

void PlayerApp::remember_position() {
    if (!settings_.remember_files || !session_.has_media()) {
        return;
    }
    const demux::MediaInfo& media = session_.media_info();
    // Nobody wants to hear the second half of a song first.
    constexpr int64_t kLongAudioNs = 20 * 60 * kNsPerSec;
    const bool from_start = session_.state() == PlayerState::Ended ||
                            (media.width <= 0 && media.duration_ns < kLongAudioNs);
    const int64_t position =
        from_start ? 0 : session_.engine().stats().position_ns - media.start_ns;
    history_.remember(session_.path(), position, media.duration_ns);
}

void PlayerApp::save_history() {
    if (config_.config_dir.empty()) {
        return;
    }
    std::string text = history_.to_text();
    if (text == saved_history_) {
        return;
    }
    if (write_text_file(config_.config_dir / kHistoryFile, text)) {
        saved_history_ = std::move(text);
    } else {
        core::Logger::warn("app", "the list of recent files could not be saved");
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
    engine.set_eq_enabled(settings_.equalizer);
    for (size_t i = 0; i < settings_.equalizer_gains_db.size(); ++i) {
        engine.set_eq_band_gain_db(i, settings_.equalizer_gains_db[i]);
    }
    engine.set_temporal_interpolation(settings_.smooth_motion);
    renderer_.set_shader_mode(settings_.upscaler);
    playlist_.set_shuffle(settings_.shuffle);

    PlaybackOptions options{};
    options.enable_hw_decode = settings_.hardware_decoding && !config_.force_software_decode;
    options.prefer_zero_copy = renderer_.d3d11_interop_supported();
    session_.set_playback_options(options);

    save_settings_soon();
}

void PlayerApp::save_settings_soon() noexcept {
    constexpr uint64_t kSaveDelayMs = 2000;
    save_settings_at_ms_ = SDL_GetTicks() + kSaveDelayMs;
}

// ---------------------------------------------------------------------------
// Keys and commands
// ---------------------------------------------------------------------------
void PlayerApp::assign_key(Command command, const SDL_KeyboardEvent& key) {
    const KeyChord chord = chord_from_event(key);
    const std::optional<Command> previous = settings_.keys.find(chord);
    settings_.keys.set(command, chord);
    apply_settings();
    if (previous && *previous != command) {
        ui_.show_message(MessageText("%s no longer runs \"%s\"",
                                     settings_.keys.text(command).c_str(),
                                     command_info(*previous).label));
    }
}

void PlayerApp::handle_key(const SDL_KeyboardEvent& key) {
    if (const auto waiting = ui_.waiting_for_key()) {
        if (!key.repeat && !is_modifier_key(key.key)) {
            ui_.stop_waiting_for_key();
            if (key.key != SDLK_ESCAPE) {
                assign_key(*waiting, key);
            }
        }
        return;
    }
    if (key.key == SDLK_ESCAPE) {
        if (!key.repeat && !(ui_ready_ && ui_.close_top())) {
            if (is_fullscreen()) {
                toggle_fullscreen();
            } else {
                set_floating(false);
            }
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
    if (command && key.repeat && seek_step_ns(*command) != 0) {
        // The system repeats a key faster than pictures can be decoded.
        skimming_key_ = key.key;
        session_.start_skimming(seek_step_ns(*command));
        return;
    }
    if (command && (!key.repeat || command_info(*command).repeats)) {
        run_command({*command});
    }
}

void PlayerApp::handle_key_up(const SDL_KeyboardEvent& key) {
    if (session_.is_skimming() && key.key == skimming_key_) {
        session_.end_skimming();
        show_position();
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
            if (!session_.has_media() && playlist_.current()) {
                (void)play_item(*playlist_.current());
                break;
            }
            session_.toggle_pause();
            last_state_ = session_.state();
            break;
        case Command::Stop:
            remember_position();
            session_.stop();
            thumbnailer_.set_file({});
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
        case Command::SeekForwardShort:
        case Command::SeekBackwardLong:
        case Command::SeekForwardLong:
            seek_by(seek_step_ns(action.command));
            break;
        case Command::PreviousChapter:
        case Command::NextChapter: {
            const bool next = action.command == Command::NextChapter;
            if (session_.has_media() && (next ? engine.next_chapter() : engine.previous_chapter())) {
                session_.resume_from_end();
                show_position();
            }
            break;
        }
        case Command::StepBackward:
        case Command::StepForward:
            session_.step(action.command == Command::StepForward);
            last_state_ = session_.state();
            break;
        case Command::RepeatSection:
            mark_repeat();
            break;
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
                    engine.subtitle_tracks()[static_cast<size_t>(number)];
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
        case Command::ToggleEqualizer:
            settings_.equalizer = !settings_.equalizer;
            apply_settings();
            ui_.show_message(MessageText("Equalizer %s", on_off(settings_.equalizer)));
            break;
        case Command::AudioDelayUp:
            change_audio_delay(engine.stats().audio_delay_ns + kDelayStepNs);
            break;
        case Command::AudioDelayDown:
            change_audio_delay(engine.stats().audio_delay_ns - kDelayStepNs);
            break;
        case Command::SetAudioDelay:
            change_audio_delay(static_cast<int64_t>(number));
            break;
        case Command::SubtitleDelayUp:
            change_subtitle_delay(engine.stats().subtitle_delay_ns + kDelayStepNs);
            break;
        case Command::SubtitleDelayDown:
            change_subtitle_delay(engine.stats().subtitle_delay_ns - kDelayStepNs);
            break;
        case Command::SetSubtitleDelay:
            change_subtitle_delay(static_cast<int64_t>(number));
            break;
        case Command::OpenSubtitle:
            if (session_.has_media()) {
                open_file_dialog(FileDialog::Kind::Subtitle);
            }
            break;
        case Command::ToggleInterpolation:
            settings_.smooth_motion = !settings_.smooth_motion;
            apply_settings();
            ui_.show_message(MessageText("Smooth motion %s", on_off(settings_.smooth_motion)));
            break;
        case Command::NextAspect:
            run_command({Command::SetAspect,
                         static_cast<double>((aspect_ + 1) % ui::kAspects.size())});
            break;
        case Command::SetAspect:
            aspect_ = std::min(static_cast<size_t>(number), ui::kAspects.size() - 1);
            ui_.show_message(MessageText("Aspect ratio: %s", ui::kAspects[aspect_].name));
            break;
        case Command::ZoomIn:
            change_zoom(zoom_ + kZoomStep);
            break;
        case Command::ZoomOut:
            change_zoom(zoom_ - kZoomStep);
            break;
        case Command::ZoomReset:
            change_zoom(1.0);
            break;
        case Command::TakeScreenshot:
            take_screenshot();
            break;
        case Command::PickScreenshotFolder:
            file_dialog_.open(FileDialog::Kind::Folder,
                              window_.get(),
                              path_to_utf8(screenshot_folder().parent_path() / ""));
            break;
        case Command::ShowPreview:
            thumbnailer_.request(static_cast<int64_t>(number), session_.media_info().duration_ns);
            thumbnail_expected_ = true;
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
        case Command::ToggleFloating:
            set_floating(!floating_);
            break;
        case Command::ToggleOnTop:
            toggle_on_top();
            break;
        case Command::BeginMovingWindow:
            begin_moving_window();
            break;
        case Command::FitWindow:
            if (!is_fullscreen() && !floating_) {
                SDL_RestoreWindow(window_.get());
                fit_window_to_video();
            }
            break;
        case Command::TogglePlaylist:
            ui_.toggle_playlist();
            break;
        case Command::ToggleRepeat:
            run_command({Command::SetRepeat,
                         static_cast<double>((static_cast<int>(settings_.repeat) + 1) % 3)});
            break;
        case Command::SetRepeat:
            settings_.repeat = static_cast<RepeatMode>(static_cast<int>(number));
            apply_settings();
            ui_.show_message(repeat_name(settings_.repeat));
            break;
        case Command::ToggleShuffle:
            settings_.shuffle = !settings_.shuffle;
            apply_settings();
            ui_.show_message(MessageText("Shuffle %s", on_off(settings_.shuffle)));
            break;
        case Command::AddFiles:
            open_file_dialog(FileDialog::Kind::MoreMedia);
            break;
        case Command::PlayItem:
            (void)play_item(static_cast<size_t>(number));
            break;
        case Command::RemoveItem:
            playlist_.remove(static_cast<size_t>(number));
            break;
        case Command::OpenPath:
            open_files({action.text});
            break;
        case Command::ClearHistory:
            history_.clear();
            save_history();
            ui_.show_message("Recent files cleared");
            break;
        case Command::RegisterFileTypes: {
            const bool ok = register_file_types(current_executable()).is_ok();
            ui_.show_message(ok ? "KoyukiPlay is now listed under \"Open with\""
                                : "Windows did not accept the change");
            break;
        }
        case Command::UnregisterFileTypes:
            (void)unregister_file_types();
            ui_.show_message("KoyukiPlay is no longer listed under \"Open with\"");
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
        case Command::ShowSound:
            ui_.open_panel(ui::Panel::Sound);
            break;
        case Command::ShowSettings:
            ui_.open_panel(ui::Panel::Settings);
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

void PlayerApp::change_audio_delay(int64_t delay_ns) {
    if (!session_.has_media()) {
        return;
    }
    session_.engine().set_audio_delay_ns(delay_ns);
    session_.resume_from_end();
    ui_.show_message(MessageText(
        "Sound %+d ms", static_cast<int>(session_.engine().stats().audio_delay_ns / 1'000'000)));
}

void PlayerApp::change_subtitle_delay(int64_t delay_ns) {
    if (!session_.has_media()) {
        return;
    }
    session_.engine().set_subtitle_delay_ns(delay_ns);
    ui_.show_message(
        MessageText("Subtitles %+d ms",
                    static_cast<int>(session_.engine().stats().subtitle_delay_ns / 1'000'000)));
}

void PlayerApp::change_zoom(double zoom) {
    zoom_ = std::round(std::clamp(zoom, 0.3, 4.0) * 10.0) / 10.0;
    ui_.show_message(MessageText("Zoom %d%%", static_cast<int>(zoom_ * 100.0 + 0.5)));
}

void PlayerApp::mark_repeat() {
    if (!session_.has_media()) {
        return;
    }
    session_.mark_repeat();
    const auto text = [this](int64_t time_ns) {
        return TimeText(time_ns - session_.media_info().start_ns);
    };
    if (session_.repeat_start_ns() == demux::kNoPtsNs) {
        ui_.show_message("The section no longer repeats");
    } else if (session_.repeat_end_ns() == demux::kNoPtsNs) {
        ui_.show_message(MessageText("Repeat from %s: press %s again at the end",
                                     text(session_.repeat_start_ns()).c_str(),
                                     settings_.keys.text(Command::RepeatSection).c_str()));
    } else {
        ui_.show_message(MessageText("Repeating %s to %s",
                                     text(session_.repeat_start_ns()).c_str(),
                                     text(session_.repeat_end_ns()).c_str()));
    }
}

std::filesystem::path PlayerApp::screenshot_folder() const {
    if (!settings_.screenshot_folder.empty()) {
        return path_from_utf8(settings_.screenshot_folder);
    }
    const char* pictures = SDL_GetUserFolder(SDL_FOLDER_PICTURES);
    return pictures != nullptr ? path_from_utf8(pictures) / "KoyukiPlay" : std::filesystem::path();
}

void PlayerApp::take_screenshot() {
    if (screenshot_.valid()) {
        return; // The last one is still being written.
    }
    const std::filesystem::path folder = screenshot_folder();
    auto picture = session_.has_media() ? renderer_.read_picture()
                                        : core::Error{core::ErrorCode::NotInitialized, ""};
    if (picture.is_err() || folder.empty()) {
        ui_.show_message("There is no picture to save");
        return;
    }
    gpu::RgbaImage image = std::move(picture).value();
    resize_width(image, display_width(image.width, sample_aspect_));
    if (settings_.screenshot_subtitles) {
        sub::SubtitleOverlay subtitles{};
        session_.engine().draw_subtitles(image.width, image.height, subtitles);
        draw_overlay(image, subtitles);
    }
    const int64_t time_ns =
        session_.engine().stats().position_ns - session_.media_info().start_ns;
    screenshot_ = std::async(
        std::launch::async,
        [folder, time_ns, name = session_.filename(), pixels = std::move(image)]() -> std::string {
            std::error_code ignored;
            std::filesystem::create_directories(folder, ignored);
            const std::filesystem::path path = screenshot_path(folder, name, time_ns);
            const bool ok =
                write_png(path_to_utf8(path), pixels.pixels, pixels.width, pixels.height).is_ok();
            return ok ? path_to_utf8(path.filename()) : std::string{};
        });
}

void PlayerApp::report_screenshot() {
    if (!screenshot_.valid() ||
        screenshot_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return;
    }
    const std::string name = screenshot_.get();
    ui_.show_message(name.empty() ? MessageText("The screenshot could not be saved")
                                  : MessageText("Saved %s", name.c_str()));
}

void PlayerApp::seek_by(int64_t delta_ns) {
    session_.seek_relative_ns(delta_ns);
    show_position();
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

void PlayerApp::allow_screen_saver(bool allow) {
    if (allow != screen_saver_allowed_) {
        screen_saver_allowed_ = allow;
        (void)(allow ? SDL_EnableScreenSaver() : SDL_DisableScreenSaver());
    }
}

} // namespace koyuki::app
