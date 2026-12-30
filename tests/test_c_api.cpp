#include <koyukiplay/c_api.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <thread>

namespace {

std::filesystem::path sample_anime_mkv() {
    return std::filesystem::path(KOYUKI_TEST_MEDIA_DIR) / "phase3_anime_chapters_dual_ass.mkv";
}

// 10 s of 60 fps video with an SRT cue from 1 s to 2 s.
std::string regression_file() {
    return (std::filesystem::path(KOYUKI_REGRESSION_MEDIA_DIR) / "sync.mkv").string();
}

void use_silent_audio() {
#if defined(_WIN32)
    (void)_putenv_s("KOYUKI_HEADLESS_AUDIO", "1");
#else
    (void)setenv("KOYUKI_HEADLESS_AUDIO", "1", 1);
#endif
}

} // namespace

TEST_CASE("C-ABI version and null-pointer safety guards", "[phase5][c_api]") {
    const char* ver = koyuki_version();
    REQUIRE(ver != nullptr);
    REQUIRE(std::strlen(ver) > 0);

    // Every C-ABI entry point must tolerate NULL pointers safely without crashing.
    koyuki_engine_destroy(nullptr);
    REQUIRE(koyuki_engine_open_file(nullptr, "file.mkv") != 0);
    koyuki_engine_play(nullptr);
    koyuki_engine_pause(nullptr);
    REQUIRE(koyuki_engine_seek_ns(nullptr, 0) != 0);
    REQUIRE(koyuki_engine_set_audio_track(nullptr, 0) != 0);
    REQUIRE(koyuki_engine_set_sub_track(nullptr, 0) != 0);
    koyuki_engine_set_night_mode(nullptr, 1);
    koyuki_engine_set_volume(nullptr, 0.5);
    koyuki_engine_set_shader_mode(nullptr, KOYUKI_SHADER_CAS);

    KoyukiStats stats{};
    stats.dropped_frames = 999;
    koyuki_engine_get_stats(nullptr, &stats);
    REQUIRE(stats.dropped_frames == 0);
    koyuki_engine_get_stats(nullptr, nullptr);

    KoyukiVideoFrame frame{};
    KoyukiSubtitleImage image{};
    REQUIRE(koyuki_engine_poll_video_frame(nullptr, &frame) < 0);
    REQUIRE(koyuki_engine_poll_video_frame(nullptr, nullptr) < 0);
    REQUIRE(koyuki_engine_render_subtitles(nullptr, 640, 360, &image) < 0);
    REQUIRE(koyuki_engine_render_subtitles(nullptr, 640, 360, nullptr) < 0);
}

TEST_CASE("C-ABI hosts can fetch pictures and subtitles", "[regression][c_api]") {
    if (!std::filesystem::exists(regression_file())) {
        SKIP("Regression media not generated (ffmpeg executable not found)");
    }
    use_silent_audio();
    KoyukiEngine* engine = koyuki_engine_create();
    REQUIRE(engine != nullptr);
    REQUIRE(koyuki_engine_open_file(engine, regression_file().c_str()) == 0);

    int pictures = 0;
    bool in_order = true;
    bool subtitle_seen = false;
    int64_t last_pts = -1;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1600);
    while (std::chrono::steady_clock::now() < deadline) {
        KoyukiVideoFrame frame{};
        const int polled = koyuki_engine_poll_video_frame(engine, &frame);
        REQUIRE(polled >= 0);
        if (polled == 1) {
            ++pictures;
            in_order = in_order && frame.pts_ns > last_pts;
            last_pts = frame.pts_ns;
            REQUIRE(frame.width == 320);
            REQUIRE(frame.height == 180);
            REQUIRE(frame.sample_aspect == 1.0f);
            REQUIRE(frame.pixel_format == KOYUKI_PIXEL_YUV420P);
            REQUIRE(frame.planes[0] != nullptr);
            REQUIRE(frame.planes[2] != nullptr);
            REQUIRE(frame.strides[0] >= 320);
        }
        KoyukiSubtitleImage image{};
        if (koyuki_engine_render_subtitles(engine, 640, 360, &image) == 1) {
            subtitle_seen = true;
            REQUIRE(image.rgba != nullptr);
            REQUIRE(image.width == 640);
            REQUIRE(image.height == 360);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(pictures > 20);
    REQUIRE(in_order);
    REQUIRE(subtitle_seen);
    koyuki_engine_destroy(engine);
}

TEST_CASE("C-ABI playback continues for hosts that never fetch pictures", "[regression][c_api]") {
    if (!std::filesystem::exists(regression_file())) {
        SKIP("Regression media not generated (ffmpeg executable not found)");
    }
    use_silent_audio();
    KoyukiEngine* engine = koyuki_engine_create();
    REQUIRE(engine != nullptr);
    REQUIRE(koyuki_engine_open_file(engine, regression_file().c_str()) == 0);

    // Unfetched pictures used to stall the demuxer after about 2.5 s of 60 fps video.
    std::this_thread::sleep_for(std::chrono::seconds(5));
    KoyukiStats stats{};
    koyuki_engine_get_stats(engine, &stats);
    REQUIRE(stats.audio_ring_fill_pct > 0);

    KoyukiVideoFrame frame{};
    int polled = 0;
    for (int i = 0; i < 200 && polled == 0; ++i) {
        polled = koyuki_engine_poll_video_frame(engine, &frame);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    REQUIRE(polled == 1);
    REQUIRE(frame.pts_ns > 4'000'000'000LL);
    koyuki_engine_destroy(engine);
}

TEST_CASE("C-ABI full lifecycle create -> open -> play -> seek -> tracks -> stats -> destroy",
          "[phase5][c_api][lifecycle]") {
    KoyukiEngine* engine = koyuki_engine_create();
    REQUIRE(engine != nullptr);

    // Missing file returns clean non-zero error without leaking or crashing.
    REQUIRE(koyuki_engine_open_file(engine, "missing_koyuki_c_api_file.mkv") != 0);

    const auto mkv = sample_anime_mkv();
    if (std::filesystem::exists(mkv)) {
        const std::string path_str = mkv.string();
        REQUIRE(koyuki_engine_open_file(engine, path_str.c_str()) == 0);

        koyuki_engine_set_night_mode(engine, 1);
        koyuki_engine_set_volume(engine, 0.8);
        koyuki_engine_set_shader_mode(engine, KOYUKI_SHADER_ANIME_UPSCALE);
        koyuki_engine_play(engine);

        std::this_thread::sleep_for(std::chrono::milliseconds(80));

        REQUIRE(koyuki_engine_seek_ns(engine, 1'500'000'000LL) == 0);
        REQUIRE(koyuki_engine_seek_ns(engine, -10) != 0);

        REQUIRE(koyuki_engine_set_audio_track(engine, 1) == 0);
        REQUIRE(koyuki_engine_set_audio_track(engine, 99) != 0);

        REQUIRE(koyuki_engine_set_sub_track(engine, 1) == 0);
        REQUIRE(koyuki_engine_set_sub_track(engine, -1) == 0);

        koyuki_engine_pause(engine);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        koyuki_engine_play(engine);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));

        KoyukiStats stats{};
        koyuki_engine_get_stats(engine, &stats);
        REQUIRE(stats.fps > 20.0);
        REQUIRE(stats.fps < 30.0);
    }

    koyuki_engine_destroy(engine);
}
