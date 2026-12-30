#include "app/playback_engine.hpp"
#include "audio/null_audio_sink.hpp"
#include "subtitles/ass_renderer.hpp"
#include "sync/frame_pacer.hpp"

#include "subtitle_blend_frag_spv.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string_view>
#include <thread>

using koyuki::app::PlaybackEngine;
using koyuki::app::PlaybackOptions;
using koyuki::audio::NullAudioSink;
using koyuki::sub::AssRenderer;
using koyuki::sub::SubtitleOverlay;
using koyuki::sync::FramePacer;

namespace {

constexpr int64_t kNsPerMs = 1'000'000LL;
constexpr int64_t kNsPerSec = 1'000'000'000LL;

std::filesystem::path anime_chapters_dual_ass_mkv() {
    return std::filesystem::path(KOYUKI_TEST_MEDIA_DIR) / "phase3_anime_chapters_dual_ass.mkv";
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

TEST_CASE("Subtitle blend SPIR-V shader has valid magic header", "[phase3][shaders]") {
    REQUIRE(koyuki::gpu::shaders::subtitle_blend_frag_spv.size() > 16);
    REQUIRE(koyuki::gpu::shaders::subtitle_blend_frag_spv[0] == 0x07230203u);
}

TEST_CASE("FramePacer detects 23.976fps@60Hz mismatch, computes blend alpha, and measures jitter",
          "[phase3][pacer]") {
    FramePacer pacer;
    pacer.configure(60.0, 23.976);
    REQUIRE(pacer.has_pulldown_mismatch());

    pacer.configure(120.0, 24.0);
    REQUIRE_FALSE(pacer.has_pulldown_mismatch());

    pacer.configure(60.0, 23.976);
    pacer.on_video_frame(0);
    pacer.on_video_frame(41'708'333LL); // 1 frame at 23.976 fps

    // Disabled -> always returns crisp 1.0f
    pacer.set_interpolation_enabled(false);
    REQUIRE(pacer.compute_blend_alpha(20'854'166LL) == Catch::Approx(1.0f));

    // Enabled -> ramps smoothly across the frame interval
    pacer.set_interpolation_enabled(true);
    REQUIRE(pacer.compute_blend_alpha(0) == Catch::Approx(0.0f));
    REQUIRE(pacer.compute_blend_alpha(20'854'166LL) == Catch::Approx(0.5f).margin(0.01f));
    REQUIRE(pacer.compute_blend_alpha(41'708'333LL) == Catch::Approx(1.0f));

    // Seek discontinuity (> 150 ms) snaps cleanly to 1.0f without ghosting
    pacer.on_video_frame(5'000'000'000LL);
    REQUIRE(pacer.compute_blend_alpha(2'500'000'000LL) == Catch::Approx(1.0f));

    // Steady 60 Hz ticks -> near-zero jitter
    pacer.reset();
    pacer.configure(60.0, 23.976);
    constexpr int64_t kTick60Hz = 16'666'667LL;
    for (int i = 0; i < 40; ++i) {
        pacer.on_display_tick(static_cast<int64_t>(i) * kTick60Hz);
    }
    REQUIRE(pacer.frame_jitter_ms() < 0.05);
}

TEST_CASE("AssRenderer rasterizes fansub ASS karaoke/typesetting cleanly into premultiplied RGBA8",
          "[phase3][subtitles]") {
    AssRenderer renderer;
    REQUIRE(renderer.initialize().is_ok());

    const std::string_view ass_header =
        "[Script Info]\n"
        "ScriptType: v4.00+\n"
        "PlayResX: 1920\n"
        "PlayResY: 1080\n"
        "[V4+ Styles]\n"
        "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
        "BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
        "BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
        "Style: Default,Arial,72,&H00FFFFFF,&H000088FF,&H00101010,&H80000000,"
        "-1,0,0,0,100,100,0,0,1,4,2,2,40,40,40,1\n"
        "[Events]\n"
        "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n";

    const auto hdr_span =
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(ass_header.data()), ass_header.size());
    REQUIRE(renderer.open_track(hdr_span, true, 1920, 1080).is_ok());

    const std::string_view karaoke_chunk =
        "0,0,Default,,0,0,0,,{\\k30}Ko{\\k30}yu{\\k40}kiPlay {\\b1}ASS Karaoke";
    renderer.process_packet(
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(karaoke_chunk.data()),
                                 karaoke_chunk.size()),
        500 * kNsPerMs,
        2000 * kNsPerMs);

    SubtitleOverlay overlay{};

    // Before start -> empty
    (void)renderer.render(100 * kNsPerMs, 1280, 720, overlay);
    REQUIRE_FALSE(overlay.has_content);

    // During active karaoke -> non-empty pixels & valid dirty rect
    const bool changed_first = renderer.render(800 * kNsPerMs, 1280, 720, overlay);
    REQUIRE(changed_first);
    REQUIRE(overlay.has_content);
    REQUIRE(overlay.dirty.width > 0);
    REQUIRE(overlay.dirty.height > 0);

    size_t non_zero_alpha = 0;
    for (size_t i = 3; i < overlay.rgba.size(); i += 4) {
        if (overlay.rgba[i] > 0) {
            ++non_zero_alpha;
        }
    }
    REQUIRE(non_zero_alpha > 200);

    // Identical timestamp -> detect_change == 0 (zero redundant GPU upload)
    const bool changed_repeat = renderer.render(800 * kNsPerMs, 1280, 720, overlay);
    REQUIRE_FALSE(changed_repeat);

    // After event end -> overlay clears cleanly
    const bool changed_clear = renderer.render(3000 * kNsPerMs, 1280, 720, overlay);
    REQUIRE(changed_clear);
    REQUIRE_FALSE(overlay.has_content);
}

TEST_CASE("Phase 3 Anime MKV supports chapters, GPU ASS subtitles, and <150ms track switching",
          "[phase3][anime]") {
    const auto mkv_path = anime_chapters_dual_ass_mkv();
    if (!std::filesystem::exists(mkv_path)) {
        SKIP("Local Phase 3 anime MKV not generated at " << mkv_path.string());
    }

    auto sink = std::make_unique<NullAudioSink>();
    NullAudioSink* raw_sink = sink.get();

    PlaybackEngine engine(std::move(sink));
    PlaybackOptions opts{};
    opts.enable_hw_decode = false; // Deterministic SW decode across headless & GPU runners
    opts.enable_subtitles = true;

    auto open_res = engine.open(mkv_path.string(), opts);
    REQUIRE(open_res.is_ok());

    const auto& info = open_res.value();
    REQUIRE(info.chapters.size() == 3);
    REQUIRE(info.chapters[0].title == "Cold Open");
    REQUIRE(info.chapters[1].title == "Opening (OP)");
    REQUIRE(info.chapters[2].title == "Episode Part A");
    REQUIRE(info.audio_tracks.size() == 2);
    REQUIRE(info.subtitle_tracks.size() == 2);
    REQUIRE(wait_for_preroll(engine, std::chrono::seconds(3)));

    // 1. Play 23.976 fps with active ASS subtitle overlay & verify zero dropped frames.
    engine.configure_display_hz(60.0);
    engine.set_temporal_interpolation(true);

    int frames = 0;
    bool saw_subtitles = false;
    double max_abs_drift_ms = 0.0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (frames < 18 && std::chrono::steady_clock::now() < deadline) {
        raw_sink->pump_frames(240);
        if (auto frame = engine.poll_video_frame()) {
            max_abs_drift_ms = std::max(max_abs_drift_ms, std::abs(engine.stats().av_drift_ms));
            ++frames;
        }
        if (const auto* sub = engine.update_subtitles(1280, 720); sub != nullptr && sub->has_content) {
            saw_subtitles = true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    REQUIRE(frames >= 14);
    REQUIRE(saw_subtitles);
    REQUIRE(max_abs_drift_ms <= 15.0);
    REQUIRE(engine.stats().dropped_frames == 0);
    REQUIRE(engine.stats().pacer.pulldown_mismatch);

    // 2. Runtime audio track switch (< 150 ms) without losing playback sync.
    const auto audio_sw_start = std::chrono::steady_clock::now();
    REQUIRE(engine.set_audio_track(1).is_ok());
    const auto audio_sw_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - audio_sw_start)
                                 .count();
    REQUIRE(audio_sw_ms < 150);
    REQUIRE(engine.stats().active_audio_track == 1);

    // 3. Runtime subtitle track switch (< 150 ms) & disable (-1).
    const auto sub_sw_start = std::chrono::steady_clock::now();
    REQUIRE(engine.set_subtitle_track(1).is_ok());
    const auto sub_sw_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - sub_sw_start)
                               .count();
    REQUIRE(sub_sw_ms < 150);
    REQUIRE(engine.stats().active_subtitle_track == 1);

    REQUIRE(engine.set_subtitle_track(-1).is_ok());
    REQUIRE(engine.stats().active_subtitle_track == -1);
    REQUIRE(engine.update_subtitles(1280, 720) == nullptr);

    // 4. MKV chapter navigation (PgUp / PgDn)
    REQUIRE(engine.next_chapter());
    for (int i = 0; i < 20; ++i) {
        raw_sink->pump_frames(240);
        (void)engine.poll_video_frame();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    REQUIRE(engine.previous_chapter());

    // Confirm playback stays alive and synchronized after track switches & chapter jumps.
    int post_frames = 0;
    const auto post_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (post_frames < 5 && std::chrono::steady_clock::now() < post_deadline) {
        raw_sink->pump_frames(240);
        if (auto frame = engine.poll_video_frame()) {
            ++post_frames;
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    REQUIRE(post_frames >= 3);

    engine.close();
}
