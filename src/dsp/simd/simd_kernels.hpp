#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace koyuki::dsp::simd {

enum class SimdBackend : uint8_t {
    Scalar = 0,
    Avx2 = 1,
};

struct CpuFeatures {
    bool sse42{false};
    bool avx2{false};
    bool fma{false};
};

// Runtime CPUID + OS XSAVE feature detection.
[[nodiscard]] CpuFeatures detect_cpu_features() noexcept;
[[nodiscard]] bool avx2_supported() noexcept;

// 8-band Structure-of-Arrays (SoA) biquad filter bank for parallel 8-lane AVX2 execution.
// Each band computes a peaking delta (H_k(x) - x); total output is x + sum_k(H_k(x) - x).
struct alignas(32) ParallelBiquad8State {
    std::array<float, 8> b0{1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    std::array<float, 8> b1{};
    std::array<float, 8> b2{};
    std::array<float, 8> a1{};
    std::array<float, 8> a2{};

    // Direct-Form II Transposed state per channel (left & right).
    std::array<float, 8> s1_l{};
    std::array<float, 8> s2_l{};
    std::array<float, 8> s1_r{};
    std::array<float, 8> s2_r{};

    void reset_state() noexcept {
        s1_l.fill(0.0f);
        s2_l.fill(0.0f);
        s1_r.fill(0.0f);
        s2_r.fill(0.0f);
    }
};

// Fraction of the limiter ceiling below which soft_limit() leaves samples untouched.
inline constexpr float kSoftLimitKneeRatio = 0.9f;

// Scalar reference kernels (mandatory baseline for numerical verification — PRD §10.4).
void apply_gain_scalar(float* samples, size_t count, float gain) noexcept;
// Multiplies frame i by start + i * step, the same for all of its channels.
void apply_gain_ramp_scalar(float* interleaved,
                            size_t frame_count,
                            size_t channels,
                            float start,
                            float step) noexcept;
void soft_limit_scalar(float* samples, size_t count, float drive, float ceiling) noexcept;
void parallel_biquad8_stereo_scalar(float* interleaved,
                                    size_t frame_count,
                                    ParallelBiquad8State& state) noexcept;

// AVX2 + FMA kernels (compiled with /arch:AVX2 or -mavx2 -mfma in simd_avx2.cpp).
void apply_gain_avx2(float* samples, size_t count, float gain) noexcept;
// Vectorized for stereo; other layouts use the scalar kernel.
void apply_gain_ramp_avx2(float* interleaved,
                          size_t frame_count,
                          size_t channels,
                          float start,
                          float step) noexcept;
void soft_limit_avx2(float* samples, size_t count, float drive, float ceiling) noexcept;
void parallel_biquad8_stereo_avx2(float* interleaved,
                                  size_t frame_count,
                                  ParallelBiquad8State& state) noexcept;

// Runtime-dispatched entry points (select AVX2 when supported, otherwise Scalar).
void apply_gain(float* samples, size_t count, float gain, SimdBackend backend) noexcept;
void apply_gain_ramp(float* interleaved,
                     size_t frame_count,
                     size_t channels,
                     float start,
                     float step,
                     SimdBackend backend) noexcept;
void soft_limit(float* samples,
                size_t count,
                float drive,
                float ceiling,
                SimdBackend backend) noexcept;
void parallel_biquad8_stereo(float* interleaved,
                             size_t frame_count,
                             ParallelBiquad8State& state,
                             SimdBackend backend) noexcept;

} // namespace koyuki::dsp::simd
