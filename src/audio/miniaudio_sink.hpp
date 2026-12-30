#pragma once

#include "audio/audio_sink.hpp"

#include <atomic>
#include <memory>

namespace koyuki::audio {

// Phase 1 bootstrap audio output backed by miniaudio behind IAudioSink.
class MiniaudioSink final : public IAudioSink {
public:
    MiniaudioSink() noexcept;
    ~MiniaudioSink() noexcept override;

    MiniaudioSink(const MiniaudioSink&) = delete;
    MiniaudioSink& operator=(const MiniaudioSink&) = delete;

    [[nodiscard]] core::Result<void> open(AudioSpec spec,
                                          AudioRenderCallback callback,
                                          void* user_data) override;
    [[nodiscard]] core::Result<void> start() override;
    void stop() noexcept override;
    void close() noexcept override;

    [[nodiscard]] bool is_running() const noexcept override {
        return running_.load(std::memory_order_acquire);
    }

    [[nodiscard]] AudioSpec spec() const noexcept override { return spec_; }
    [[nodiscard]] int64_t hardware_latency_ns() const noexcept override { return latency_ns_; }
    [[nodiscard]] std::string_view backend_name() const noexcept override { return "miniaudio"; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    AudioSpec spec_{};
    AudioRenderCallback callback_{nullptr};
    void* user_data_{nullptr};
    int64_t latency_ns_{0};
    std::atomic<bool> running_{false};
};

} // namespace koyuki::audio
