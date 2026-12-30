#include "app/playback_engine.hpp"
#include "demux/packet_queue.hpp"
#include "dsp/dsp_chain.hpp"
#include "gpu/vulkan_renderer.hpp"
#include "subtitles/ass_renderer.hpp"
#include "subtitles/text_subtitle.hpp"
#include "sync/wall_clock.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using koyuki::app::PlaybackEngine;
using koyuki::app::PlaybackOptions;
using koyuki::audio::AudioRenderCallback;
using koyuki::audio::AudioSpec;
using koyuki::demux::BoundedPacketQueue;
using koyuki::demux::PacketKind;
using koyuki::demux::PushResult;
using koyuki::demux::QueuedPacket;

namespace {

constexpr int64_t kNsPerMs = 1'000'000LL;
constexpr int64_t kNsPerSec = 1'000'000'000LL;
constexpr size_t kBlockFrames = 480;

// The audio in every generated file is a ramp worth (seconds since audio start) / 20, so a sample
// tells which moment of the file is being heard.
constexpr double kRampSeconds = 20.0;

std::string media(const char* name) {
    return (std::filesystem::path(KOYUKI_REGRESSION_MEDIA_DIR) / name).string();
}

#define REQUIRE_MEDIA(name)                                                                        \
    if (!std::filesystem::exists(media(name))) {                                                   \
        SKIP("Regression media not generated (ffmpeg executable not found): " << (name));          \
    }

double to_seconds(int64_t ns) {
    return static_cast<double>(ns) / static_cast<double>(kNsPerSec);
}

// Audio device driven by the test, which can look at what would have been heard.
class CaptureSink final : public koyuki::audio::IAudioSink {
public:
    koyuki::core::Result<void> open(AudioSpec spec,
                                    AudioRenderCallback callback,
                                    void* user_data) override {
        spec_ = spec;
        callback_ = callback;
        user_data_ = user_data;
        return koyuki::core::Result<void>::ok();
    }
    koyuki::core::Result<void> start() override {
        running_ = true;
        return koyuki::core::Result<void>::ok();
    }
    void stop() noexcept override { running_ = false; }
    void close() noexcept override { running_ = false; }
    [[nodiscard]] bool is_running() const noexcept override { return running_; }
    [[nodiscard]] AudioSpec spec() const noexcept override { return spec_; }
    [[nodiscard]] int64_t hardware_latency_ns() const noexcept override { return 0; }
    [[nodiscard]] std::string_view backend_name() const noexcept override { return "Capture"; }

    // Interleaved stereo samples of the next 10 ms.
    const std::array<float, kBlockFrames * 2>& pump() {
        if (running_) {
            callback_(block_.data(), kBlockFrames, 2, user_data_);
        }
        return block_;
    }

private:
    AudioSpec spec_{};
    AudioRenderCallback callback_{nullptr};
    void* user_data_{nullptr};
    std::atomic<bool> running_{false};
    std::array<float, kBlockFrames * 2> block_{};
};

class FailingSink final : public koyuki::audio::IAudioSink {
public:
    koyuki::core::Result<void> open(AudioSpec, AudioRenderCallback, void*) override {
        return koyuki::core::Error{koyuki::core::ErrorCode::IoError, "no device"};
    }
    koyuki::core::Result<void> start() override { return open({}, nullptr, nullptr); }
    void stop() noexcept override {}
    void close() noexcept override {}
    [[nodiscard]] bool is_running() const noexcept override { return false; }
    [[nodiscard]] AudioSpec spec() const noexcept override { return {}; }
    [[nodiscard]] int64_t hardware_latency_ns() const noexcept override { return 0; }
    [[nodiscard]] std::string_view backend_name() const noexcept override { return "Failing"; }
};

struct Player {
    std::unique_ptr<CaptureSink> owned_sink{std::make_unique<CaptureSink>()};
    CaptureSink* sink{owned_sink.get()};
    PlaybackEngine engine{std::move(owned_sink)};

    explicit Player(const char* name) {
        PlaybackOptions options{};
        options.enable_hw_decode = false;
        REQUIRE(engine.open(media(name), options).is_ok());
    }

    // Plays the next 10 ms after giving the decoder a moment to supply them.
    const std::array<float, kBlockFrames * 2>& play_block() {
        for (int i = 0; i < 5 && engine.stats().audio_ring_fill_pct < 3; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return sink->pump();
    }

    [[nodiscard]] double position() const { return to_seconds(engine.stats().position_ns); }

    // Polls without playing audio until a picture at or after `min_pts_ns` arrives.
    int64_t wait_for_picture(int64_t min_pts_ns) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            if (auto frame = engine.poll_video_frame(); frame && frame->pts_ns >= min_pts_ns) {
                return frame->pts_ns;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return -1;
    }
};

std::span<const uint8_t> bytes(std::string_view text) {
    return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}

size_t visible_pixels(const koyuki::sub::SubtitleOverlay& overlay, uint32_t first_row, uint32_t rows) {
    size_t count = 0;
    for (size_t i = static_cast<size_t>(first_row) * overlay.width;
         i < static_cast<size_t>(first_row + rows) * overlay.width;
         ++i) {
        count += overlay.rgba[i * 4 + 3] != 0 ? 1U : 0U;
    }
    return count;
}

} // namespace

TEST_CASE("Seeking lands on the requested time even far from a keyframe", "[regression][seek]") {
    REQUIRE_MEDIA("sync.mkv"); // Its only keyframe is the first frame.
    Player player("sync.mkv");
    REQUIRE(player.wait_for_picture(0) == 0);

    constexpr int64_t kTarget = 7'300 * kNsPerMs;
    player.engine.seek_ns(kTarget);
    REQUIRE(player.position() == Catch::Approx(7.3).margin(0.001));

    const int64_t picture = player.wait_for_picture(6 * kNsPerSec);
    REQUIRE(std::abs(picture - kTarget) <= 20 * kNsPerMs);

    double first_heard = 0.0;
    for (int i = 0; i < 200 && first_heard == 0.0; ++i) {
        const auto& block = player.play_block();
        const auto it = std::find_if(block.begin(), block.end(), [](float s) { return s > 0.0f; });
        first_heard = it == block.end() ? 0.0 : static_cast<double>(*it) * kRampSeconds;
    }
    REQUIRE(first_heard == Catch::Approx(7.3).margin(0.01));

    // Relative seeks count from the position shown, not from the last keyframe.
    const double before = player.position();
    player.engine.seek_relative_ns(-2 * kNsPerSec);
    REQUIRE(player.position() == Catch::Approx(before - 2.0).margin(0.001));
}

TEST_CASE("The clock keeps matching the audio across speed changes", "[regression][speed]") {
    REQUIRE_MEDIA("sync.mkv");
    Player player("sync.mkv");

    double worst = 0.0;
    int compared = 0;
    for (int block = 0; block < 500 && player.position() < 9.0; ++block) {
        if (block == 100) {
            player.engine.set_speed(2.0);
        } else if (block == 250) {
            player.engine.set_speed(0.5);
        } else if (block == 350) {
            player.engine.set_speed(1.0);
        }
        const double heard = static_cast<double>(player.play_block().back()) * kRampSeconds;
        (void)player.engine.poll_video_frame();
        if (heard > 0.0) {
            worst = std::max(worst, std::abs(heard - player.position()));
            ++compared;
        }
    }
    INFO("worst clock error in seconds: " << worst);
    REQUIRE(compared > 300);
    REQUIRE(worst < 0.05);
}

TEST_CASE("Video longer than its audio plays to the end", "[regression][eof]") {
    REQUIRE_MEDIA("short_audio.mkv"); // 3 s of video, 2 s of audio
    Player player("short_audio.mkv");

    int64_t last_pts = 0;
    for (int block = 0; block < 1500 && !player.engine.is_eof(); ++block) {
        (void)player.play_block();
        if (auto frame = player.engine.poll_video_frame()) {
            last_pts = frame->pts_ns;
        }
    }
    REQUIRE(player.engine.is_eof());
    REQUIRE(last_pts >= 2'900 * kNsPerMs);
}

TEST_CASE("Audio that starts late is heard at its own timestamp", "[regression][audio]") {
    REQUIRE_MEDIA("late_audio.mkv"); // 60 fps video from 0 s, audio from 6 s: further away
                                     // than the video queue reaches
    Player player("late_audio.mkv");

    double first_heard_at = -1.0;
    int pictures_before_audio = 0;
    for (int block = 0; block < 1500 && first_heard_at < 0.0; ++block) {
        const float sample = player.play_block().back();
        if (sample > 0.0f) {
            first_heard_at = player.position() - static_cast<double>(sample) * kRampSeconds;
        } else if (player.engine.poll_video_frame()) {
            ++pictures_before_audio;
        }
        // The silence before the audio is ready at once; the pictures need time to be decoded.
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    INFO("pictures before the audio: " << pictures_before_audio);
    REQUIRE(first_heard_at == Catch::Approx(6.0).margin(0.03));
    REQUIRE(pictures_before_audio > 200);
}

TEST_CASE("Files without audio have a running position", "[regression][video_only]") {
    REQUIRE_MEDIA("video_only.mkv");
    Player player("video_only.mkv");
    auto first = player.engine.poll_video_frame();
    for (int i = 0; i < 2000 && !first; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        first = player.engine.poll_video_frame();
    }
    REQUIRE(first);
    REQUIRE(first->sample_aspect == Catch::Approx(4.0 / 3.0).margin(0.001));
    first.reset();

    const double start = player.position();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const double later = player.position();
    REQUIRE(later - start > 0.25);
    REQUIRE(later - start < 1.0);

    player.engine.pause();
    const double paused_at = player.position();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    REQUIRE(player.position() == paused_at);

    player.engine.seek_relative_ns(2 * kNsPerSec);
    REQUIRE(player.position() == Catch::Approx(paused_at + 2.0).margin(0.001));
}

TEST_CASE("Seeking while paused shows the new picture", "[regression][seek]") {
    REQUIRE_MEDIA("sync.mkv");
    Player player("sync.mkv");
    REQUIRE(player.wait_for_picture(0) == 0);
    player.engine.pause();
    (void)player.sink->pump();

    player.engine.seek_ns(5 * kNsPerSec);
    REQUIRE(std::abs(player.wait_for_picture(4 * kNsPerSec) - 5 * kNsPerSec) <= 20 * kNsPerMs);
    for (int i = 0; i < 20; ++i) {
        REQUIRE(player.sink->pump().back() == 0.0f);
    }
    REQUIRE(player.position() == Catch::Approx(5.0).margin(0.001));
}

TEST_CASE("A caller-supplied audio sink is never replaced", "[regression][audio]") {
    REQUIRE_MEDIA("sync.mkv");
    PlaybackEngine engine(std::make_unique<FailingSink>());
    REQUIRE(engine.open(media("sync.mkv")).is_err());
    REQUIRE_FALSE(engine.is_open());
}

TEST_CASE("SRT and MP4 text subtitles are drawn", "[regression][subtitles]") {
    for (const char* name : {"sync.mkv", "movtext.mp4"}) {
        DYNAMIC_SECTION(name) {
            REQUIRE_MEDIA(name);
            Player player(name);
            REQUIRE(player.engine.stats().subtitle_track_count == 1);
            REQUIRE(player.engine.set_subtitle_track(0).is_ok());

            // Cues: 1-2 s at the bottom, 2.5-3.5 s at the top through {\an8}. MP4 text cannot
            // carry that position, so there the second cue stays at the bottom.
            const bool keeps_position = std::string_view(name) == "sync.mkv";
            constexpr uint32_t kWidth = 640;
            constexpr uint32_t kHeight = 360;
            bool bottom_seen = false;
            bool second_seen = false;
            for (int block = 0; block < 600 && player.position() < 3.8; ++block) {
                (void)player.play_block();
                (void)player.engine.poll_video_frame();
                const auto* overlay = player.engine.update_subtitles(kWidth, kHeight);
                const double now = player.position();
                if (now > 1.05 && now < 1.95 && overlay != nullptr) {
                    bottom_seen |= visible_pixels(*overlay, kHeight / 2, kHeight / 2) > 50;
                } else if (now > 2.55 && now < 3.45 && overlay != nullptr) {
                    second_seen |= visible_pixels(*overlay,
                                                  keeps_position ? 0 : kHeight / 2,
                                                  kHeight / 2) > 50;
                } else if (now < 0.95 || (now > 2.05 && now < 2.45)) {
                    REQUIRE(overlay == nullptr);
                }
            }
            REQUIRE(bottom_seen);
            REQUIRE(second_seen);
        }
    }
}

TEST_CASE("Changing the subtitle track removes the old text", "[regression][subtitles]") {
    koyuki::sub::AssRenderer renderer;
    REQUIRE(renderer.initialize().is_ok());
    REQUIRE(renderer.open_track({}, false, 1920, 1080).is_ok());
    renderer.process_packet(bytes("Old line"), 0, 5 * kNsPerSec);

    koyuki::sub::SubtitleOverlay overlay{};
    REQUIRE(renderer.render(kNsPerSec, 640, 360, overlay));
    REQUIRE(visible_pixels(overlay, 0, 360) > 0);

    REQUIRE(renderer.open_track({}, false, 1920, 1080).is_ok());
    renderer.process_packet(bytes("{\\an8}New"), 0, 5 * kNsPerSec);
    REQUIRE(renderer.render(kNsPerSec, 640, 360, overlay));
    REQUIRE(visible_pixels(overlay, 0, 180) > 0);
    REQUIRE(visible_pixels(overlay, 180, 180) == 0);
}

TEST_CASE("Text subtitles convert to ASS", "[regression][subtitles]") {
    using koyuki::sub::plain_text_to_ass;
    REQUIRE(plain_text_to_ass("a\nb") == "a\\Nb");
    REQUIRE(plain_text_to_ass("a\r\nb\r\n") == "a\\Nb");
    REQUIRE(plain_text_to_ass("<i>x</i>") == "{\\i1}x{\\i0}");
    REQUIRE(plain_text_to_ass("{\\an8}top") == "{\\an8}top");
    REQUIRE(plain_text_to_ass("{note}") == "\\{note}");
    REQUIRE(plain_text_to_ass("1 < 2 &amp; 3") == "1 < 2 & 3");
    REQUIRE(plain_text_to_ass("<unknown>") == "<unknown>");

    const std::array<uint8_t, 8> sample{0, 2, 'H', 'i', 0, 0, 0, 0};
    const auto payload = koyuki::sub::mov_text_payload(sample);
    REQUIRE(std::string(payload.begin(), payload.end()) == "Hi");
    const std::array<uint8_t, 2> blank{0, 0};
    REQUIRE(koyuki::sub::mov_text_payload(blank).empty());
    const std::array<uint8_t, 3> truncated{0, 9, 'x'};
    REQUIRE(koyuki::sub::mov_text_payload(truncated).size() <= 1);
}

TEST_CASE("Audio below the limiter knee is not changed", "[regression][dsp]") {
    using koyuki::dsp::simd::SimdBackend;
    for (const SimdBackend backend : {SimdBackend::Scalar, SimdBackend::Avx2}) {
        std::vector<float> samples;
        for (int i = -85; i <= 85; ++i) {
            samples.insert(samples.end(), 2, static_cast<float>(i) / 100.0f);
        }
        const std::vector<float> original = samples;

        koyuki::dsp::DspChain chain;
        chain.set_backend(backend);
        koyuki::dsp::AudioBufferView view{};
        view.interleaved = samples.data();
        view.frame_count = samples.size() / 2;
        view.channel_count = 2;
        view.sample_rate = 48000;
        chain.process(view);
        REQUIRE(samples == original);
    }
}

TEST_CASE("Packet queue neither blocks forever nor grows without limit", "[regression][queue]") {
    const std::atomic<bool> keep_going{false};
    const std::atomic<bool> cancelled{true};
    BoundedPacketQueue queue(2, 1024);

    for (uint64_t epoch = 0; epoch < 2; ++epoch) {
        QueuedPacket item{nullptr, epoch, PacketKind::Media};
        REQUIRE(queue.push_for(item, std::chrono::milliseconds(1), keep_going) == PushResult::Pushed);
    }
    QueuedPacket extra{nullptr, 2, PacketKind::Media};
    REQUIRE(queue.push_for(extra, std::chrono::milliseconds(1), keep_going) == PushResult::TimedOut);
    REQUIRE(queue.push_for(extra, std::chrono::seconds(10), cancelled) == PushResult::Cancelled);

    queue.push_drop_oldest(std::move(extra));
    REQUIRE(queue.size() == 2);
    REQUIRE(queue.try_pop()->seek_epoch == 1);

    queue.flush_and_push_marker(7, 42);
    const auto marker = queue.try_pop();
    REQUIRE(marker->kind == PacketKind::Flush);
    REQUIRE(marker->target_ns == 42);
    REQUIRE(queue.size() == 0);
}

TEST_CASE("WallClock follows pause and speed", "[regression][clock]") {
    koyuki::sync::WallClock clock;
    clock.start(1000, 0);
    REQUIRE(clock.now_ns(500) == 1500);
    clock.set_speed(2.0, 500);
    REQUIRE(clock.now_ns(600) == 1700);
    clock.set_paused(true, 600);
    REQUIRE(clock.now_ns(5000) == 1700);
    clock.set_paused(false, 5000);
    REQUIRE(clock.now_ns(5100) == 1900);
}

TEST_CASE("The renderer recovers after a frame it cannot use", "[regression][gpu]") {
    koyuki::gpu::VulkanRenderer renderer;
    if (renderer.initialize({}).is_err()) {
        SKIP("Vulkan 1.3 device not available");
    }
    koyuki::decode::VideoFrame unusable{};
    unusable.width = 64;
    unusable.height = 64;
    unusable.format = koyuki::decode::PixelFormat::D3D11Shared;
    REQUIRE(renderer.run_headless_convert(unusable).is_err());
    REQUIRE_FALSE(renderer.d3d11_interop_supported());

    koyuki::decode::VideoFrame usable{};
    for (const int size : {64, 128}) {
        usable.ensure_nv12(size, size);
        REQUIRE(renderer.run_headless_convert(usable).is_ok());
        usable.ensure_yuv420p10(size, size);
        REQUIRE(renderer.run_headless_convert(usable).is_ok());
    }
    REQUIRE(renderer.telemetry().validation_errors == 0);
}

TEST_CASE("Volume and mute scale what is heard and survive opening a file", "[engine][volume]") {
    REQUIRE_MEDIA("sync.mkv");
    Player player("sync.mkv");
    player.engine.seek_ns(5 * kNsPerSec); // The ramp is worth 0.25 here.
    REQUIRE(player.wait_for_picture(5 * kNsPerSec - 20 * kNsPerMs) >= 0);

    const auto level = [&] {
        for (int i = 0; i < 20; ++i) {
            (void)player.play_block();
            (void)player.engine.poll_video_frame();
        }
        return static_cast<double>(player.play_block()[0]) * kRampSeconds /
               player.position();
    };
    REQUIRE(level() == Catch::Approx(1.0).margin(0.03));
    player.engine.set_volume(0.5);
    REQUIRE(level() == Catch::Approx(0.125).margin(0.01));
    player.engine.set_volume(9.0);
    REQUIRE(player.engine.volume() == PlaybackEngine::kMaxVolume);
    player.engine.set_volume(0.5);
    player.engine.set_muted(true);
    REQUIRE(level() == 0.0);
    player.engine.set_muted(false);

    PlaybackOptions options{};
    options.enable_hw_decode = false;
    REQUIRE(player.engine.open(media("sync.mkv"), options).is_ok());
    REQUIRE(player.engine.stats().volume == 0.5);
    player.engine.seek_ns(5 * kNsPerSec);
    REQUIRE(player.wait_for_picture(5 * kNsPerSec - 20 * kNsPerMs) >= 0);
    REQUIRE(level() == Catch::Approx(0.125).margin(0.01));
}

TEST_CASE("Sound can be moved against the picture in both directions", "[engine][delay]") {
    REQUIRE_MEDIA("sync.mkv"); // 60 pictures per second, which fills the video queue fastest
    Player player("sync.mkv");
    // How far behind the clock the sound is that comes out, or NaN while there is none.
    const auto lag = [&](int blocks) {
        double result = std::nan("");
        for (int i = 0; i < blocks; ++i) {
            const double heard = static_cast<double>(player.play_block().back()) * kRampSeconds;
            (void)player.engine.poll_video_frame();
            if (heard > 0.0) {
                result = player.position() - heard;
            }
        }
        return result;
    };
    REQUIRE(lag(100) == Catch::Approx(0.0).margin(0.03));
    for (const int64_t delay_ms : {500, -500, 2000, -2000, 0}) {
        player.engine.seek_ns(4 * kNsPerSec);
        player.engine.set_audio_delay_ns(delay_ms * kNsPerMs);
        INFO("delay in ms: " << delay_ms);
        REQUIRE(player.position() == Catch::Approx(4.0).margin(0.001));
        const int64_t picture = player.wait_for_picture(0);
        REQUIRE(std::abs(picture - 4 * kNsPerSec) <= 20 * kNsPerMs);
        REQUIRE(lag(100) == Catch::Approx(static_cast<double>(delay_ms) / 1000.0).margin(0.03));
        REQUIRE(player.position() == Catch::Approx(5.0).margin(0.1));
    }
    player.engine.set_audio_delay_ns(100 * kNsPerSec);
    REQUIRE(player.engine.stats().audio_delay_ns == PlaybackEngine::kMaxDelayNs);
}

TEST_CASE("Delayed sound at the end of the file still plays", "[engine][delay]") {
    REQUIRE_MEDIA("short_audio.mkv"); // 3 s of video, 2 s of audio
    Player player("short_audio.mkv");
    player.engine.set_audio_delay_ns(1500 * kNsPerMs);
    double last_heard = 0.0;
    for (int i = 0; i < 600 && !player.engine.is_eof(); ++i) {
        const float sample = player.play_block().back();
        (void)player.engine.poll_video_frame();
        last_heard = std::max(last_heard, static_cast<double>(sample) * kRampSeconds);
    }
    REQUIRE(player.engine.is_eof());
    REQUIRE(last_heard == Catch::Approx(2.0).margin(0.05));
}

namespace {

// Rows of the picture with subtitles in them, looked at in the upper and lower half.
struct SubtitleRows {
    size_t top{0};
    size_t bottom{0};
};

SubtitleRows subtitle_rows(Player& player) {
    const koyuki::sub::SubtitleOverlay* overlay = player.engine.update_subtitles(320, 180);
    if (overlay == nullptr) {
        return {};
    }
    return {visible_pixels(*overlay, 0, 90), visible_pixels(*overlay, 90, 90)};
}

} // namespace

TEST_CASE("Subtitle files of every kind become extra tracks", "[engine][subtitles]") {
    REQUIRE_MEDIA("sync.mkv");
    const std::filesystem::path folder =
        std::filesystem::temp_directory_path() / "koyuki_subtitle_files";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    const auto write = [&folder](const char8_t* name, std::string_view text) {
        const std::filesystem::path path = folder / name;
        std::ofstream(path, std::ios::binary) << text;
        const std::u8string utf8 = path.u8string();
        return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
    };

    const std::string srt = write(u8"雪.srt",
                                  "1\r\n00:00:04,000 --> 00:00:06,000\r\n{\\an8}Hello\r\n\r\n"
                                  "2\r\n00:00:07,000 --> 00:00:08,000\r\nBottom\r\n");
    const std::string vtt =
        write(u8"a.vtt", "WEBVTT\n\n00:00:04.000 --> 00:00:06.000\nBottom <b>line</b>\n");
    const std::string ass = write(
        u8"a.ass",
        "[Script Info]\nScriptType: v4.00+\nPlayResX: 320\nPlayResY: 180\n\n[V4+ Styles]\n"
        "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
        "BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
        "BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
        "Style: Top,Arial,20,&H00FFFFFF,&H00FFFFFF,&H00000000,&H00000000,0,0,0,0,100,100,0,0,1,1,"
        "0,8,5,5,5,1\n\n[Events]\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, "
        "MarginV, Effect, Text\n"
        "Dialogue: 0,0:00:04.00,0:00:06.00,Top,,0,0,0,,Styled\n");
    const std::string text = write(u8"a.txt", "This is no subtitle file.\n");

    Player player("sync.mkv");
    PlaybackEngine& engine = player.engine;
    REQUIRE(engine.subtitle_tracks().size() == 1);
    REQUIRE(engine.add_subtitle_file(text).is_err());
    REQUIRE(engine.add_subtitle_file(media("sync.mkv")).is_err());
    REQUIRE(engine.add_subtitle_file("missing.srt").is_err());
    for (const std::string& path : {srt, vtt, ass}) {
        REQUIRE(engine.add_subtitle_file(path).is_ok());
    }
    REQUIRE(engine.stats().subtitle_track_count == 4);
    REQUIRE(engine.subtitle_tracks()[1].title == reinterpret_cast<const char*>(u8"雪.srt"));

    const auto show = [&](int32_t track, double seconds) {
        REQUIRE(engine.set_subtitle_track(track).is_ok());
        engine.seek_ns(static_cast<int64_t>(seconds * 1e9));
        REQUIRE(player.wait_for_picture(0) >= 0);
        return subtitle_rows(player);
    };
    REQUIRE((show(1, 5.0).top > 0 && show(1, 5.0).bottom == 0));
    REQUIRE((show(1, 6.5).top == 0 && show(1, 6.5).bottom == 0));
    REQUIRE((show(1, 7.5).top == 0 && show(1, 7.5).bottom > 0));
    REQUIRE((show(2, 5.0).top == 0 && show(2, 5.0).bottom > 0));
    REQUIRE((show(3, 5.0).top > 0 && show(3, 5.0).bottom == 0));

    // Later, earlier, and back to the track inside the media file
    engine.set_subtitle_delay_ns(-1500 * kNsPerMs);
    REQUIRE(show(3, 3.0).top > 0);
    engine.set_subtitle_delay_ns(1500 * kNsPerMs);
    REQUIRE(show(3, 5.0).top == 0);
    REQUIRE(show(3, 7.0).top > 0);
    REQUIRE(show(0, 7.0).top == 0);
    // The first line inside the file ends at 2 s. Reaching it now takes a longer way back.
    REQUIRE(show(0, 3.0).bottom > 0);
    engine.set_subtitle_delay_ns(0);
    REQUIRE(show(0, 1.5).bottom > 0);
    REQUIRE(show(-1, 1.5).bottom == 0);

    // Another file starts without the added tracks.
    PlaybackOptions options{};
    options.enable_hw_decode = false;
    REQUIRE(engine.open(media("sync.mkv"), options).is_ok());
    REQUIRE(engine.subtitle_tracks().size() == 1);
    std::filesystem::remove_all(folder);
}

TEST_CASE("Text in an old encoding is converted", "[subtitles]") {
    using koyuki::demux::is_valid_utf8;
    using koyuki::demux::windows_1252_to_utf8;
    REQUIRE(is_valid_utf8("plain"));
    REQUIRE(is_valid_utf8(reinterpret_cast<const char*>(u8"é雪🐇")));
    for (const char* bad : {"\xe9t\xe9", "\xc0\xaf", "\xed\xa0\x80", "\xf5\x80\x80\x80", "\xe9\x9b"}) {
        REQUIRE_FALSE(is_valid_utf8(bad));
    }
    REQUIRE(windows_1252_to_utf8("\xe9t\xe9 \x93" "a\x94 \x80") ==
            reinterpret_cast<const char*>(u8"été “a” €"));
}

TEST_CASE("Pictures can be stepped through one by one", "[engine][step]") {
    REQUIRE_MEDIA("sync.mkv"); // 60 pictures per second, a single keyframe
    Player player("sync.mkv");
    PlaybackEngine& engine = player.engine;
    REQUIRE(player.wait_for_picture(0) == 0);
    engine.step_forward(); // Does nothing while playing
    engine.pause();
    engine.seek_ns(4 * kNsPerSec);
    const int64_t first = player.wait_for_picture(0);
    REQUIRE(std::abs(first - 4 * kNsPerSec) <= 20 * kNsPerMs);

    const auto number = [first](int64_t pts_ns) {
        return static_cast<int>(std::lround(to_seconds(pts_ns - first) * 60.0));
    };
    REQUIRE_FALSE(engine.poll_video_frame());
    for (int i = 1; i <= 5; ++i) {
        engine.step_forward();
        REQUIRE(number(player.wait_for_picture(0)) == i);
        REQUIRE_FALSE(engine.poll_video_frame());
    }
    REQUIRE(player.position() == Catch::Approx(to_seconds(first) + 5.0 / 60.0).margin(0.002));
    for (int i = 4; i >= -2; --i) {
        engine.step_backward();
        REQUIRE(number(player.wait_for_picture(0)) == i);
    }

    // So far that the sound that is not being played would hold everything up
    int last = -2;
    for (int i = 0; i < 180; ++i) {
        engine.step_forward();
        int next = number(player.wait_for_picture(0));
        if (next == last) { // A long way ahead, the same picture comes once more.
            next = number(player.wait_for_picture(0));
        }
        REQUIRE(next == last + 1);
        last = next;
    }

    // Sound continues from the picture on screen.
    const double here = player.position();
    engine.play();
    REQUIRE(number(player.wait_for_picture(0)) == last);
    double heard = 0.0;
    for (int i = 0; i < 200 && heard == 0.0; ++i) {
        const auto& block = player.play_block();
        const auto it = std::find_if(block.begin(), block.end(), [](float s) { return s > 0.0f; });
        heard = it == block.end() ? 0.0 : static_cast<double>(*it) * kRampSeconds;
    }
    REQUIRE(heard == Catch::Approx(here).margin(0.03));

    // At the end there is no next picture, and going back still works.
    engine.pause();
    engine.seek_ns(9950 * kNsPerMs);
    int64_t at_end = player.wait_for_picture(0);
    for (int i = 0; i < 10; ++i) {
        engine.step_forward();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (auto frame = engine.poll_video_frame()) {
            at_end = frame->pts_ns;
        }
    }
    REQUIRE(to_seconds(at_end) == Catch::Approx(10.0 - 1.0 / 60.0).margin(0.005));
    engine.step_backward();
    REQUIRE(number(player.wait_for_picture(0)) == number(at_end) - 1);
}
