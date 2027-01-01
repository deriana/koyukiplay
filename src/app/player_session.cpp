#include "app/player_session.hpp"

#include "app/utf8_path.hpp"
#include "core/logger.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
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
    skim_step_ns_ = 0;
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
    resume_after_skim_ = false;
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
    end_skimming();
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
        end_skimming();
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
        end_skimming();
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

void PlayerSession::start_skimming(int64_t step_ns) {
    if (!has_media() || scrubbing_ || step_ns == 0) {
        return;
    }
    if (!is_skimming()) {
        skim_target_ns_ = engine_.stats().position_ns;
        resume_after_skim_ = state_ != PlayerState::Paused;
        engine_.pause();
    }
    skim_step_ns_ = step_ns;
}

void PlayerSession::end_skimming() {
    if (!is_skimming()) {
        return;
    }
    skim_step_ns_ = 0;
    engine_.seek_ns(skim_target_ns_);
    if (resume_after_skim_) {
        engine_.play();
        state_ = PlayerState::Playing;
    }
}

void PlayerSession::skim() {
    // Ten steps a second can still be followed, and each waits for the picture of the one before.
    constexpr auto kStepTime = std::chrono::milliseconds(100);
    const auto now = std::chrono::steady_clock::now();
    if (engine_.is_seeking() || now - last_skim_step_ < kStepTime) {
        return;
    }
    last_skim_step_ = now;
    const demux::MediaInfo& media = media_info();
    int64_t target_ns = std::max(skim_target_ns_ + skim_step_ns_, media.start_ns);
    if (media.duration_ns > 0) {
        target_ns = std::min(target_ns, media.start_ns + media.duration_ns);
    }
    if (target_ns == skim_target_ns_) {
        return; // At the start or the end
    }
    skim_target_ns_ = target_ns;
    // Key frames are up to ten seconds apart, so smaller steps would show the same one again.
    constexpr int64_t kKeyFramesFromNs = 10000000000;
    engine_.seek_ns(target_ns,
                    std::abs(skim_step_ns_) >= kKeyFramesFromNs ? SeekPicture::KeyFrame
                                                                : SeekPicture::Exact);
}

void PlayerSession::update() {
    if (is_skimming()) {
        skim();
        return;
    }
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
