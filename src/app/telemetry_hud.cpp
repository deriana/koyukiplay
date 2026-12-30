#include "app/telemetry_hud.hpp"

#include "app/time_text.hpp"
#include "app/ui/theme.hpp"

#include <algorithm>
#include <cstdarg>

namespace koyuki::app {

namespace {

void row(const char* label, const char* format, ...) IM_FMTARGS(2);
void row(const char* label, const char* format, ...) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextDisabled("%s", label);
    ImGui::TableNextColumn();
    std::va_list args;
    va_start(args, format);
    ImGui::TextV(format, args);
    va_end(args);
}

[[nodiscard]] int length(std::string_view text) noexcept {
    return static_cast<int>(text.size());
}

[[nodiscard]] const char* language_name(const std::string& language) noexcept {
    return language.empty() ? "unknown" : language.c_str();
}

} // namespace

void TelemetryHud::draw(std::string_view filename,
                        const demux::MediaInfo& media_info,
                        const std::vector<demux::SubtitleTrackInfo>& subtitle_tracks,
                        const PlaybackStats& st,
                        const gpu::GpuTelemetry& gpu,
                        double render_fps,
                        double ui_ms) const {
    if (!visible_) {
        return;
    }
    const ImGuiViewport& viewport = *ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(
        ImVec2(viewport.WorkPos.x + ui::px(12.0f), viewport.WorkPos.y + ui::px(12.0f)));
    ImGui::SetNextWindowSize(ImVec2(std::min(ui::px(480.0f), viewport.WorkSize.x * 0.9f), 0.0f));
    ImGui::SetNextWindowBgAlpha(0.88f);
    constexpr ImGuiWindowFlags kFlags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoInputs |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoNav;

    ImGui::PushFont(nullptr, ui::kSmallTextSize);
    if (ImGui::Begin("##telemetry", nullptr, kFlags) &&
        ImGui::BeginTable("##rows", 2, ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthFixed, ui::px(84.0f));
        ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch);

        const TimeText position(st.position_ns);
        const TimeText duration(st.duration_ns);
        row("File", "%.*s", length(filename), filename.data());
        row("Video",
            "%dx%d, %.3f fps, %s",
            media_info.width,
            media_info.height,
            media_info.fps,
            media_info.video_codec.c_str());
        row("Audio",
            "%d Hz, %d channels, %s",
            media_info.sample_rate,
            media_info.channels,
            media_info.audio_codec.c_str());
        row("Time",
            "%s / %s at %.2fx%s",
            position.c_str(),
            duration.c_str(),
            st.speed,
            st.paused ? ", paused" : "");

        const char* decode_mode = "CPU";
        if (st.hw_decode_active) {
            decode_mode = st.zero_copy_active ? "GPU, zero-copy (D3D11VA to Vulkan)"
                                              : "GPU, copied (D3D11VA)";
        }
        const auto pixel_format = decode::pixel_format_name(st.pixel_format);
        const auto color_space = decode::color_space_name(st.color_space);
        const auto transfer = decode::color_transfer_name(st.color_transfer);
        row("Decode", "%s", decode_mode);
        row("Format",
            "%.*s, %.*s %.*s",
            length(pixel_format),
            pixel_format.data(),
            length(color_space),
            color_space.data(),
            length(transfer),
            transfer.data());

        const auto shader = gpu::shader_mode_name(gpu.shader_mode);
        row("Render", "%.1f fps, UI %.2f ms", render_fps, ui_ms);
        row("GPU time", "colour %.3f ms, upscale %.3f ms", gpu.yuv_pass_ms, gpu.upscale_pass_ms);
        row("Upscaler", "%.*s", length(shader), shader.data());
        row("Display",
            "%.1f Hz, jitter %.2f ms, interpolation %s",
            st.pacer.display_hz,
            st.pacer.frame_jitter_ms,
            st.pacer.interpolation_enabled ? "on" : "off");
        row("Output",
            "%.*s, %s, night mode %s",
            length(st.audio_backend),
            st.audio_backend.data(),
            st.simd_avx2_active ? "AVX2" : "scalar",
            st.night_mode_enabled ? "on" : "off");
        row("A/V sync",
            "%+.2f ms, %llu dropped",
            st.av_drift_ms,
            static_cast<unsigned long long>(st.dropped_frames));
        row("Buffers",
            "video %u / %d, audio %u%%",
            st.video_queue_fill,
            static_cast<int>(PlaybackEngine::kVideoQueueSlots),
            st.audio_ring_fill_pct);

        if (st.active_chapter >= 0 &&
            static_cast<size_t>(st.active_chapter) < media_info.chapters.size()) {
            row("Chapter",
                "%d / %d, %s",
                st.active_chapter + 1,
                st.chapter_count,
                media_info.chapters[static_cast<size_t>(st.active_chapter)].title.c_str());
        }
        if (st.active_audio_track >= 0 &&
            static_cast<size_t>(st.active_audio_track) < media_info.audio_tracks.size()) {
            const auto& track = media_info.audio_tracks[static_cast<size_t>(st.active_audio_track)];
            row("Audio track",
                "%d / %d, %s, %s",
                st.active_audio_track + 1,
                st.audio_track_count,
                language_name(track.language),
                track.codec.c_str());
        }
        if (st.active_subtitle_track >= 0 &&
            static_cast<size_t>(st.active_subtitle_track) < subtitle_tracks.size()) {
            const auto& track = subtitle_tracks[static_cast<size_t>(st.active_subtitle_track)];
            row("Subtitle",
                "%d / %d, %s, %s",
                st.active_subtitle_track + 1,
                st.subtitle_track_count,
                language_name(track.language),
                track.codec.c_str());
        } else {
            row("Subtitle", "off, %d available", st.subtitle_track_count);
        }

        row("GPU", "%s", gpu.adapter_name.empty() ? "unknown" : gpu.adapter_name.c_str());
        if (gpu.validation_enabled) {
            row("Vulkan",
                "%llu validation errors",
                static_cast<unsigned long long>(gpu.validation_errors));
        }
        ImGui::EndTable();
    }
    ImGui::End();
    ImGui::PopFont();
}

} // namespace koyuki::app
