#pragma once

#include <cstddef>
#include <cstdint>

namespace koyuki::dsp {

// Non-owning real-time audio buffer view (PRD §6.2).
struct AudioBufferView {
    float* interleaved{nullptr};
    size_t frame_count{0};
    uint32_t channel_count{2};
    uint32_t sample_rate{48000};
};

// Real-time audio DSP node contract (PRD §6.2).
// Implementations MUST be noexcept, zero-allocation, and lock-free inside process().
class IDspNode {
public:
    virtual ~IDspNode() = default;
    virtual void process(AudioBufferView buffer) noexcept = 0;
    virtual void reset() noexcept = 0;
};

} // namespace koyuki::dsp
