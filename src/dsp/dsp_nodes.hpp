#pragma once

#include "dsp/dsp_node.hpp"
#include "dsp/simd/simd_kernels.hpp"

#include <array>
#include <atomic>
#include <cstdint>

namespace koyuki::dsp {

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324) // padded due to alignas(32) AVX2 SIMD state alignment
#endif

struct BiquadCoeffs {
    float b0{1.0f};
    float b1{0.0f};
    float b2{0.0f};
    float a1{0.0f};
    float a2{0.0f};
};

// RBJ Audio EQ Cookbook peaking filter design (unit gain when gain_db == 0).
[[nodiscard]] BiquadCoeffs make_peaking_biquad(float sample_rate,
                                               float center_hz,
                                               float q,
                                               float gain_db) noexcept;

// 1. Night Mode Dynamic Range Compressor (envelope follower + soft-knee reduction + makeup gain).
class NightModeDrcNode final : public IDspNode {
public:
    explicit NightModeDrcNode(simd::SimdBackend backend = simd::SimdBackend::Avx2) noexcept;

    void set_enabled(bool enabled) noexcept { enabled_.store(enabled, std::memory_order_release); }
    [[nodiscard]] bool is_enabled() const noexcept {
        return enabled_.load(std::memory_order_acquire);
    }
    void set_backend(simd::SimdBackend backend) noexcept { backend_ = backend; }

    void configure(float threshold_db,
                   float ratio,
                   float knee_db,
                   float attack_ms,
                   float release_ms,
                   float makeup_db) noexcept;

    void process(AudioBufferView buffer) noexcept override;
    void reset() noexcept override;

private:
    std::atomic<bool> enabled_{false};
    simd::SimdBackend backend_{simd::SimdBackend::Avx2};

    float threshold_db_{-22.0f};
    float ratio_{4.0f};
    float knee_db_{6.0f};
    float attack_ms_{8.0f};
    float release_ms_{160.0f};
    float makeup_gain_{1.5848932f}; // +4.0 dB dialog lift for night viewing
    float envelope_{0.0f};
};

// 2. Voice Clarity Node: 300 Hz - 3.4 kHz vocal presence peaking/shelf boost.
class VoiceClarityNode final : public IDspNode {
public:
    explicit VoiceClarityNode(simd::SimdBackend backend = simd::SimdBackend::Avx2) noexcept;

    void set_enabled(bool enabled) noexcept { enabled_.store(enabled, std::memory_order_release); }
    [[nodiscard]] bool is_enabled() const noexcept {
        return enabled_.load(std::memory_order_acquire);
    }
    void set_boost_db(float boost_db) noexcept;
    void set_backend(simd::SimdBackend backend) noexcept { backend_ = backend; }

    void process(AudioBufferView buffer) noexcept override;
    void reset() noexcept override;

private:
    void update_coeffs(uint32_t sample_rate) noexcept;

    std::atomic<bool> enabled_{false};
    std::atomic<float> target_boost_db_{3.5f};
    simd::SimdBackend backend_{simd::SimdBackend::Avx2};

    uint32_t cached_sr_{0};
    float applied_boost_db_{-999.0f};
    simd::ParallelBiquad8State bank_{};
};

// 3. 10-Band Parametric EQ with parameter smoothing (anti click/pop) and parallel 8-lane AVX2.
class ParametricEqNode final : public IDspNode {
public:
    static constexpr size_t kBandCount = 10;
    static constexpr std::array<float, kBandCount> kDefaultFreqs = {
        31.25f, 62.5f, 125.0f, 250.0f, 500.0f, 1000.0f, 2000.0f, 4000.0f, 8000.0f, 16000.0f};

    explicit ParametricEqNode(simd::SimdBackend backend = simd::SimdBackend::Avx2) noexcept;

    void set_enabled(bool enabled) noexcept { enabled_.store(enabled, std::memory_order_release); }
    [[nodiscard]] bool is_enabled() const noexcept {
        return enabled_.load(std::memory_order_acquire);
    }
    void set_band_gain_db(size_t band, float gain_db) noexcept;
    [[nodiscard]] float band_gain_db(size_t band) const noexcept;
    void set_backend(simd::SimdBackend backend) noexcept { backend_ = backend; }

    void process(AudioBufferView buffer) noexcept override;
    void reset() noexcept override;

private:
    void sync_smoothed_coeffs(uint32_t sample_rate) noexcept;

    std::atomic<bool> enabled_{false};
    std::array<std::atomic<float>, kBandCount> target_gains_db_{};
    std::array<float, kBandCount> smoothed_gains_db_{};
    simd::SimdBackend backend_{simd::SimdBackend::Avx2};

    uint32_t cached_sr_{0};
    simd::ParallelBiquad8State bank_lo_{}; // Bands 0..7
    simd::ParallelBiquad8State bank_hi_{}; // Bands 8..9 (lanes 2..7 identity)
};

// 4. Playback volume. Changes glide over 10 ms, so neither a slider nor mute clicks.
class VolumeNode final : public IDspNode {
public:
    static constexpr float kMaxGain = 4.0f;

    explicit VolumeNode(simd::SimdBackend backend = simd::SimdBackend::Avx2) noexcept;

    // Linear amplitude; 1 leaves the signal unchanged.
    void set_gain(float gain) noexcept;
    void set_backend(simd::SimdBackend backend) noexcept { backend_ = backend; }

    void process(AudioBufferView buffer) noexcept override;
    void reset() noexcept override;

private:
    simd::SimdBackend backend_{simd::SimdBackend::Avx2};
    std::atomic<float> target_gain_{1.0f};
    float current_gain_{1.0f};
};

// 5. True-Peak Soft Limiter clamping output strictly to [-1.0f, +1.0f] with NaN/Inf guard.
class TruePeakLimiterNode final : public IDspNode {
public:
    explicit TruePeakLimiterNode(simd::SimdBackend backend = simd::SimdBackend::Avx2) noexcept;

    void set_ceiling(float ceiling) noexcept;
    void set_drive(float drive) noexcept;
    void set_backend(simd::SimdBackend backend) noexcept { backend_ = backend; }

    void process(AudioBufferView buffer) noexcept override;
    void reset() noexcept override {}

private:
    simd::SimdBackend backend_{simd::SimdBackend::Avx2};
    std::atomic<float> drive_{1.0f};
    std::atomic<float> ceiling_{0.99f};
};

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

} // namespace koyuki::dsp
