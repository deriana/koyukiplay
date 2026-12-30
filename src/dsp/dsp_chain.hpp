#pragma once

#include "dsp/dsp_nodes.hpp"

namespace koyuki::dsp {

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324) // padded due to alignas(32) AVX2 SIMD state alignment
#endif

// Fixed pre-allocated real-time DSP chain (zero heap alloc, zero mutex inside process()):
// NightModeDRC -> VoiceClarity -> 10-Band ParametricEQ -> Volume -> TruePeakLimiter.
class DspChain {
public:
    DspChain() noexcept;

    void process(AudioBufferView buffer) noexcept;
    void reset() noexcept;

    void set_night_mode(bool enabled) noexcept { night_mode_.set_enabled(enabled); }
    void toggle_night_mode() noexcept { night_mode_.set_enabled(!night_mode_.is_enabled()); }
    [[nodiscard]] bool night_mode_enabled() const noexcept { return night_mode_.is_enabled(); }

    void set_voice_clarity(bool enabled) noexcept { voice_clarity_.set_enabled(enabled); }
    [[nodiscard]] bool voice_clarity_enabled() const noexcept {
        return voice_clarity_.is_enabled();
    }

    void set_eq_enabled(bool enabled) noexcept { eq_.set_enabled(enabled); }
    [[nodiscard]] bool eq_enabled() const noexcept { return eq_.is_enabled(); }
    void set_eq_band_gain_db(size_t band, float gain_db) noexcept {
        eq_.set_band_gain_db(band, gain_db);
    }

    // Linear amplitude; 1 leaves the signal unchanged.
    void set_volume_gain(float gain) noexcept { volume_.set_gain(gain); }

    void set_backend(simd::SimdBackend backend) noexcept;
    [[nodiscard]] bool avx2_active() const noexcept {
        return backend_ == simd::SimdBackend::Avx2 && simd::avx2_supported();
    }

    [[nodiscard]] NightModeDrcNode& night_mode_node() noexcept { return night_mode_; }
    [[nodiscard]] VoiceClarityNode& voice_clarity_node() noexcept { return voice_clarity_; }
    [[nodiscard]] ParametricEqNode& eq_node() noexcept { return eq_; }
    [[nodiscard]] TruePeakLimiterNode& limiter_node() noexcept { return limiter_; }

private:
    simd::SimdBackend backend_{simd::SimdBackend::Avx2};
    NightModeDrcNode night_mode_;
    VoiceClarityNode voice_clarity_;
    ParametricEqNode eq_;
    VolumeNode volume_;
    TruePeakLimiterNode limiter_;
};

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

} // namespace koyuki::dsp
