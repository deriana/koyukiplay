#pragma once

#include "core/result.hpp"

#include <cstddef>
#include <cstdint>

namespace koyuki::audio {

struct AudioSpec {
    uint32_t sample_rate{48000};
    uint32_t channels{2};
    uint32_t period_frames{480}; // 10 ms at 48 kHz
};

// Real-time audio callback contract: strictly noexcept, zero heap alloc, zero mutex.
using AudioRenderCallback = void (*)(float* interleaved_out,
                                     size_t frame_count,
                                     uint32_t channels,
                                     void* user_data) noexcept;

// Cross-platform audio output HAL (Phase 1 bootstrap via miniaudio; Phase 4 native WASAPI/PipeWire).
class IAudioSink {
public:
    virtual ~IAudioSink() = default;

    [[nodiscard]] virtual core::Result<void> open(AudioSpec spec,
                                                  AudioRenderCallback callback,
                                                  void* user_data) = 0;
    [[nodiscard]] virtual core::Result<void> start() = 0;
    virtual void stop() noexcept = 0;
    virtual void close() noexcept = 0;

    [[nodiscard]] virtual bool is_running() const noexcept = 0;
    [[nodiscard]] virtual AudioSpec spec() const noexcept = 0;
    [[nodiscard]] virtual int64_t hardware_latency_ns() const noexcept = 0;
};

} // namespace koyuki::audio
