#include "dsp/dsp_chain.hpp"

namespace koyuki::dsp {

DspChain::DspChain() noexcept
    : backend_(simd::avx2_supported() ? simd::SimdBackend::Avx2 : simd::SimdBackend::Scalar),
      night_mode_(backend_),
      voice_clarity_(backend_),
      eq_(backend_),
      volume_(backend_),
      limiter_(backend_) {}

void DspChain::set_backend(simd::SimdBackend backend) noexcept {
    backend_ = backend;
    night_mode_.set_backend(backend);
    voice_clarity_.set_backend(backend);
    eq_.set_backend(backend);
    volume_.set_backend(backend);
    limiter_.set_backend(backend);
}

void DspChain::process(AudioBufferView buffer) noexcept {
    night_mode_.process(buffer);
    voice_clarity_.process(buffer);
    eq_.process(buffer);
    volume_.process(buffer);
    limiter_.process(buffer);
}

void DspChain::reset() noexcept {
    night_mode_.reset();
    voice_clarity_.reset();
    eq_.reset();
    volume_.reset();
    limiter_.reset();
}

} // namespace koyuki::dsp
