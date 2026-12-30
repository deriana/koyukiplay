#include "app/player_session.hpp"

#include "app/utf8_path.hpp"
#include "core/logger.hpp"

#include <utility>

namespace koyuki::app {

namespace {

[[nodiscard]] std::string describe_open_error(const core::Error& error) {
    switch (error.code) {
        case core::ErrorCode::IoError:
            return "The file is missing or cannot be read.";
        case core::ErrorCode::Unsupported:
            return "There is no video or audio in this file that KoyukiPlay can play.";
        case core::ErrorCode::OutOfMemory:
            return "There is not enough memory to open this file.";
        default:
            return "The file is damaged or is not a video or audio file.";
    }
}

} // namespace

PlayerSession::PlayerSession(std::unique_ptr<audio::IAudioSink> audio_sink)
    : engine_(std::move(audio_sink)) {}

PlayerSession::~PlayerSession() noexcept {
    release_and_close();
}

void PlayerSession::release_and_close() {
    if (release_) {
        release_();
    }
    engine_.close();
    repeat_start_ns_ = demux::kNoPtsNs;
    repeat_end_ns_ = demux::kNoPtsNs;
    scrubbing_ = false;
    scrub_pending_ = false;
}

bool PlayerSession::open(std::string_view utf8_path) {
    std::string next_path(utf8_path); // `utf8_path` may point into path_.
    release_and_close();

    path_ = std::move(next_path);
    filename_ = utf8_filename(path_);
    error_message_.clear();

    if (auto res = engine_.open(path_, options_); res.is_err()) {
        core::Logger::warn("app", res.error().message);
        error_message_ = describe_open_error(res.error());
        state_ = PlayerState::Failed;
        return false;
    }
    state_ = PlayerState::Playing;
    return true;
}

void PlayerSession::stop() {
    release_and_close();
    state_ = PlayerState::Empty;
}

void PlayerSession::play() {
    switch (state_) {
        case PlayerState::Empty:
        case PlayerState::Failed:
            if (!path_.empty()) {
                (void)open(std::string(path_));
            }
            return;
        case PlayerState::Ended:
            engine_.seek_ns(media_info().start_ns);
            break;
        case PlayerState::Playing:
        case PlayerState::Paused:
            break;
    }
    engine_.play();
    state_ = PlayerState::Playing;
}

void PlayerSession::pause() {
    resume_after_scrub_ = false;
    if (state_ == PlayerState::Playing) {
        engine_.pause();
        state_ = PlayerState::Paused;
    }
}

void PlayerSession::toggle_pause() {
    if (state_ == PlayerState::Playing) {
        pause();
    } else {
        play();
    }
}

void PlayerSession::seek_ns(int64_t target_ns) {
    if (!has_media()) {
        return;
    }
    engine_.seek_ns(target_ns);
    resume_from_end();
}

void PlayerSession::resume_from_end() {
    if (state_ == PlayerState::Ended) {
        engine_.play();
        state_ = PlayerState::Playing;
    }
}

void PlayerSession::seek_relative_ns(int64_t delta_ns) {
    if (has_media()) {
        seek_ns(engine_.stats().position_ns + delta_ns);
    }
}

void PlayerSession::step(bool forward) {
    if (!has_media() || (forward && state_ == PlayerState::Ended)) {
        return;
    }
    pause();
    if (forward) {
        engine_.step_forward();
    } else {
        engine_.step_backward();
        state_ = PlayerState::Paused;
    }
}

void PlayerSession::mark_repeat() {
    if (!has_media()) {
        return;
    }
    const int64_t now_ns = engine_.stats().position_ns;
    constexpr int64_t kShortestNs = 200000000;
    if (repeat_start_ns_ == demux::kNoPtsNs) {
        repeat_start_ns_ = now_ns;
    } else if (repeat_end_ns_ != demux::kNoPtsNs) {
        repeat_start_ns_ = demux::kNoPtsNs;
        repeat_end_ns_ = demux::kNoPtsNs;
    } else if (now_ns >= repeat_start_ns_ + kShortestNs) {
        repeat_end_ns_ = now_ns;
        seek_ns(repeat_start_ns_);
    } else {
        repeat_start_ns_ = now_ns; // Went back before the start, so mark it again.
    }
}

void PlayerSession::scrub_ns(int64_t target_ns) {
    if (!has_media()) {
        return;
    }
    if (!scrubbing_) {
        scrubbing_ = true;
        resume_after_scrub_ = state_ != PlayerState::Paused;
        engine_.pause();
    }
    if (target_ns != scrub_target_ns_ || !scrub_pending_) {
        scrub_target_ns_ = target_ns;
        scrub_pending_ = true;
    }
}

void PlayerSession::end_scrub() {
    if (!scrubbing_) {
        return;
    }
    scrubbing_ = false;
    scrub_pending_ = false;
    engine_.seek_ns(scrub_target_ns_);
    if (resume_after_scrub_) {
        engine_.play();
        state_ = PlayerState::Playing;
    }
}

void PlayerSession::update() {
    if (scrubbing_) {
        if (scrub_pending_ && !engine_.is_seeking()) {
            scrub_pending_ = false;
            engine_.seek_ns(scrub_target_ns_);
        }
        return;
    }
    if (state_ == PlayerState::Playing && repeat_end_ns_ != demux::kNoPtsNs &&
        (engine_.is_eof() || engine_.stats().position_ns >= repeat_end_ns_)) {
        engine_.seek_ns(repeat_start_ns_);
        return;
    }
    if (state_ == PlayerState::Playing && engine_.is_eof()) {
        engine_.pause();
        state_ = PlayerState::Ended;
    }
}

} // namespace koyuki::app
