#include "app/playback_engine.hpp"
#include "audio/null_audio_sink.hpp"
#include "decode/audio_decoder.hpp"
#include "decode/video_decoder.hpp"
#include "demux/media_source.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using koyuki::app::PlaybackEngine;
using koyuki::audio::NullAudioSink;
using koyuki::decode::AudioDecoder;
using koyuki::decode::DecodeStatus;
using koyuki::decode::VideoDecoder;
using koyuki::decode::VideoFrame;
using koyuki::demux::MediaSource;

namespace {

std::filesystem::path phase1_h264_aac_mkv() {
    return std::filesystem::path(KOYUKI_TEST_MEDIA_DIR) / "phase1_1080p_h264_aac.mkv";
}

std::filesystem::path phase1_hevc_opus_mkv() {
    return std::filesystem::path(KOYUKI_TEST_MEDIA_DIR) / "phase1_1080p_hevc_opus.mkv";
}

constexpr int64_t kNsPerMs = 1'000'000LL;
constexpr int64_t kNsPerSec = 1'000'000'000LL;

// Waits for decoder threads to pre-buffer initial audio & video frames.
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

TEST_CASE("MediaSource returns clean error for missing file", "[phase1][demux]") {
    MediaSource src;
    auto res = src.open("nonexistent_koyuki_file_12345.mkv");
    REQUIRE(res.is_err());
    REQUIRE_FALSE(src.is_open());
}

TEST_CASE("Phase 1 pipeline decodes 1080p MKV with A/V drift < 15ms and deadlock-free seeks",
          "[phase1][pipeline]") {
    const auto mkv_path = phase1_h264_aac_mkv();
    if (!std::filesystem::exists(mkv_path)) {
        SKIP("Local 1080p test media not generated at " << mkv_path.string());
    }

    SECTION("Demuxer and Video/Audio decoders process 1080p streams cleanly") {
        MediaSource src;
        auto info_res = src.open(mkv_path.string());
        REQUIRE(info_res.is_ok());
        const auto& info = info_res.value();
        REQUIRE(info.width == 1920);
        REQUIRE(info.height == 1080);
        REQUIRE(info.video_stream_index >= 0);
        REQUIRE(info.audio_stream_index >= 0);

        VideoDecoder vdec;
        REQUIRE(vdec.open(src.video_stream()).is_ok());

        AudioDecoder adec;
        REQUIRE(adec.open(src.audio_stream(), 48000, 2).is_ok());

        VideoFrame vframe{};
        std::vector<float> pcm;
        int video_frames = 0;
        int audio_frames = 0;

        while (video_frames < 10 || audio_frames < 10) {
            auto pkt_res = src.read_packet();
            if (pkt_res.is_err()) {
                break;
            }
            auto pkt = std::move(pkt_res).value();
            if (pkt->stream_index == src.video_stream_index() && video_frames < 10) {
                REQUIRE(vdec.send_packet(pkt.get()).is_ok());
                for (;;) {
                    auto r = vdec.receive_frame(vframe, 0);
                    REQUIRE(r.is_ok());
                    if (r.value() == DecodeStatus::FrameReady) {
                        REQUIRE(vframe.width == 1920);
                        REQUIRE(vframe.height == 1080);
                        ++video_frames;
                    } else {
                        break;
                    }
                }
            } else if (pkt->stream_index == src.audio_stream_index() && audio_frames < 10) {
                REQUIRE(adec.send_packet(pkt.get()).is_ok());
                for (;;) {
                    int64_t pts_ns = 0;
                    auto r = adec.receive_pcm(pcm, pts_ns);
                    REQUIRE(r.is_ok());
                    if (r.value() == DecodeStatus::FrameReady) {
                        REQUIRE_FALSE(pcm.empty());
                        ++audio_frames;
                    } else {
                        break;
                    }
                }
            }
        }

        REQUIRE(video_frames >= 5);
        REQUIRE(audio_frames >= 5);
    }

    SECTION("Full PlaybackEngine achieves < 15ms A/V sync and handles repeated pause/seek") {
        auto sink = std::make_unique<NullAudioSink>();
        NullAudioSink* raw_sink = sink.get();

        PlaybackEngine engine(std::move(sink));
        auto open_res = engine.open(mkv_path.string());
        REQUIRE(open_res.is_ok());
        REQUIRE(wait_for_preroll(engine, std::chrono::seconds(3)));

        // 1. Steady-state playback: deterministically pump 5 ms audio callbacks (240 frames @ 48 kHz)
        //    and poll render frames, verifying A/V drift stays strictly within +/-15 ms.
        int steady_frames = 0;
        double max_abs_drift_ms = 0.0;
        const auto steady_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (steady_frames < 24 && std::chrono::steady_clock::now() < steady_deadline) {
            raw_sink->pump_frames(240);
            if (auto frame = engine.poll_video_frame()) {
                REQUIRE(frame->width == 1920);
                REQUIRE(frame->height == 1080);
                max_abs_drift_ms = std::max(max_abs_drift_ms, std::abs(engine.stats().av_drift_ms));
                ++steady_frames;
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }

        REQUIRE(steady_frames >= 20);
        REQUIRE(max_abs_drift_ms <= 15.0);
        REQUIRE(engine.stats().dropped_frames == 0);

        // 2. Repeated play/pause and forward/backward seeks: verify zero deadlock or crash.
        for (int i = 0; i < 12; ++i) {
            engine.pause();
            raw_sink->pump_frames(240);
            const int64_t target_ns = ((i % 3) + 1) * kNsPerSec;
            engine.seek_ns(target_ns);
            engine.play();

            for (int tick = 0; tick < 12; ++tick) {
                raw_sink->pump_frames(240);
                (void)engine.poll_video_frame();
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }

        // 3. Speed change + clean recovery after rapid seeks.
        engine.set_speed(1.5);
        engine.seek_ns(500 * kNsPerMs);
        int post_seek_frames = 0;
        const auto recovery_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        while (post_seek_frames < 5 && std::chrono::steady_clock::now() < recovery_deadline) {
            raw_sink->pump_frames(240);
            if (auto frame = engine.poll_video_frame()) {
                ++post_seek_frames;
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        REQUIRE(post_seek_frames >= 3);

        engine.close();
        REQUIRE_FALSE(engine.is_open());
    }
}

TEST_CASE("Phase 1 pipeline decodes 1080p HEVC + Opus MKV with A/V drift < 15ms",
          "[phase1][pipeline][hevc]") {
    const auto mkv_path = phase1_hevc_opus_mkv();
    if (!std::filesystem::exists(mkv_path)) {
        SKIP("Local 1080p HEVC+Opus test media not generated at " << mkv_path.string());
    }

    auto sink = std::make_unique<NullAudioSink>();
    NullAudioSink* raw_sink = sink.get();

    PlaybackEngine engine(std::move(sink));
    auto open_res = engine.open(mkv_path.string());
    REQUIRE(open_res.is_ok());
    REQUIRE(open_res.value().width == 1920);
    REQUIRE(open_res.value().height == 1080);
    REQUIRE(wait_for_preroll(engine, std::chrono::seconds(3)));

    int frames = 0;
    double max_abs_drift_ms = 0.0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (frames < 20 && std::chrono::steady_clock::now() < deadline) {
        raw_sink->pump_frames(240);
        if (auto frame = engine.poll_video_frame()) {
            REQUIRE(frame->width == 1920);
            REQUIRE(frame->height == 1080);
            max_abs_drift_ms = std::max(max_abs_drift_ms, std::abs(engine.stats().av_drift_ms));
            ++frames;
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    REQUIRE(frames >= 16);
    REQUIRE(max_abs_drift_ms <= 15.0);
    REQUIRE(engine.stats().dropped_frames == 0);

    // Seek + pause/resume sanity on HEVC + Opus.
    engine.pause();
    raw_sink->pump_frames(240);
    engine.seek_ns(2 * kNsPerSec);
    engine.play();
    int after_seek = 0;
    const auto seek_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (after_seek < 4 && std::chrono::steady_clock::now() < seek_deadline) {
        raw_sink->pump_frames(240);
        if (auto frame = engine.poll_video_frame()) {
            ++after_seek;
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    REQUIRE(after_seek >= 3);

    engine.close();
}
