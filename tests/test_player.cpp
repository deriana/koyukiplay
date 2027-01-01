#include "app/image_writer.hpp"
#include "app/player_session.hpp"
#include "app/screenshot.hpp"
#include "app/thumbnailer.hpp"
#include "app/utf8_path.hpp"
#include "audio/silent_audio_sink.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using koyuki::app::PlaybackOptions;
using koyuki::app::PlayerSession;
using koyuki::app::PlayerState;

namespace {

constexpr int64_t kNsPerSec = 1'000'000'000LL;
constexpr int64_t kNsPerMs = 1'000'000LL;

std::string media(const char* name) {
    return koyuki::app::path_to_utf8(std::filesystem::path(KOYUKI_REGRESSION_MEDIA_DIR) /
                                     koyuki::app::path_from_utf8(name));
}

#define REQUIRE_MEDIA(name)                                                                        \
    if (!std::filesystem::exists(media(name))) {                                                   \
        SKIP("Regression media not generated (ffmpeg executable not found): " << (name));          \
    }

struct Session {
    PlayerSession player{std::make_unique<koyuki::audio::SilentAudioSink>()};

    Session() {
        PlaybackOptions options{};
        options.enable_hw_decode = false;
        player.set_playback_options(options);
    }

    // Runs the render loop until `done` or five seconds have passed.
    template <typename Done>
    bool run_until(Done&& done) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            player.update();
            if (auto frame = player.engine().poll_video_frame(); frame) {
                last_pts_ns = frame->pts_ns;
                ++pictures;
            }
            if (done()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }

    int64_t last_pts_ns{-1};
    int pictures{0};
};

} // namespace

TEST_CASE("The session starts empty and ignores playback commands", "[player]") {
    Session s;
    REQUIRE(s.player.state() == PlayerState::Empty);
    s.player.play();
    s.player.pause();
    s.player.toggle_pause();
    s.player.seek_ns(kNsPerSec);
    s.player.seek_relative_ns(kNsPerSec);
    s.player.scrub_ns(kNsPerSec);
    s.player.end_scrub();
    s.player.update();
    REQUIRE(s.player.state() == PlayerState::Empty);
    REQUIRE_FALSE(s.player.has_media());
}

TEST_CASE("Playback stops on the last picture and play starts over", "[player]") {
    REQUIRE_MEDIA("video_only.mkv");
    Session s;
    REQUIRE(s.player.open(media("video_only.mkv")));
    REQUIRE(s.player.state() == PlayerState::Playing);
    s.player.seek_ns(4 * kNsPerSec + kNsPerSec / 2);
    REQUIRE(s.run_until([&] { return s.player.state() == PlayerState::Ended; }));
    REQUIRE(s.player.has_media());
    REQUIRE(s.last_pts_ns > 4 * kNsPerSec + kNsPerSec / 2);

    s.player.play();
    REQUIRE(s.player.state() == PlayerState::Playing);
    REQUIRE(s.run_until([&] { return s.last_pts_ns < kNsPerSec; }));

    // Seeking away from the end keeps playing as well.
    s.player.seek_ns(4 * kNsPerSec + kNsPerSec / 2);
    REQUIRE(s.run_until([&] { return s.player.state() == PlayerState::Ended; }));
    s.player.seek_ns(2 * kNsPerSec);
    REQUIRE(s.player.state() == PlayerState::Playing);
    REQUIRE(s.run_until([&] { return s.last_pts_ns < 3 * kNsPerSec; }));
}

TEST_CASE("A file that cannot be opened explains why and does not block the next one",
          "[player]") {
    REQUIRE_MEDIA("sync.mkv");
    Session s;
    int released = 0;
    s.player.set_release_pictures([&] { ++released; });

    REQUIRE_FALSE(s.player.open(media("does_not_exist.mkv")));
    REQUIRE(s.player.state() == PlayerState::Failed);
    REQUIRE(s.player.error_message() == "The file is missing or cannot be read.");

    const std::string junk = media("not_a_video.mkv");
    std::ofstream(koyuki::app::path_from_utf8(junk), std::ios::binary) << "plain text";
    REQUIRE_FALSE(s.player.open(junk));
    REQUIRE_FALSE(s.player.error_message().empty());
    std::filesystem::remove(koyuki::app::path_from_utf8(junk));

    REQUIRE(s.player.open(media("sync.mkv")));
    REQUIRE(s.player.error_message().empty());
    REQUIRE(s.player.filename() == "sync.mkv");
    REQUIRE(released == 3);

    s.player.stop();
    REQUIRE(s.player.state() == PlayerState::Empty);
    s.player.play();
    REQUIRE(s.player.state() == PlayerState::Playing);
}

TEST_CASE("Twenty files can be opened one after another", "[player]") {
    constexpr std::array<const char*, 5> kFiles = {
        "sync.mkv", "video_only.mkv", "short_audio.mkv", "movtext.mp4", "late_audio.mkv"};
    for (const char* name : kFiles) {
        REQUIRE_MEDIA(name);
    }
    Session s;
    for (int i = 0; i < 20; ++i) {
        const int before = s.pictures;
        REQUIRE(s.player.open(media(kFiles[static_cast<size_t>(i) % kFiles.size()])));
        // Leave some files at once, some while playing, and some during a seek.
        if (i % 3 != 0) {
            REQUIRE(s.run_until([&] { return s.pictures > before + i % 4; }));
        }
        if (i % 4 == 1) {
            s.player.seek_ns(kNsPerSec);
        }
    }
    REQUIRE(s.player.state() == PlayerState::Playing);
}

TEST_CASE("Dragging the seek bar shows pictures and resumes at the release point", "[player]") {
    REQUIRE_MEDIA("sync.mkv");
    Session s;
    REQUIRE(s.player.open(media("sync.mkv")));
    REQUIRE(s.run_until([&] { return s.pictures > 3; }));

    // Many more positions than can be decoded: some are skipped, none queue up.
    for (int i = 0; i < 200; ++i) {
        s.player.scrub_ns(kNsPerSec + i * 40'000'000LL);
        s.player.update();
        (void)s.player.engine().poll_video_frame();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    s.player.scrub_ns(3 * kNsPerSec);
    REQUIRE(s.run_until([&] {
        return s.last_pts_ns >= 3 * kNsPerSec - 20'000'000LL &&
               s.last_pts_ns <= 3 * kNsPerSec + 20'000'000LL;
    }));
    REQUIRE(s.player.engine().is_paused());

    s.player.end_scrub();
    REQUIRE_FALSE(s.player.engine().is_paused());
    REQUIRE(s.run_until([&] { return s.last_pts_ns > 3 * kNsPerSec + 200'000'000LL; }));

    // A drag that starts while paused stays paused.
    s.player.pause();
    s.player.scrub_ns(5 * kNsPerSec);
    s.player.end_scrub();
    REQUIRE(s.player.state() == PlayerState::Paused);
    REQUIRE(s.run_until([&] { return s.last_pts_ns >= 5 * kNsPerSec - 20'000'000LL; }));
}

TEST_CASE("Holding a seek key runs through the file picture by picture", "[player]") {
    REQUIRE_MEDIA("long.mkv"); // 200 seconds
    Session s;
    REQUIRE(s.player.open(media("long.mkv")));
    REQUIRE(s.run_until([&] { return s.pictures > 3; }));

    const auto position_ns = [&] { return s.player.engine().stats().position_ns; };
    const auto next_picture = [&] {
        const int before = s.pictures;
        return s.run_until([&] { return s.pictures > before; });
    };
    s.player.seek_ns(100 * kNsPerSec);
    REQUIRE(s.run_until([&] { return s.last_pts_ns > 100 * kNsPerSec; }));
    for (const int64_t step_ns : {10 * kNsPerSec, -3 * kNsPerSec, -10 * kNsPerSec}) {
        INFO("step " << step_ns);
        const int64_t start_ns = position_ns();
        s.player.start_skimming(step_ns);
        REQUIRE(next_picture());
        for (int i = 0; i < 4; ++i) {
            const int64_t before = s.last_pts_ns;
            REQUIRE(next_picture());
            REQUIRE((step_ns > 0 ? s.last_pts_ns > before : s.last_pts_ns < before));
        }
        REQUIRE(s.player.engine().is_paused());
        const int64_t reached_ns = position_ns();
        REQUIRE(std::abs(reached_ns - start_ns - 5 * step_ns) < kNsPerSec / 2);

        // Playback goes on from the time on display, and not from the key frame before it.
        s.player.end_skimming();
        REQUIRE_FALSE(s.player.engine().is_paused());
        REQUIRE(next_picture());
        REQUIRE(std::abs(s.last_pts_ns - reached_ns) < 200 * kNsPerMs);
    }

    // It stops at the start of the file, and what was paused stays paused.
    s.player.pause();
    s.player.start_skimming(-60 * kNsPerSec);
    REQUIRE(s.run_until([&] { return position_ns() == 0 && !s.player.engine().is_seeking(); }));
    s.player.end_skimming();
    REQUIRE(s.player.state() == PlayerState::Paused);
    REQUIRE(s.player.engine().is_paused());

    // Any other seek ends it.
    s.player.start_skimming(10 * kNsPerSec);
    s.player.seek_ns(50 * kNsPerSec);
    REQUIRE_FALSE(s.player.is_skimming());
    REQUIRE(s.run_until([&] { return s.last_pts_ns >= 50 * kNsPerSec - 50 * kNsPerMs; }));
}

TEST_CASE("PNG files survive a round trip through a Japanese file name", "[player]") {
    const std::vector<uint8_t> rgba(16U * 9U * 4U, 0x7F);
    const std::string path = media("\xE5\xB0\x8F\xE9\x9B\xAA.png");
    REQUIRE(koyuki::app::write_png(path, rgba, 16, 9).is_ok());
    REQUIRE(koyuki::app::utf8_filename(path) == "\xE5\xB0\x8F\xE9\x9B\xAA.png");
    std::ifstream file(koyuki::app::path_from_utf8(path), std::ios::binary);
    std::array<char, 8> signature{};
    file.read(signature.data(), signature.size());
    REQUIRE(std::string(signature.data() + 1, 3) == "PNG");
    file.close();
    std::filesystem::remove(koyuki::app::path_from_utf8(path));
    REQUIRE(koyuki::app::write_png(path, {}, 16, 9).is_err());
}

TEST_CASE("Small pictures come from the right moment", "[engine][thumbnail]") {
    REQUIRE_MEDIA("video_only.mkv"); // 320 x 180 with wide pixels
    koyuki::app::Thumbnailer thumbnailer;
    const auto wait = [&thumbnailer]() {
        for (int i = 0; i < 500; ++i) {
            if (auto picture = thumbnailer.take()) {
                return *picture;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return koyuki::app::Thumbnail{};
    };
    thumbnailer.request(kNsPerSec, 5 * kNsPerSec); // No file yet
    thumbnailer.set_file(media("video_only.mkv"));
    REQUIRE_FALSE(thumbnailer.take().has_value());
    thumbnailer.request(kNsPerSec, 5 * kNsPerSec);
    const koyuki::app::Thumbnail picture = wait();
    REQUIRE(picture.width == 240);
    REQUIRE(picture.height == 101);
    REQUIRE(picture.rgba.size() == 240U * 101U * 4U);
    // testsrc2 starts with a red bar at the left.
    const size_t pixel = (80U * 240U + 6U) * 4U;
    REQUIRE(picture.rgba[pixel] > 200);
    REQUIRE(picture.rgba[pixel + 1] < 60);
    REQUIRE(picture.rgba[pixel + 2] < 60);

    // Many requests, files that are no videos, and leaving in the middle of it
    for (int i = 0; i < 50; ++i) {
        thumbnailer.request(i * 100 * kNsPerMs, 5 * kNsPerSec);
    }
    REQUIRE(wait().width == 240);
    thumbnailer.set_file("missing.mkv");
    thumbnailer.request(0, kNsPerSec);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    REQUIRE_FALSE(thumbnailer.take().has_value());
    thumbnailer.set_file(media("sync.mkv"));
    thumbnailer.request(5 * kNsPerSec, 10 * kNsPerSec);
}

TEST_CASE("A screenshot has square pixels and its subtitles", "[screenshot]") {
    koyuki::gpu::RgbaImage image{4, 1, {0, 0, 0, 255, 100, 0, 0, 255, 200, 0, 0, 255, 40, 0, 0, 255}};
    REQUIRE(koyuki::app::display_width(4, 2.0f) == 8);
    REQUIRE(koyuki::app::display_width(4, 1.0f) == 4);
    REQUIRE(koyuki::app::display_width(4, 0.0f) == 4);
    koyuki::app::resize_width(image, 8);
    REQUIRE((image.width == 8 && image.pixels.size() == 32));
    REQUIRE((image.pixels[0] == 0 && image.pixels[28] == 40));
    REQUIRE((image.pixels[4] == 25 && image.pixels[3] == 255));

    koyuki::sub::SubtitleOverlay overlay{};
    overlay.ensure_size(8, 1);
    overlay.has_content = true;
    overlay.dirty = {7, 0, 1, 1};
    overlay.rgba[28] = 100; // Half covered by a premultiplied colour
    overlay.rgba[31] = 128;
    koyuki::app::draw_overlay(image, overlay);
    REQUIRE((image.pixels[28] == 120 && image.pixels[24] != 120));

    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "koyuki_shots";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    const int64_t time = 3'723'004LL * kNsPerMs;
    const auto first = koyuki::app::screenshot_path(folder, "Show 1.5.mkv", time);
    REQUIRE(first.filename() == "Show 1.5 01-02-03.004.png");
    std::ofstream(first) << "x";
    REQUIRE(koyuki::app::screenshot_path(folder, "Show 1.5.mkv", time).filename() ==
            "Show 1.5 01-02-03.004 (2).png");
    std::filesystem::remove_all(folder);
}
