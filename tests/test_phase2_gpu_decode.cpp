#include "app/playback_engine.hpp"
#include "audio/null_audio_sink.hpp"
#include "decode/hw_context.hpp"
#include "decode/video_decoder.hpp"
#include "demux/media_source.hpp"
#include "gpu/vulkan_renderer.hpp"

#include "present_frag_spv.hpp"
#include "present_vert_spv.hpp"
#include "yuv_to_rgb_comp_spv.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <memory>
#include <thread>

using koyuki::app::PlaybackEngine;
using koyuki::app::PlaybackOptions;
using koyuki::audio::NullAudioSink;
using koyuki::decode::ColorSpace;
using koyuki::decode::ColorTransfer;
using koyuki::decode::DecodeStatus;
using koyuki::decode::HwContext;
using koyuki::decode::PixelFormat;
using koyuki::decode::VideoDecoder;
using koyuki::decode::VideoFrame;
using koyuki::demux::MediaSource;
using koyuki::gpu::VulkanInitConfig;
using koyuki::gpu::VulkanRenderer;

namespace {

std::filesystem::path hevc_10bit_mkv() {
    return std::filesystem::path(KOYUKI_TEST_MEDIA_DIR) / "phase2_hevc_10bit_p010.mkv";
}

std::filesystem::path h264_hi10p_mkv() {
    return std::filesystem::path(KOYUKI_TEST_MEDIA_DIR) / "phase2_h264_hi10p.mkv";
}

bool wait_for_preroll(const PlaybackEngine& engine, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto st = engine.stats();
        if (st.video_queue_fill > 0 && st.audio_ring_fill_pct > 0) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

} // namespace

TEST_CASE("Compiled Vulkan 1.3 SPIR-V shaders have valid headers", "[phase2][shaders]") {
    constexpr uint32_t kSpirvMagic = 0x07230203u;
    REQUIRE(koyuki::gpu::shaders::yuv_to_rgb_comp_spv.size() > 16);
    REQUIRE(koyuki::gpu::shaders::yuv_to_rgb_comp_spv[0] == kSpirvMagic);

    REQUIRE(koyuki::gpu::shaders::present_vert_spv.size() > 16);
    REQUIRE(koyuki::gpu::shaders::present_vert_spv[0] == kSpirvMagic);

    REQUIRE(koyuki::gpu::shaders::present_frag_spv.size() > 16);
    REQUIRE(koyuki::gpu::shaders::present_frag_spv[0] == kSpirvMagic);
}

TEST_CASE("H.264 10-bit (Hi10P) falls back automatically to multi-thread SW 10-bit YUV420P10",
          "[phase2][hi10p]") {
    const auto mkv_path = h264_hi10p_mkv();
    if (!std::filesystem::exists(mkv_path)) {
        SKIP("Local Hi10P test clip not generated at " << mkv_path.string());
    }

    auto sink = std::make_unique<NullAudioSink>();
    NullAudioSink* raw_sink = sink.get();

    PlaybackEngine engine(std::move(sink));
    PlaybackOptions opts{};
    opts.enable_hw_decode = true;
    opts.prefer_zero_copy = true;

    auto open_res = engine.open(mkv_path.string(), opts);
    REQUIRE(open_res.is_ok());
    REQUIRE(open_res.value().width == 1920);
    REQUIRE(open_res.value().height == 1080);
    REQUIRE(wait_for_preroll(engine, std::chrono::seconds(4)));

    int frames = 0;
    double max_abs_drift_ms = 0.0;
    bool saw_yuv420p10 = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);

    while (frames < 16 && std::chrono::steady_clock::now() < deadline) {
        raw_sink->pump_frames(240);
        if (auto frame = engine.poll_video_frame()) {
            REQUIRE(frame->width == 1920);
            REQUIRE(frame->height == 1080);
            REQUIRE_FALSE(frame->hw_decoded);
            if (frame->format == PixelFormat::YUV420P10) {
                saw_yuv420p10 = true;
            }
            max_abs_drift_ms = std::max(max_abs_drift_ms, std::abs(engine.stats().av_drift_ms));
            ++frames;
        }
        // As long as the sound above lasts: decoding without a GPU cannot run ahead of real time.
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    REQUIRE(frames >= 12);
    REQUIRE(saw_yuv420p10);
    REQUIRE_FALSE(engine.stats().hw_decode_active);
    REQUIRE(max_abs_drift_ms <= 15.0);
    REQUIRE(engine.stats().dropped_frames == 0);

    engine.close();
}

TEST_CASE("HEVC 10-bit HDR (P010 / YUV420P10) decodes with BT.2020 PQ metadata and < 15ms drift",
          "[phase2][hevc10]") {
    const auto mkv_path = hevc_10bit_mkv();
    if (!std::filesystem::exists(mkv_path)) {
        SKIP("Local HEVC 10-bit test clip not generated at " << mkv_path.string());
    }

    auto sink = std::make_unique<NullAudioSink>();
    NullAudioSink* raw_sink = sink.get();

    PlaybackEngine engine(std::move(sink));
    PlaybackOptions opts{};
    opts.enable_hw_decode = true;
    opts.prefer_zero_copy = false; // Allow inspecting transferred P010 / SW 10-bit planes cleanly

    auto open_res = engine.open(mkv_path.string(), opts);
    REQUIRE(open_res.is_ok());
    REQUIRE(open_res.value().width == 1920);
    REQUIRE(open_res.value().height == 1080);
    REQUIRE(wait_for_preroll(engine, std::chrono::seconds(4)));

    int frames = 0;
    double max_abs_drift_ms = 0.0;
    bool saw_10bit = false;
    bool saw_bt2020 = false;
    bool saw_pq = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);

    while (frames < 16 && std::chrono::steady_clock::now() < deadline) {
        raw_sink->pump_frames(240);
        if (auto frame = engine.poll_video_frame()) {
            REQUIRE(frame->width == 1920);
            REQUIRE(frame->height == 1080);
            if (frame->format == PixelFormat::P010 || frame->format == PixelFormat::YUV420P10 ||
                (frame->format == PixelFormat::D3D11Shared &&
                 frame->hw_surface_format == PixelFormat::P010)) {
                saw_10bit = true;
            }
            if (frame->color_space == ColorSpace::BT2020) {
                saw_bt2020 = true;
            }
            if (frame->color_transfer == ColorTransfer::PQ) {
                saw_pq = true;
            }
            max_abs_drift_ms = std::max(max_abs_drift_ms, std::abs(engine.stats().av_drift_ms));
            ++frames;
        }
        // As long as the sound above lasts: decoding without a GPU cannot run ahead of real time.
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    REQUIRE(frames >= 12);
    REQUIRE(saw_10bit);
    REQUIRE(saw_bt2020);
    REQUIRE(saw_pq);
    REQUIRE(max_abs_drift_ms <= 15.0);
    REQUIRE(engine.stats().dropped_frames == 0);

    engine.close();
}

TEST_CASE("Vulkan 1.3 headless yuv_to_rgb compute pass handles NV12, P010 HDR, and Hi10P",
          "[phase2][vulkan]") {
    VulkanRenderer renderer;
    VulkanInitConfig cfg{};
    cfg.window = nullptr; // Headless compute-only verification

    auto init_res = renderer.initialize(cfg);
    if (init_res.is_err()) {
        SKIP("Headless Vulkan 1.3 GPU not accessible in this environment: "
             << init_res.error().message);
    }

    REQUIRE(renderer.is_initialized());

    // 1. NV12 BT.709 SDR
    VideoFrame nv12{};
    nv12.ensure_nv12(320, 180);
    nv12.color_space = ColorSpace::BT709;
    nv12.color_transfer = ColorTransfer::SDR;
    std::fill(nv12.data.begin(), nv12.data.end(), static_cast<uint8_t>(128));
    REQUIRE(renderer.run_headless_convert(nv12).is_ok());

    // 2. P010 BT.2020 HDR10 (PQ)
    VideoFrame p010{};
    p010.ensure_p010(320, 180);
    p010.color_space = ColorSpace::BT2020;
    p010.color_transfer = ColorTransfer::PQ;
    std::fill(p010.data.begin(), p010.data.end(), static_cast<uint8_t>(128));
    REQUIRE(renderer.run_headless_convert(p010).is_ok());

    // 3. YUV420P10 (Hi10P) BT.709 SDR
    VideoFrame hi10p{};
    hi10p.ensure_yuv420p10(320, 180);
    hi10p.color_space = ColorSpace::BT709;
    hi10p.color_transfer = ColorTransfer::SDR;
    std::fill(hi10p.data.begin(), hi10p.data.end(), static_cast<uint8_t>(1));
    REQUIRE(renderer.run_headless_convert(hi10p).is_ok());

    const auto tel = renderer.telemetry();
    REQUIRE(tel.validation_errors == 0);

    renderer.shutdown();
    REQUIRE_FALSE(renderer.is_initialized());
}

TEST_CASE("Zero-copy D3D11VA HEVC 10-bit (P010) imports and converts on Vulkan 1.3 GPU",
          "[phase2][zerocopy]") {
    const auto mkv_path = hevc_10bit_mkv();
    if (!std::filesystem::exists(mkv_path)) {
        SKIP("Local HEVC 10-bit test clip not generated at " << mkv_path.string());
    }

    HwContext hw;
    if (hw.initialize().is_err()) {
        SKIP("Hardware decode context unavailable");
    }

    VulkanRenderer renderer;
    VulkanInitConfig cfg{};
    cfg.window = nullptr;
    cfg.preferred_luid = hw.adapter_luid();
    if (renderer.initialize(cfg).is_err() || !renderer.d3d11_interop_supported()) {
        SKIP("Vulkan 1.3 D3D11 external memory interop unavailable");
    }

    MediaSource src;
    REQUIRE(src.open(mkv_path.string()).is_ok());

    VideoDecoder vdec;
    REQUIRE(vdec.open(src.video_stream(), &hw, true).is_ok());

    VideoFrame frame{};
    bool decoded_frame = false;
    while (!decoded_frame) {
        auto pkt_res = src.read_packet();
        if (pkt_res.is_err()) {
            break;
        }
        auto pkt = std::move(pkt_res).value();
        if (pkt->stream_index != src.video_stream_index()) {
            continue;
        }
        REQUIRE(vdec.send_packet(pkt.get()).is_ok());
        auto recv = vdec.receive_frame(frame, 0);
        REQUIRE(recv.is_ok());
        if (recv.value() == DecodeStatus::FrameReady) {
            decoded_frame = true;
        }
    }

    REQUIRE(decoded_frame);
    REQUIRE(frame.hw_decoded);
    REQUIRE(frame.zero_copy);
    REQUIRE(frame.format == PixelFormat::D3D11Shared);
    REQUIRE(frame.hw_surface_format == PixelFormat::P010);

    // Import shared D3D11 P010 handle into Vulkan 1.3 and run yuv_to_rgb.comp directly in VRAM.
    REQUIRE(renderer.run_headless_convert(frame).is_ok());
    const auto tel = renderer.telemetry();
    REQUIRE(tel.validation_errors == 0);

    renderer.shutdown();
}
