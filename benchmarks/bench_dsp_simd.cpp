#include "dsp/dsp_nodes.hpp"
#include "dsp/simd/simd_kernels.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

template <typename Fn>
double measure_seconds(int iterations, Fn&& fn) {
    // Warm up caches
    fn();
    const auto t0 = Clock::now();
    for (int i = 0; i < iterations; ++i) {
        fn();
    }
    const auto t1 = Clock::now();
    return std::chrono::duration<double>(t1 - t0).count();
}

} // namespace

int main() {
    using namespace koyuki::dsp;

    const auto feats = simd::detect_cpu_features();
    std::printf("KoyukiPlay SIMD DSP Benchmark\n");
    std::printf("CPU Features: SSE4.2=%d  AVX2=%d  FMA=%d\n\n",
                feats.sse42 ? 1 : 0,
                feats.avx2 ? 1 : 0,
                feats.fma ? 1 : 0);

    constexpr size_t kFrames = 65536;
    constexpr size_t kSamples = kFrames * 2;
    constexpr int kLimiterIters = 800;
    constexpr int kEqIters = 400;

    std::vector<float> src(kSamples);
    for (size_t i = 0; i < kSamples; ++i) {
        src[i] = 0.8f * std::sin(static_cast<float>(i) * 0.013f);
    }

    // 1. Soft Limiter (TruePeakLimiter kernel)
    std::vector<float> buf = src;
    const double lim_scalar_s = measure_seconds(kLimiterIters, [&]() {
        simd::soft_limit_scalar(buf.data(), buf.size(), 1.25f, 0.99f);
    });
    buf = src;
    const double lim_avx2_s = measure_seconds(kLimiterIters, [&]() {
        simd::soft_limit_avx2(buf.data(), buf.size(), 1.25f, 0.99f);
    });
    const double lim_total_msamples =
        (static_cast<double>(kSamples) * static_cast<double>(kLimiterIters)) / 1e6;
    const double lim_speedup = lim_scalar_s / (lim_avx2_s > 0.0 ? lim_avx2_s : 1e-9);

    std::printf("[TruePeakLimiter]\n");
    std::printf("  Scalar : %8.2f MSamples/s (%.3f s)\n",
                lim_total_msamples / lim_scalar_s,
                lim_scalar_s);
    std::printf("  AVX2   : %8.2f MSamples/s (%.3f s)\n",
                lim_total_msamples / lim_avx2_s,
                lim_avx2_s);
    std::printf("  Speedup: %.2fx\n\n", lim_speedup);

    // 2. 8-Band Parallel Parametric EQ kernel
    simd::ParallelBiquad8State eq_state{};
    for (size_t b = 0; b < 8; ++b) {
        const auto c = make_peaking_biquad(
            48000.0f, ParametricEqNode::kDefaultFreqs[b], 1.414f, (b % 2 == 0) ? 3.0f : -2.5f);
        eq_state.b0[b] = c.b0;
        eq_state.b1[b] = c.b1;
        eq_state.b2[b] = c.b2;
        eq_state.a1[b] = c.a1;
        eq_state.a2[b] = c.a2;
    }

    buf = src;
    eq_state.reset_state();
    const double eq_scalar_s = measure_seconds(kEqIters, [&]() {
        simd::parallel_biquad8_stereo_scalar(buf.data(), kFrames, eq_state);
    });
    buf = src;
    eq_state.reset_state();
    const double eq_avx2_s = measure_seconds(kEqIters, [&]() {
        simd::parallel_biquad8_stereo_avx2(buf.data(), kFrames, eq_state);
    });
    const double eq_total_msamples =
        (static_cast<double>(kSamples) * static_cast<double>(kEqIters)) / 1e6;
    const double eq_speedup = eq_scalar_s / (eq_avx2_s > 0.0 ? eq_avx2_s : 1e-9);

    std::printf("[8-Band Parallel Biquad EQ]\n");
    std::printf("  Scalar : %8.2f MSamples/s (%.3f s)\n",
                eq_total_msamples / eq_scalar_s,
                eq_scalar_s);
    std::printf("  AVX2   : %8.2f MSamples/s (%.3f s)\n",
                eq_total_msamples / eq_avx2_s,
                eq_avx2_s);
    std::printf("  Speedup: %.2fx\n", eq_speedup);

    return 0;
}
