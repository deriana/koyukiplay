#include <koyukiplay/c_api.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <thread>

namespace {

std::filesystem::path sample_anime_mkv() {
    return std::filesystem::path(KOYUKI_TEST_MEDIA_DIR) / "phase3_anime_chapters_dual_ass.mkv";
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
    koyuki_engine_set_shader_mode(nullptr, KOYUKI_SHADER_CAS);

    KoyukiStats stats{};
    stats.dropped_frames = 999;
    koyuki_engine_get_stats(nullptr, &stats);
    REQUIRE(stats.dropped_frames == 0);
    koyuki_engine_get_stats(nullptr, nullptr);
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
