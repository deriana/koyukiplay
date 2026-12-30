#include "dsp/simd/simd_kernels.hpp"

#include <algorithm>
#include <cmath>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <immintrin.h>
#include <intrin.h>
#elif (defined(__x86_64__) || defined(__i386__)) && (defined(__GNUC__) || defined(__clang__))
#include <cpuid.h>
#endif

namespace koyuki::dsp::simd {

CpuFeatures detect_cpu_features() noexcept {
    CpuFeatures f{};
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
    int regs[4]{0, 0, 0, 0};
    __cpuid(regs, 0);
    const int max_leaf = regs[0];
    if (max_leaf >= 1) {
        __cpuid(regs, 1);
        f.sse42 = (regs[2] & (1 << 20)) != 0;
        const bool osxsave = (regs[2] & (1 << 27)) != 0;
        const bool avx = (regs[2] & (1 << 28)) != 0;
        const bool fma = (regs[2] & (1 << 12)) != 0;

        if (osxsave && avx && max_leaf >= 7) {
            // Verify OS enabled XMM (bit 1) and YMM (bit 2) register state save/restore.
            const unsigned long long xcr0 = _xgetbv(0);
            if ((xcr0 & 0x6ULL) == 0x6ULL) {
                int ext[4]{0, 0, 0, 0};
                __cpuidex(ext, 7, 0);
                f.avx2 = (ext[1] & (1 << 5)) != 0;
                f.fma = fma;
            }
        }
    }
#elif (defined(__x86_64__) || defined(__i386__)) && (defined(__GNUC__) || defined(__clang__))
    unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
    if (__get_cpuid(1, &eax, &ebx, &ecx, &edx)) {
        f.sse42 = (ecx & (1u << 20)) != 0;
        const bool osxsave = (ecx & (1u << 27)) != 0;
        const bool avx = (ecx & (1u << 28)) != 0;
        const bool fma = (ecx & (1u << 12)) != 0;
        if (osxsave && avx) {
            unsigned int xcr0_lo = 0, xcr0_hi = 0;
            __asm__ volatile("xgetbv" : "=a"(xcr0_lo), "=d"(xcr0_hi) : "c"(0));
            if ((xcr0_lo & 0x6u) == 0x6u) {
                if (__get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx)) {
                    f.avx2 = (ebx & (1u << 5)) != 0;
                    f.fma = fma;
                }
            }
        }
    }
#endif
    return f;
}

bool avx2_supported() noexcept {
    static const bool kSupported = []() noexcept {
        const CpuFeatures f = detect_cpu_features();
        return f.avx2 && f.fma;
    }();
    return kSupported;
}

void apply_gain_scalar(float* samples, size_t count, float gain) noexcept {
    for (size_t i = 0; i < count; ++i) {
        samples[i] *= gain;
    }
}

void apply_gain_ramp_scalar(float* interleaved,
                            size_t frame_count,
                            size_t channels,
                            float start,
                            float step) noexcept {
    for (size_t i = 0; i < frame_count; ++i) {
        const float gain = start + static_cast<float>(i) * step;
        for (size_t c = 0; c < channels; ++c) {
            interleaved[i * channels + c] *= gain;
        }
    }
}

void soft_limit_scalar(float* samples, size_t count, float drive, float ceiling) noexcept {
    // Transparent up to the knee; above it the excess goes through the Padé [3/2] tanh
    // x*(27 + x^2) / (27 + 9*x^2), whose unit slope at 0 keeps the curve smooth at the knee.
    // Peaks saturate into [-ceiling, +ceiling] and NaN/Inf become 0.
    const float ceil_clamped = std::clamp(ceiling, 0.01f, 1.0f);
    const float knee = ceil_clamped * kSoftLimitKneeRatio;
    const float range = ceil_clamped - knee;
    const float inv_range = 1.0f / range;
    for (size_t i = 0; i < count; ++i) {
        const float raw = samples[i];
        if (!std::isfinite(raw)) {
            samples[i] = 0.0f;
            continue;
        }
        const float driven = raw * drive;
        const float mag = std::abs(driven);
        if (mag <= knee) {
            samples[i] = driven;
            continue;
        }
        const float x = std::min((mag - knee) * inv_range, 3.0f);
        const float x2 = x * x;
        const float shaped = (x * (27.0f + x2)) / (27.0f + 9.0f * x2);
        samples[i] = std::copysign(std::min(knee + range * shaped, ceil_clamped), driven);
    }
}

void parallel_biquad8_stereo_scalar(float* interleaved,
                                    size_t frame_count,
                                    ParallelBiquad8State& st) noexcept {
    for (size_t f = 0; f < frame_count; ++f) {
        const float xl = interleaved[f * 2];
        const float xr = interleaved[f * 2 + 1];

        float dl = 0.0f;
        float dr = 0.0f;
        for (size_t b = 0; b < 8; ++b) {
            const float yl = st.b0[b] * xl + st.s1_l[b];
            st.s1_l[b] = st.b1[b] * xl - st.a1[b] * yl + st.s2_l[b];
            st.s2_l[b] = st.b2[b] * xl - st.a2[b] * yl;
            dl += (yl - xl);

            const float yr = st.b0[b] * xr + st.s1_r[b];
            st.s1_r[b] = st.b1[b] * xr - st.a1[b] * yr + st.s2_r[b];
            st.s2_r[b] = st.b2[b] * xr - st.a2[b] * yr;
            dr += (yr - xr);
        }

        interleaved[f * 2] = xl + dl;
        interleaved[f * 2 + 1] = xr + dr;
    }
}

void apply_gain(float* samples, size_t count, float gain, SimdBackend backend) noexcept {
    if (backend == SimdBackend::Avx2 && avx2_supported()) {
        apply_gain_avx2(samples, count, gain);
    } else {
        apply_gain_scalar(samples, count, gain);
    }
}

void apply_gain_ramp(float* interleaved,
                     size_t frame_count,
                     size_t channels,
                     float start,
                     float step,
                     SimdBackend backend) noexcept {
    if (backend == SimdBackend::Avx2 && avx2_supported()) {
        apply_gain_ramp_avx2(interleaved, frame_count, channels, start, step);
    } else {
        apply_gain_ramp_scalar(interleaved, frame_count, channels, start, step);
    }
}

void soft_limit(float* samples,
                size_t count,
                float drive,
                float ceiling,
                SimdBackend backend) noexcept {
    if (backend == SimdBackend::Avx2 && avx2_supported()) {
        soft_limit_avx2(samples, count, drive, ceiling);
    } else {
        soft_limit_scalar(samples, count, drive, ceiling);
    }
}

void parallel_biquad8_stereo(float* interleaved,
                             size_t frame_count,
                             ParallelBiquad8State& state,
                             SimdBackend backend) noexcept {
    if (backend == SimdBackend::Avx2 && avx2_supported()) {
        parallel_biquad8_stereo_avx2(interleaved, frame_count, state);
    } else {
        parallel_biquad8_stereo_scalar(interleaved, frame_count, state);
    }
}

} // namespace koyuki::dsp::simd
