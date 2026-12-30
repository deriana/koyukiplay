#pragma once

#include "audio/audio_sink.hpp"

#include <atomic>
#include <vector>

namespace koyuki::audio {

// Deterministic headless IAudioSink for automated CI/ASan tests without OS audio hardware.
class NullAudioSink final : public IAudioSink {
public:
    NullAudioSink() noexcept = default;
    ~NullAudioSink() noexcept override { close(); }

    [[nodiscard]] core::Result<void> open(AudioSpec spec,
                                          AudioRenderCallback callback,
                                          void* user_data) override {
        if (callback == nullptr || spec.sample_rate == 0 || spec.channels == 0) {
            return core::Error{core::ErrorCode::InvalidArgument, "invalid audio spec"};
        }
        spec_ = spec;
        callback_ = callback;
        user_data_ = user_data;
        scratch_.resize(static_cast<size_t>(spec_.period_frames) *
                        static_cast<size_t>(spec_.channels));
        open_ = true;
        return core::Result<void>::ok();
    }

    [[nodiscard]] core::Result<void> start() override {
        if (!open_) {
            return core::Error{core::ErrorCode::NotInitialized, "NullAudioSink is not open"};
        }
        running_.store(true, std::memory_order_release);
        return core::Result<void>::ok();
    }

    void stop() noexcept override { running_.store(false, std::memory_order_release); }

    void close() noexcept override {
        stop();
        open_ = false;
        callback_ = nullptr;
        user_data_ = nullptr;
    }

    [[nodiscard]] bool is_running() const noexcept override {
        return running_.load(std::memory_order_acquire);
    }

    [[nodiscard]] AudioSpec spec() const noexcept override { return spec_; }
    [[nodiscard]] int64_t hardware_latency_ns() const noexcept override { return 0; }
    [[nodiscard]] std::string_view backend_name() const noexcept override { return "NullAudio"; }

    // Drives one simulated audio callback block of `frames` frames.
    void pump_frames(size_t frames) noexcept {
        if (!running_.load(std::memory_order_acquire) || callback_ == nullptr || frames == 0) {
            return;
        }
        const size_t needed = frames * static_cast<size_t>(spec_.channels);
        if (scratch_.size() < needed) {
            return;
        }
        callback_(scratch_.data(), frames, spec_.channels, user_data_);
    }

private:
    AudioSpec spec_{};
    AudioRenderCallback callback_{nullptr};
    void* user_data_{nullptr};
    std::vector<float> scratch_{};
    bool open_{false};
    std::atomic<bool> running_{false};
};

} // namespace koyuki::audio
