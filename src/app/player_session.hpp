#pragma once

#include "app/playback_engine.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace koyuki::app {

enum class PlayerState : uint8_t {
    Empty,   // Nothing is open
    Playing,
    Paused,
    Ended,   // The last picture stays on screen; play() starts over
    Failed,  // The last open() failed; see error_message()
};

// What the player is doing with the current file, independent of any window. Lives on the main
// thread and is the only owner of the PlaybackEngine.
class PlayerSession {
public:
    explicit PlayerSession(std::unique_ptr<audio::IAudioSink> audio_sink = nullptr);
    ~PlayerSession() noexcept;

    PlayerSession(const PlayerSession&) = delete;
    PlayerSession& operator=(const PlayerSession&) = delete;

    // Called before the engine closes a file. Every VideoFrame handle and every GPU import of its
    // textures has to be released there.
    void set_release_pictures(std::function<void()> callback) { release_ = std::move(callback); }
    void set_playback_options(const PlaybackOptions& options) noexcept { options_ = options; }

    // Replaces the current file and starts playing. On failure the state becomes Failed.
    bool open(std::string_view utf8_path);
    // Closes the file. play() opens it again.
    void stop();

    void play();
    void pause();
    void toggle_pause();
    void seek_ns(int64_t target_ns);
    void seek_relative_ns(int64_t delta_ns);
    // Pauses and moves on, or back, by a single picture.
    void step(bool forward);

    // Playing part of the file over and over: the first call marks the start, the second the end,
    // the third stops it.
    void mark_repeat();
    // Media time; kNoPtsNs while not marked.
    [[nodiscard]] int64_t repeat_start_ns() const noexcept { return repeat_start_ns_; }
    [[nodiscard]] int64_t repeat_end_ns() const noexcept { return repeat_end_ns_; }
    // Call after a seek that went straight to the engine: plays on if the end had been reached.
    void resume_from_end();

    // Dragging the seek bar: playback holds still and shows the picture under the pointer. A new
    // seek starts only after the previous picture has arrived, so the drag never falls behind.
    void scrub_ns(int64_t target_ns);
    void end_scrub();
    [[nodiscard]] bool is_scrubbing() const noexcept { return scrubbing_; }

    // Holding a seek key: moves on by `step_ns` again and again and shows a picture every time,
    // like a fast forward. May be called again to change the step.
    void start_skimming(int64_t step_ns);
    void end_skimming();
    [[nodiscard]] bool is_skimming() const noexcept { return skim_step_ns_ != 0; }

    // Call once per display refresh.
    void update();

    [[nodiscard]] PlayerState state() const noexcept { return state_; }
    // A file is open, so there is a picture or sound to control.
    [[nodiscard]] bool has_media() const noexcept {
        return state_ != PlayerState::Empty && state_ != PlayerState::Failed;
    }
    [[nodiscard]] const std::string& path() const noexcept { return path_; }
    [[nodiscard]] const std::string& filename() const noexcept { return filename_; }
    [[nodiscard]] const std::string& error_message() const noexcept { return error_message_; }
    [[nodiscard]] const demux::MediaInfo& media_info() const noexcept {
        return engine_.media_info();
    }
    [[nodiscard]] PlaybackEngine& engine() noexcept { return engine_; }
    [[nodiscard]] const PlaybackEngine& engine() const noexcept { return engine_; }

private:
    void release_and_close();
    void skim();

    PlaybackEngine engine_;
    PlaybackOptions options_{};
    std::function<void()> release_{};
    PlayerState state_{PlayerState::Empty};
    std::string path_{};
    std::string filename_{};
    std::string error_message_{};

    int64_t repeat_start_ns_{demux::kNoPtsNs};
    int64_t repeat_end_ns_{demux::kNoPtsNs};

    bool scrubbing_{false};
    bool resume_after_scrub_{false};
    int64_t scrub_target_ns_{0};
    bool scrub_pending_{false};

    int64_t skim_step_ns_{0};
    int64_t skim_target_ns_{0};
    bool resume_after_skim_{false};
    std::chrono::steady_clock::time_point last_skim_step_{};
};

} // namespace koyuki::app
