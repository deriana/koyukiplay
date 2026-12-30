#include "dsp/dsp_nodes.hpp"

#include <algorithm>
#include <cmath>

namespace koyuki::dsp {

namespace {

constexpr float kPi = 3.14159265358979323846f;

[[nodiscard]] inline float db_to_linear(float db) noexcept {
    return std::pow(10.0f, db * 0.05f);
}

[[nodiscard]] inline float linear_to_db(float lin) noexcept {
    return 20.0f * std::log10(std::max(lin, 1e-6f));
}

void write_band_to_bank(simd::ParallelBiquad8State& bank,
                        size_t lane,
                        const BiquadCoeffs& c) noexcept {
    bank.b0[lane] = c.b0;
    bank.b1[lane] = c.b1;
    bank.b2[lane] = c.b2;
    bank.a1[lane] = c.a1;
    bank.a2[lane] = c.a2;
}

} // namespace

BiquadCoeffs make_peaking_biquad(float sample_rate,
                                 float center_hz,
                                 float q,
                                 float gain_db) noexcept {
    if (sample_rate <= 0.0f || center_hz <= 0.0f || center_hz >= sample_rate * 0.49f ||
        std::abs(gain_db) < 1e-4f) {
        return BiquadCoeffs{};
    }

    const float a = std::pow(10.0f, gain_db * 0.025f);
    const float w0 = 2.0f * kPi * (center_hz / sample_rate);
    const float cos_w0 = std::cos(w0);
    const float sin_w0 = std::sin(w0);
    const float alpha = sin_w0 / (2.0f * std::max(q, 0.1f));

    const float b0 = 1.0f + alpha * a;
    const float b1 = -2.0f * cos_w0;
    const float b2 = 1.0f - alpha * a;
    const float a0 = 1.0f + alpha / a;
    const float a1 = -2.0f * cos_w0;
    const float a2 = 1.0f - alpha / a;

    const float inv_a0 = 1.0f / a0;
    return BiquadCoeffs{b0 * inv_a0, b1 * inv_a0, b2 * inv_a0, a1 * inv_a0, a2 * inv_a0};
}

// ---------------------------------------------------------------------------
// NightModeDrcNode
// ---------------------------------------------------------------------------
NightModeDrcNode::NightModeDrcNode(simd::SimdBackend backend) noexcept : backend_(backend) {}

void NightModeDrcNode::configure(float threshold_db,
                                 float ratio,
                                 float knee_db,
                                 float attack_ms,
                                 float release_ms,
                                 float makeup_db) noexcept {
    threshold_db_ = std::clamp(threshold_db, -48.0f, -1.0f);
    ratio_ = std::clamp(ratio, 1.0f, 20.0f);
    knee_db_ = std::clamp(knee_db, 0.0f, 24.0f);
    attack_ms_ = std::clamp(attack_ms, 0.5f, 200.0f);
    release_ms_ = std::clamp(release_ms, 10.0f, 2000.0f);
    makeup_gain_ = db_to_linear(std::clamp(makeup_db, -12.0f, 18.0f));
}

void NightModeDrcNode::process(AudioBufferView buffer) noexcept {
    if (!enabled_.load(std::memory_order_acquire) || buffer.interleaved == nullptr ||
        buffer.frame_count == 0 || buffer.channel_count == 0 || buffer.sample_rate == 0) {
        return;
    }

    const float sr = static_cast<float>(buffer.sample_rate);
    const float attack_coeff = std::exp(-1.0f / (attack_ms_ * 0.001f * sr));
    const float release_coeff = std::exp(-1.0f / (release_ms_ * 0.001f * sr));
    const float half_knee = knee_db_ * 0.5f;
    const float inv_ratio_minus_one = (1.0f / ratio_) - 1.0f;

    // Process in 64-frame micro-blocks: envelope updates smoothly at block rate while SIMD
    // applies the computed block gain across all interleaved samples.
    constexpr size_t kBlockFrames = 64;
    size_t frame_off = 0;
    while (frame_off < buffer.frame_count) {
        const size_t n_frames = std::min(kBlockFrames, buffer.frame_count - frame_off);
        const size_t n_samples = n_frames * buffer.channel_count;
        float* ptr = buffer.interleaved + frame_off * buffer.channel_count;

        float block_peak = 0.0f;
        for (size_t i = 0; i < n_samples; ++i) {
            const float s = ptr[i];
            if (std::isfinite(s)) {
                block_peak = std::max(block_peak, std::abs(s));
            }
        }

        const float block_coeff =
            block_peak > envelope_ ? std::pow(attack_coeff, static_cast<float>(n_frames))
                                   : std::pow(release_coeff, static_cast<float>(n_frames));
        envelope_ = block_peak + block_coeff * (envelope_ - block_peak);

        const float env_db = linear_to_db(envelope_);
        const float over_db = env_db - threshold_db_;

        float gain_red_db = 0.0f;
        if (knee_db_ > 0.0f && over_db > -half_knee && over_db < half_knee) {
            // Soft-knee quadratic transition
            const float t = over_db + half_knee;
            gain_red_db = inv_ratio_minus_one * (t * t) / (2.0f * knee_db_);
        } else if (over_db >= half_knee) {
            gain_red_db = over_db * inv_ratio_minus_one;
        }

        const float total_gain = db_to_linear(gain_red_db) * makeup_gain_;
        simd::apply_gain(ptr, n_samples, total_gain, backend_);
        frame_off += n_frames;
    }
}

void NightModeDrcNode::reset() noexcept {
    envelope_ = 0.0f;
}

// ---------------------------------------------------------------------------
// VoiceClarityNode
// ---------------------------------------------------------------------------
VoiceClarityNode::VoiceClarityNode(simd::SimdBackend backend) noexcept : backend_(backend) {}

void VoiceClarityNode::set_boost_db(float boost_db) noexcept {
    if (std::isfinite(boost_db)) {
        target_boost_db_.store(std::clamp(boost_db, -6.0f, 12.0f), std::memory_order_release);
    }
}

void VoiceClarityNode::update_coeffs(uint32_t sample_rate) noexcept {
    const float boost = target_boost_db_.load(std::memory_order_acquire);
    if (sample_rate == cached_sr_ && std::abs(boost - applied_boost_db_) < 1e-3f) {
        return;
    }
    cached_sr_ = sample_rate;
    applied_boost_db_ = boost;

    // 3-band vocal presence contour covering 300 Hz - 3.4 kHz inside the 8-lane SIMD bank.
    const float sr = static_cast<float>(sample_rate);
    write_band_to_bank(bank_, 0, make_peaking_biquad(sr, 450.0f, 1.0f, boost * 0.35f));
    write_band_to_bank(bank_, 1, make_peaking_biquad(sr, 1600.0f, 0.9f, boost));
    write_band_to_bank(bank_, 2, make_peaking_biquad(sr, 3000.0f, 1.1f, boost * 0.65f));
    for (size_t b = 3; b < 8; ++b) {
        write_band_to_bank(bank_, b, BiquadCoeffs{});
    }
}

void VoiceClarityNode::process(AudioBufferView buffer) noexcept {
    if (!enabled_.load(std::memory_order_acquire) || buffer.interleaved == nullptr ||
        buffer.frame_count == 0 || buffer.channel_count != 2 || buffer.sample_rate == 0) {
        return;
    }
    update_coeffs(buffer.sample_rate);
    simd::parallel_biquad8_stereo(buffer.interleaved, buffer.frame_count, bank_, backend_);
}

void VoiceClarityNode::reset() noexcept {
    bank_.reset_state();
}

// ---------------------------------------------------------------------------
// ParametricEqNode (10-band with parameter smoothing)
// ---------------------------------------------------------------------------
ParametricEqNode::ParametricEqNode(simd::SimdBackend backend) noexcept : backend_(backend) {
    for (auto& g : target_gains_db_) {
        g.store(0.0f, std::memory_order_relaxed);
    }
    smoothed_gains_db_.fill(0.0f);
}

void ParametricEqNode::set_band_gain_db(size_t band, float gain_db) noexcept {
    if (band >= kBandCount || !std::isfinite(gain_db)) {
        return;
    }
    target_gains_db_[band].store(std::clamp(gain_db, -12.0f, 12.0f), std::memory_order_release);
}

float ParametricEqNode::band_gain_db(size_t band) const noexcept {
    if (band >= kBandCount) {
        return 0.0f;
    }
    return target_gains_db_[band].load(std::memory_order_acquire);
}

void ParametricEqNode::sync_smoothed_coeffs(uint32_t sample_rate) noexcept {
    const bool sr_changed = (sample_rate != cached_sr_);
    cached_sr_ = sample_rate;
    const float sr = static_cast<float>(sample_rate);

    // One-pole per-callback smoothing avoids zipper clicks/pops when adjusting sliders live.
    constexpr float kSmoothAlpha = 0.25f;
    for (size_t b = 0; b < kBandCount; ++b) {
        const float target = target_gains_db_[b].load(std::memory_order_acquire);
        const float prev = smoothed_gains_db_[b];
        const float next =
            std::abs(target - prev) < 0.01f ? target : (prev + kSmoothAlpha * (target - prev));
        if (sr_changed || next != prev) {
            smoothed_gains_db_[b] = next;
            const BiquadCoeffs c = make_peaking_biquad(sr, kDefaultFreqs[b], 1.414f, next);
            if (b < 8) {
                write_band_to_bank(bank_lo_, b, c);
            } else {
                write_band_to_bank(bank_hi_, b - 8, c);
            }
        }
    }
    if (sr_changed) {
        for (size_t lane = 2; lane < 8; ++lane) {
            write_band_to_bank(bank_hi_, lane, BiquadCoeffs{});
        }
    }
}

void ParametricEqNode::process(AudioBufferView buffer) noexcept {
    if (!enabled_.load(std::memory_order_acquire) || buffer.interleaved == nullptr ||
        buffer.frame_count == 0 || buffer.channel_count != 2 || buffer.sample_rate == 0) {
        return;
    }
    sync_smoothed_coeffs(buffer.sample_rate);
    simd::parallel_biquad8_stereo(buffer.interleaved, buffer.frame_count, bank_lo_, backend_);
    simd::parallel_biquad8_stereo(buffer.interleaved, buffer.frame_count, bank_hi_, backend_);
}

void ParametricEqNode::reset() noexcept {
    bank_lo_.reset_state();
    bank_hi_.reset_state();
    for (size_t b = 0; b < kBandCount; ++b) {
        smoothed_gains_db_[b] = target_gains_db_[b].load(std::memory_order_acquire);
    }
    cached_sr_ = 0;
}

// ---------------------------------------------------------------------------
// VolumeNode
// ---------------------------------------------------------------------------
VolumeNode::VolumeNode(simd::SimdBackend backend) noexcept : backend_(backend) {}

void VolumeNode::set_gain(float gain) noexcept {
    if (std::isfinite(gain)) {
        target_gain_.store(std::clamp(gain, 0.0f, kMaxGain), std::memory_order_release);
    }
}

void VolumeNode::process(AudioBufferView buffer) noexcept {
    if (buffer.interleaved == nullptr || buffer.frame_count == 0 || buffer.channel_count == 0) {
        return;
    }
    const float target = target_gain_.load(std::memory_order_acquire);
    const size_t channels = buffer.channel_count;
    size_t ramped = 0;
    if (current_gain_ != target) {
        const size_t glide_frames = std::max<size_t>(buffer.sample_rate / 100U, 1U);
        const float step = (target - current_gain_) / static_cast<float>(glide_frames);
        ramped = std::min(glide_frames, buffer.frame_count);
        simd::apply_gain_ramp(
            buffer.interleaved, ramped, channels, current_gain_, step, backend_);
        // The rest of a glide longer than this buffer starts over from here, which slows its
        // tail a little and keeps the state down to one number.
        current_gain_ = ramped == glide_frames ? target
                                               : current_gain_ + step * static_cast<float>(ramped);
        if (std::abs(current_gain_ - target) < 1e-4f) {
            current_gain_ = target;
        }
    }
    if (ramped < buffer.frame_count && current_gain_ != 1.0f) {
        simd::apply_gain(buffer.interleaved + ramped * channels,
                         (buffer.frame_count - ramped) * channels,
                         current_gain_,
                         backend_);
    }
}

void VolumeNode::reset() noexcept {
    current_gain_ = target_gain_.load(std::memory_order_acquire);
}

// ---------------------------------------------------------------------------
// TruePeakLimiterNode
// ---------------------------------------------------------------------------
TruePeakLimiterNode::TruePeakLimiterNode(simd::SimdBackend backend) noexcept : backend_(backend) {}

void TruePeakLimiterNode::set_ceiling(float ceiling) noexcept {
    if (std::isfinite(ceiling)) {
        ceiling_.store(std::clamp(ceiling, 0.05f, 1.0f), std::memory_order_release);
    }
}

void TruePeakLimiterNode::set_drive(float drive) noexcept {
    if (std::isfinite(drive)) {
        drive_.store(std::clamp(drive, 0.25f, 4.0f), std::memory_order_release);
    }
}

void TruePeakLimiterNode::process(AudioBufferView buffer) noexcept {
    if (buffer.interleaved == nullptr || buffer.frame_count == 0 || buffer.channel_count == 0) {
        return;
    }
    const size_t total = buffer.frame_count * buffer.channel_count;
    simd::soft_limit(buffer.interleaved,
                     total,
                     drive_.load(std::memory_order_acquire),
                     ceiling_.load(std::memory_order_acquire),
                     backend_);
}

} // namespace koyuki::dsp
