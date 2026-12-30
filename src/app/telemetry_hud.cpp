#include "app/telemetry_hud.hpp"

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <cstdio>

namespace koyuki::app {

namespace {

void format_time(int64_t ns, char* buf, size_t buf_size) noexcept {
    if (ns < 0) {
        ns = 0;
    }
    const int64_t total_sec = ns / 1'000'000'000LL;
    const int64_t hours = total_sec / 3600;
    const int64_t mins = (total_sec % 3600) / 60;
    const int64_t secs = total_sec % 60;
    if (hours > 0) {
        std::snprintf(buf, buf_size, "%02lld:%02lld:%02lld", hours, mins, secs);
    } else {
        std::snprintf(buf, buf_size, "%02lld:%02lld", mins, secs);
    }
}

} // namespace

void TelemetryHud::build_frame(std::string_view filename,
                               const demux::MediaInfo& media_info,
                               const PlaybackStats& st,
                               const gpu::GpuTelemetry& gpu,
                               double render_fps) const {
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();

    if (visible_) {
        ImGui::SetNextWindowPos(ImVec2(14.0f, 14.0f), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(370.0f, 0.0f), ImGuiCond_Always);
        constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                           ImGuiWindowFlags_NoCollapse |
                                           ImGuiWindowFlags_AlwaysAutoResize |
                                           ImGuiWindowFlags_NoSavedSettings;

        if (ImGui::Begin("KoyukiPlay Telemetry  [I]", nullptr, flags)) {
            char pos_buf[32]{};
            char dur_buf[32]{};
            format_time(st.position_ns, pos_buf, sizeof(pos_buf));
            format_time(st.duration_ns, dur_buf, sizeof(dur_buf));

            ImGui::Text("File     : %.*s", static_cast<int>(filename.size()), filename.data());
            ImGui::Text("Video    : %dx%d @ %.3f fps (%s)",
                        media_info.width,
                        media_info.height,
                        media_info.fps,
                        media_info.video_codec.c_str());
            ImGui::Text("Audio    : %d Hz %dch (%s)",
                        media_info.sample_rate,
                        media_info.channels,
                        media_info.audio_codec.c_str());
            ImGui::Text("Time     : %s / %s  (%.2fx) %s",
                        pos_buf,
                        dur_buf,
                        st.speed,
                        st.paused ? "[PAUSED]" : "");

            ImGui::Separator();

            const char* decode_mode = "SW Multi-Thread";
            if (st.hw_decode_active) {
                decode_mode = st.zero_copy_active ? "HW Zero-Copy (D3D11VA -> Vulkan)"
                                                  : "HW Transfer (D3D11VA)";
            }
            const auto pix_name = decode::pixel_format_name(st.pixel_format);
            const auto cs_name = decode::color_space_name(st.color_space);
            const auto trc_name = decode::color_transfer_name(st.color_transfer);

            ImGui::Text("Decode   : %s", decode_mode);
            ImGui::Text("Format   : %.*s | %.*s %.*s",
                        static_cast<int>(pix_name.size()),
                        pix_name.data(),
                        static_cast<int>(cs_name.size()),
                        cs_name.data(),
                        static_cast<int>(trc_name.size()),
                        trc_name.data());

            ImGui::Separator();

            const auto shader_name = gpu::shader_mode_name(gpu.shader_mode);
            ImGui::Text("Render   : %.1f FPS  |  YUV %.3f ms  |  Upscale %.3f ms",
                        render_fps,
                        gpu.yuv_pass_ms,
                        gpu.upscale_pass_ms);
            ImGui::Text("Shader[V]: %.*s  |  Pacer %.1f Hz (Jitter %.2f ms, Interp %s [T])",
                        static_cast<int>(shader_name.size()),
                        shader_name.data(),
                        st.pacer.display_hz,
                        st.pacer.frame_jitter_ms,
                        st.pacer.interpolation_enabled ? "ON" : "OFF");
            ImGui::Text("DSP      : %.*s | SIMD %s | Night DRC [N]: %s",
                        static_cast<int>(st.audio_backend.size()),
                        st.audio_backend.data(),
                        st.simd_avx2_active ? "AVX2" : "Scalar",
                        st.night_mode_enabled ? "ON" : "OFF");
            ImGui::Text("A/V Drift: %+.2f ms  |  Dropped: %llu",
                        st.av_drift_ms,
                        static_cast<unsigned long long>(st.dropped_frames));
            ImGui::Text("Queues   : Video %u / %zu  |  Audio Ring %u%%",
                        st.video_queue_fill,
                        PlaybackEngine::kVideoQueueSlots,
                        st.audio_ring_fill_pct);

            ImGui::Separator();

            if (st.chapter_count > 0 && st.active_chapter >= 0 &&
                static_cast<size_t>(st.active_chapter) < media_info.chapters.size()) {
                ImGui::Text("Chapter  : [%d/%d] %s  (PgUp/PgDn)",
                            st.active_chapter + 1,
                            st.chapter_count,
                            media_info.chapters[static_cast<size_t>(st.active_chapter)].title.c_str());
            } else {
                ImGui::Text("Chapter  : None");
            }

            if (st.audio_track_count > 0 && st.active_audio_track >= 0 &&
                static_cast<size_t>(st.active_audio_track) < media_info.audio_tracks.size()) {
                const auto& at =
                    media_info.audio_tracks[static_cast<size_t>(st.active_audio_track)];
                ImGui::Text("Audio [A]: [%d/%d] %s (%s %dch)",
                            st.active_audio_track + 1,
                            st.audio_track_count,
                            at.language.empty() ? "und" : at.language.c_str(),
                            at.codec.c_str(),
                            at.channels);
            }

            if (st.subtitle_track_count > 0) {
                if (st.active_subtitle_track >= 0 &&
                    static_cast<size_t>(st.active_subtitle_track) <
                        media_info.subtitle_tracks.size()) {
                    const auto& sub_t =
                        media_info.subtitle_tracks[static_cast<size_t>(st.active_subtitle_track)];
                    ImGui::Text("Sub   [S]: [%d/%d] %s (%s)",
                                st.active_subtitle_track + 1,
                                st.subtitle_track_count,
                                sub_t.language.empty() ? "und" : sub_t.language.c_str(),
                                sub_t.codec.c_str());
                } else {
                    ImGui::Text("Sub   [S]: Off (%d available)", st.subtitle_track_count);
                }
            } else {
                ImGui::Text("Sub   [S]: None");
            }

            ImGui::Separator();

            ImGui::Text("GPU      : %s",
                        gpu.adapter_name.empty() ? "Unknown" : gpu.adapter_name.c_str());
            ImGui::Text("Vulkan   : 1.3 Dynamic Rendering  |  ValErr: %llu%s",
                        static_cast<unsigned long long>(gpu.validation_errors),
                        gpu.validation_enabled ? "" : " (layers off)");
        }
        ImGui::End();
    }

    ImGui::Render();
}

void TelemetryHud::record_vulkan_draw_data(void* vk_command_buffer, void* /*user_data*/) {
    ImDrawData* draw_data = ImGui::GetDrawData();
    if (draw_data != nullptr && draw_data->CmdListsCount > 0) {
        ImGui_ImplVulkan_RenderDrawData(draw_data, static_cast<VkCommandBuffer>(vk_command_buffer));
    }
}

} // namespace koyuki::app
