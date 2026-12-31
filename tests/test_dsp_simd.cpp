#include "dsp/dsp_chain.hpp"
#include "gpu/vulkan_renderer.hpp"

#include "anime_upscale_comp_spv.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <new>
#include <vector>

using koyuki::decode::ColorSpace;
using koyuki::decode::ColorTransfer;
using koyuki::decode::VideoFrame;
using koyuki::dsp::AudioBufferView;
using koyuki::dsp::DspChain;
using koyuki::dsp::ParametricEqNode;
using koyuki::dsp::simd::SimdBackend;
using koyuki::gpu::ShaderMode;
using koyuki::gpu::VulkanInitConfig;
using koyuki::gpu::VulkanRenderer;

namespace {

// Scoped heap-allocation counter to verify zero heap allocations inside DspChain::process().
std::atomic<bool> g_track_allocs{false};
std::atomic<uint64_t> g_alloc_count{0};

std::vector<float> make_test_stereo_signal(size_t frames, uint32_t sr) {
    std::vector<float> buf(frames * 2);
    for (size_t i = 0; i < frames; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(sr);
        const float l = 0.65f * std::sin(2.0f * 3.14159265f * 440.0f * t) +
                        0.45f * std::sin(2.0f * 3.14159265f * 1800.0f * t) +
                        0.25f * std::sin(2.0f * 3.14159265f * 7500.0f * t);
        const float r = 0.55f * std::cos(2.0f * 3.14159265f * 320.0f * t) +
                        0.50f * std::sin(2.0f * 3.14159265f * 2600.0f * t);
        buf[i * 2] = l;
        buf[i * 2 + 1] = r;
    }
    return buf;
}

} // namespace

#if !defined(__SANITIZE_ADDRESS__)
void* operator new(std::size_t size) {
    if (g_track_allocs.load(std::memory_order_relaxed)) {
        g_alloc_count.fetch_add(1, std::memory_order_relaxed);
    }
    if (void* p = std::malloc(size == 0 ? 1 : size); p != nullptr) {
        return p;
    }
    throw std::bad_alloc();
}

void operator delete(void* ptr) noexcept {
    std::free(ptr);
}

void operator delete(void* ptr, std::size_t) noexcept {
    std::free(ptr);
}
#endif

TEST_CASE("Volume changes glide, mute reaches silence, and both kernels agree", "[dsp][simd]") {
    using koyuki::dsp::VolumeNode;
    constexpr size_t kFrames = 333; // Neither a multiple of the vector size nor a whole glide
    constexpr uint32_t kSr = 48000;

    for (const uint32_t channels : {1U, 2U, 6U}) {
        VolumeNode scalar(SimdBackend::Scalar);
        VolumeNode avx2(SimdBackend::Avx2);
        float previous = 1.0f;
        for (const float gain : {1.0f, 0.25f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.9f, 1.9f}) {
            scalar.set_gain(gain);
            avx2.set_gain(gain);
            // A constant signal turns the output into the gain itself.
            std::vector<float> a(kFrames * channels, 1.0f);
            std::vector<float> b = a;
            scalar.process({a.data(), kFrames, channels, kSr});
            avx2.process({b.data(), kFrames, channels, kSr});
            for (size_t i = 0; i < a.size(); ++i) {
                REQUIRE(std::abs(a[i] - b[i]) < 1e-5f);
            }
            for (size_t f = 0; f < kFrames; ++f) {
                REQUIRE(std::abs(a[f * channels] - previous) < 0.005f);
                previous = a[f * channels];
            }
        }
        VolumeNode muted(SimdBackend::Avx2);
        muted.set_gain(0.0f);
        muted.reset();
        std::vector<float> a(kFrames * channels, 1.0f);
        muted.process({a.data(), kFrames, channels, kSr});
        REQUIRE(std::all_of(a.begin(), a.end(), [](float s) { return s == 0.0f; }));
        muted.set_gain(std::numeric_limits<float>::quiet_NaN());
        muted.process({a.data(), kFrames, channels, kSr});
        REQUIRE(a[0] == 0.0f);
    }
}

TEST_CASE("DSP SIMD AVX2 matches Scalar within < 1e-5 across full DspChain", "[phase4][dsp][simd]") {
    constexpr size_t kFrames = 2048;
    constexpr uint32_t kSr = 48000;

    std::vector<float> buf_scalar = make_test_stereo_signal(kFrames, kSr);
    std::vector<float> buf_avx2 = buf_scalar;

    auto configure_chain = [](DspChain& chain, SimdBackend backend) {
        chain.set_backend(backend);
        chain.set_night_mode(true);
        chain.set_voice_clarity(true);
        chain.set_eq_enabled(true);
        chain.set_eq_band_gain_db(0, 3.0f);
        chain.set_eq_band_gain_db(2, -2.5f);
        chain.set_eq_band_gain_db(5, 4.0f);
        chain.set_eq_band_gain_db(7, 2.0f);
        chain.set_eq_band_gain_db(9, -1.5f);
        chain.set_volume_gain(0.8f);
        chain.reset();
    };

    DspChain chain_scalar;
    DspChain chain_avx2;
    configure_chain(chain_scalar, SimdBackend::Scalar);
    configure_chain(chain_avx2, SimdBackend::Avx2);

    // Run multiple callback-sized blocks (480 frames = 10 ms) to test state carry & smoothing.
    size_t offset = 0;
    while (offset < kFrames) {
        const size_t n = std::min<size_t>(480, kFrames - offset);
        chain_scalar.process(AudioBufferView{buf_scalar.data() + offset * 2, n, 2, kSr});
        chain_avx2.process(AudioBufferView{buf_avx2.data() + offset * 2, n, 2, kSr});
        offset += n;
    }

    float max_diff = 0.0f;
    for (size_t i = 0; i < buf_scalar.size(); ++i) {
        REQUIRE(std::isfinite(buf_scalar[i]));
        REQUIRE(std::isfinite(buf_avx2[i]));
        REQUIRE(buf_avx2[i] >= -1.0f);
        REQUIRE(buf_avx2[i] <= 1.0f);
        max_diff = std::max(max_diff, std::abs(buf_scalar[i] - buf_avx2[i]));
    }

    REQUIRE(max_diff < 1e-5f);
}

TEST_CASE("TruePeakLimiter sanitizes NaN/Inf and enforces [-1.0, +1.0] bounds", "[phase4][dsp]") {
    std::vector<float> pathological = {
        0.0f,
        0.5f,
        -0.5f,
        25.0f,
        -42.0f,
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
        1000.0f,
        -1000.0f,
        0.99f,
        -0.99f,
    };

    for (SimdBackend backend : {SimdBackend::Scalar, SimdBackend::Avx2}) {
        std::vector<float> buf = pathological;
        DspChain chain;
        chain.set_backend(backend);
        chain.set_night_mode(true);
        chain.process(AudioBufferView{buf.data(), buf.size() / 2, 2, 48000});

        for (float s : buf) {
            REQUIRE(std::isfinite(s));
            REQUIRE(s >= -1.0f);
            REQUIRE(s <= 1.0f);
        }
    }
}

TEST_CASE("DspChain::process performs zero heap allocations on hot path", "[phase4][dsp][realtime]") {
    std::vector<float> buf = make_test_stereo_signal(480, 48000);
    DspChain chain;
    chain.set_night_mode(true);
    chain.set_voice_clarity(true);
    chain.set_eq_enabled(true);
    chain.set_eq_band_gain_db(4, 3.0f);

    // Warm up one block, then verify subsequent real-time callbacks perform 0 heap allocations.
    chain.process(AudioBufferView{buf.data(), 480, 2, 48000});

    g_alloc_count.store(0, std::memory_order_relaxed);
    g_track_allocs.store(true, std::memory_order_release);
    for (int i = 0; i < 100; ++i) {
        chain.process(AudioBufferView{buf.data(), 480, 2, 48000});
    }
    g_track_allocs.store(false, std::memory_order_release);

    REQUIRE(g_alloc_count.load(std::memory_order_relaxed) == 0);
}

TEST_CASE("GPU anime_upscale.comp (CAS & Anime4K 1080p->4K) runs < 2.0 ms/frame on Vulkan 1.3",
          "[phase4][gpu][upscale]") {
    REQUIRE(koyuki::gpu::shaders::anime_upscale_comp_spv.size() > 16);
    REQUIRE(koyuki::gpu::shaders::anime_upscale_comp_spv[0] == 0x07230203u);

    VulkanRenderer renderer;
    VulkanInitConfig cfg{};
    cfg.window = nullptr;
    if (renderer.initialize(cfg).is_err()) {
        SKIP("Headless Vulkan 1.3 GPU not accessible in this environment");
    }

    VideoFrame frame1080p{};
    frame1080p.ensure_nv12(1920, 1080);
    frame1080p.color_space = ColorSpace::BT709;
    frame1080p.color_transfer = ColorTransfer::SDR;
    std::fill(frame1080p.data.begin(), frame1080p.data.end(), static_cast<uint8_t>(128));

    // Warm up shader pipeline & image targets, then measure steady-state 1080p -> 1440p & 4K passes.
    REQUIRE(renderer.run_headless_upscale(frame1080p, 2560, 1440, ShaderMode::AnimeUpscale).is_ok());
    double best_1440p_ms = 1e9;
    for (int i = 0; i < 5; ++i) {
        REQUIRE(renderer.run_headless_upscale(frame1080p, 2560, 1440, ShaderMode::AnimeUpscale).is_ok());
        best_1440p_ms = std::min(best_1440p_ms, renderer.telemetry().upscale_pass_ms);
    }

    REQUIRE(renderer.run_headless_upscale(frame1080p, 3840, 2160, ShaderMode::AnimeUpscale).is_ok());
    double best_4k_ms = 1e9;
    for (int i = 0; i < 5; ++i) {
        REQUIRE(renderer.run_headless_upscale(frame1080p, 3840, 2160, ShaderMode::AnimeUpscale).is_ok());
        best_4k_ms = std::min(best_4k_ms, renderer.telemetry().upscale_pass_ms);
    }

    REQUIRE(renderer.run_headless_upscale(frame1080p, 1920, 1080, ShaderMode::Cas).is_ok());
    REQUIRE(renderer.telemetry().validation_errors == 0);
    // Mesa's Vulkan on the processor has to work too, but not that fast.
    if (renderer.telemetry().adapter_name.find("llvmpipe") == std::string::npos) {
        REQUIRE(best_1440p_ms < 2.0);
        REQUIRE(best_4k_ms < 2.0);
    }

    renderer.shutdown();
}
