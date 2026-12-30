#include "dsp/simd/simd_kernels.hpp"

#include <algorithm>
#include <limits>

#if defined(__AVX2__) || (defined(_MSC_VER) && defined(__AVX2__))
#include <immintrin.h>
#define KOYUKI_COMPILED_WITH_AVX2 1
#else
#define KOYUKI_COMPILED_WITH_AVX2 0
#endif

namespace koyuki::dsp::simd {

#if KOYUKI_COMPILED_WITH_AVX2

namespace {

[[nodiscard]] inline float hsum256_ps(__m256 v) noexcept {
    const __m128 lo = _mm256_castps256_ps128(v);
    const __m128 hi = _mm256_extractf128_ps(v, 1);
    __m128 s = _mm_add_ps(lo, hi);
    __m128 shuf = _mm_movehdup_ps(s);
    s = _mm_add_ps(s, shuf);
    shuf = _mm_movehl_ps(shuf, s);
    s = _mm_add_ss(s, shuf);
    return _mm_cvtss_f32(s);
}

} // namespace

void apply_gain_avx2(float* samples, size_t count, float gain) noexcept {
    const __m256 vg = _mm256_set1_ps(gain);
    size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        const __m256 x = _mm256_loadu_ps(samples + i);
        _mm256_storeu_ps(samples + i, _mm256_mul_ps(x, vg));
    }
    if (i < count) {
        apply_gain_scalar(samples + i, count - i, gain);
    }
}

void apply_gain_ramp_avx2(float* interleaved,
                          size_t frame_count,
                          size_t channels,
                          float start,
                          float step) noexcept {
    size_t i = 0;
    if (channels == 2) {
        const __m256 v_start = _mm256_set1_ps(start);
        const __m256 v_step = _mm256_set1_ps(step);
        const __m256 v_four = _mm256_set1_ps(4.0f);
        __m256 index = _mm256_setr_ps(0.0f, 0.0f, 1.0f, 1.0f, 2.0f, 2.0f, 3.0f, 3.0f);
        for (; i + 4 <= frame_count; i += 4) {
            const __m256 gain = _mm256_fmadd_ps(index, v_step, v_start);
            const __m256 x = _mm256_loadu_ps(interleaved + i * 2);
            _mm256_storeu_ps(interleaved + i * 2, _mm256_mul_ps(x, gain));
            index = _mm256_add_ps(index, v_four);
        }
    }
    apply_gain_ramp_scalar(interleaved + i * channels,
                           frame_count - i,
                           channels,
                           start + static_cast<float>(i) * step,
                           step);
}

void soft_limit_avx2(float* samples, size_t count, float drive, float ceiling) noexcept {
    const float ceil_clamped = std::clamp(ceiling, 0.01f, 1.0f);
    const float knee = ceil_clamped * kSoftLimitKneeRatio;
    const float range = ceil_clamped - knee;

    const __m256 v_drive = _mm256_set1_ps(drive);
    const __m256 v_ceil = _mm256_set1_ps(ceil_clamped);
    const __m256 v_knee = _mm256_set1_ps(knee);
    const __m256 v_range = _mm256_set1_ps(range);
    const __m256 v_inv_range = _mm256_set1_ps(1.0f / range);
    const __m256 v_pos3 = _mm256_set1_ps(3.0f);
    const __m256 v_27 = _mm256_set1_ps(27.0f);
    const __m256 v_9 = _mm256_set1_ps(9.0f);
    const __m256 v_inf = _mm256_set1_ps(std::numeric_limits<float>::infinity());
    const __m256 v_abs_mask = _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF));

    size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        const __m256 raw = _mm256_loadu_ps(samples + i);

        // Zero out NaN and +/-Inf lanes before shaping (abs(raw) < +Inf is true iff finite).
        const __m256 abs_raw = _mm256_and_ps(raw, v_abs_mask);
        const __m256 finite_mask = _mm256_cmp_ps(abs_raw, v_inf, _CMP_LT_OQ);
        const __m256 safe_raw = _mm256_and_ps(raw, finite_mask);

        const __m256 driven = _mm256_mul_ps(safe_raw, v_drive);
        const __m256 mag = _mm256_and_ps(driven, v_abs_mask);
        const __m256 over_knee = _mm256_cmp_ps(mag, v_knee, _CMP_GT_OQ);
        const __m256 x = _mm256_min_ps(
            v_pos3, _mm256_mul_ps(_mm256_sub_ps(mag, v_knee), v_inv_range));
        const __m256 x2 = _mm256_mul_ps(x, x);

        const __m256 num = _mm256_mul_ps(x, _mm256_add_ps(v_27, x2));
        const __m256 den = _mm256_fmadd_ps(v_9, x2, v_27);
        const __m256 limited_mag = _mm256_min_ps(
            v_ceil, _mm256_fmadd_ps(v_range, _mm256_div_ps(num, den), v_knee));
        const __m256 limited = _mm256_or_ps(limited_mag, _mm256_andnot_ps(v_abs_mask, driven));

        _mm256_storeu_ps(samples + i, _mm256_blendv_ps(driven, limited, over_knee));
    }

    if (i < count) {
        soft_limit_scalar(samples + i, count - i, drive, ceiling);
    }
}

void parallel_biquad8_stereo_avx2(float* interleaved,
                                  size_t frame_count,
                                  ParallelBiquad8State& st) noexcept {
    const __m256 b0 = _mm256_load_ps(st.b0.data());
    const __m256 b1 = _mm256_load_ps(st.b1.data());
    const __m256 b2 = _mm256_load_ps(st.b2.data());
    const __m256 a1 = _mm256_load_ps(st.a1.data());
    const __m256 a2 = _mm256_load_ps(st.a2.data());

    __m256 s1l = _mm256_load_ps(st.s1_l.data());
    __m256 s2l = _mm256_load_ps(st.s2_l.data());
    __m256 s1r = _mm256_load_ps(st.s1_r.data());
    __m256 s2r = _mm256_load_ps(st.s2_r.data());

    for (size_t f = 0; f < frame_count; ++f) {
        const float xl_s = interleaved[f * 2];
        const float xr_s = interleaved[f * 2 + 1];

        // Match scalar IEEE-754 mul+add/sub rounding to keep high-Q low-frequency IIR poles
        // within < 1e-5 parity across thousands of samples (avoiding FMA rounding divergence).
        const __m256 xl = _mm256_set1_ps(xl_s);
        const __m256 yl = _mm256_add_ps(_mm256_mul_ps(b0, xl), s1l);
        s1l = _mm256_add_ps(_mm256_sub_ps(_mm256_mul_ps(b1, xl), _mm256_mul_ps(a1, yl)), s2l);
        s2l = _mm256_sub_ps(_mm256_mul_ps(b2, xl), _mm256_mul_ps(a2, yl));
        const __m256 dl = _mm256_sub_ps(yl, xl);

        const __m256 xr = _mm256_set1_ps(xr_s);
        const __m256 yr = _mm256_add_ps(_mm256_mul_ps(b0, xr), s1r);
        s1r = _mm256_add_ps(_mm256_sub_ps(_mm256_mul_ps(b1, xr), _mm256_mul_ps(a1, yr)), s2r);
        s2r = _mm256_sub_ps(_mm256_mul_ps(b2, xr), _mm256_mul_ps(a2, yr));
        const __m256 dr = _mm256_sub_ps(yr, xr);

        interleaved[f * 2] = xl_s + hsum256_ps(dl);
        interleaved[f * 2 + 1] = xr_s + hsum256_ps(dr);
    }

    _mm256_store_ps(st.s1_l.data(), s1l);
    _mm256_store_ps(st.s2_l.data(), s2l);
    _mm256_store_ps(st.s1_r.data(), s1r);
    _mm256_store_ps(st.s2_r.data(), s2r);
}

#else

void apply_gain_avx2(float* samples, size_t count, float gain) noexcept {
    apply_gain_scalar(samples, count, gain);
}

void apply_gain_ramp_avx2(float* interleaved,
                          size_t frame_count,
                          size_t channels,
                          float start,
                          float step) noexcept {
    apply_gain_ramp_scalar(interleaved, frame_count, channels, start, step);
}

void soft_limit_avx2(float* samples, size_t count, float drive, float ceiling) noexcept {
    soft_limit_scalar(samples, count, drive, ceiling);
}

void parallel_biquad8_stereo_avx2(float* interleaved,
                                  size_t frame_count,
                                  ParallelBiquad8State& st) noexcept {
    parallel_biquad8_stereo_scalar(interleaved, frame_count, st);
}

#endif

} // namespace koyuki::dsp::simd
