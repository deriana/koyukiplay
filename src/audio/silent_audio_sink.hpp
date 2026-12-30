#pragma once

#include "audio/audio_sink.hpp"

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

namespace koyuki::audio {

// Discards audio but calls the render callback in real time, so the audio-master clock keeps
// running on machines without an audio output device (headless servers, CI).
class SilentAudioSink final : public IAudioSink {
public:
    SilentAudioSink() noexcept = default;
    ~SilentAudioSink() noexcept override { close(); }

    [[nodiscard]] core::Result<void> open(AudioSpec spec,
                                          AudioRenderCallback callback,
                                          void* user_data) override {
        close();
        if (callback == nullptr || spec.sample_rate == 0 || spec.channels == 0 ||
            spec.period_frames == 0) {
            return core::Error{core::ErrorCode::InvalidArgument, "invalid audio spec"};
        }
        spec_ = spec;
        callback_ = callback;
        user_data_ = user_data;
        scratch_.assign(static_cast<size_t>(spec.period_frames) * spec.channels, 0.0f);
        return core::Result<void>::ok();
    }

    [[nodiscard]] core::Result<void> start() override {
        if (callback_ == nullptr) {
            return core::Error{core::ErrorCode::NotInitialized, "SilentAudioSink is not open"};
        }
        if (!running_.exchange(true, std::memory_order_acq_rel)) {
            thread_ = std::thread(&SilentAudioSink::run, this);
        }
        return core::Result<void>::ok();
    }

    void stop() noexcept override {
        running_.store(false, std::memory_order_release);
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    void close() noexcept override {
        stop();
        callback_ = nullptr;
        user_data_ = nullptr;
    }

    [[nodiscard]] bool is_running() const noexcept override {
        return running_.load(std::memory_order_acquire);
    }
    [[nodiscard]] AudioSpec spec() const noexcept override { return spec_; }
    [[nodiscard]] int64_t hardware_latency_ns() const noexcept override { return 0; }
    [[nodiscard]] std::string_view backend_name() const noexcept override { return "Silent"; }

private:
    void run() noexcept {
        using Clock = std::chrono::steady_clock;
        const auto period = std::chrono::nanoseconds(
            static_cast<int64_t>(spec_.period_frames) * 1'000'000'000LL / spec_.sample_rate);
        constexpr auto kMaxBacklog = std::chrono::milliseconds(200);

        auto next = Clock::now();
        while (running_.load(std::memory_order_acquire)) {
            callback_(scratch_.data(), spec_.period_frames, spec_.channels, user_data_);
            next += period;
            const auto now = Clock::now();
            if (now - next > kMaxBacklog) {
                next = now; // The machine slept or stalled; do not fast-forward to catch up.
            }
            std::this_thread::sleep_until(next);
        }
    }

    AudioSpec spec_{};
    AudioRenderCallback callback_{nullptr};
    void* user_data_{nullptr};
    std::vector<float> scratch_{};
    std::atomic<bool> running_{false};
    std::thread thread_{};
};

} // namespace koyuki::audio
