#include "app/playback_engine.hpp"
#include "app/telemetry_hud.hpp"
#include "core/logger.hpp"
#include "gpu/vulkan_renderer.hpp"

#include <SDL3/SDL.h>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <shellapi.h>
#endif

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <imgui_impl_sdl3.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

struct SdlContext {
    bool ok{false};
    SdlContext() noexcept : ok(SDL_Init(SDL_INIT_VIDEO)) {}
    ~SdlContext() noexcept {
        if (ok) {
            SDL_Quit();
        }
    }
    SdlContext(const SdlContext&) = delete;
    SdlContext& operator=(const SdlContext&) = delete;
};

struct SdlWindowDeleter {
    void operator()(SDL_Window* w) const noexcept {
        if (w != nullptr) {
            SDL_DestroyWindow(w);
        }
    }
};

using SdlWindowPtr = std::unique_ptr<SDL_Window, SdlWindowDeleter>;

constexpr int64_t kNsPerSec = 1'000'000'000LL;

// Command line arguments in UTF-8. On Windows argv has already been converted to the ANSI code
// page, which turns every character outside it into '?'.
[[nodiscard]] std::vector<std::string> utf8_arguments(int argc, char** argv) {
    std::vector<std::string> args;
#if defined(_WIN32)
    int wide_argc = 0;
    if (wchar_t** wide_argv = CommandLineToArgvW(GetCommandLineW(), &wide_argc);
        wide_argv != nullptr) {
        for (int i = 1; i < wide_argc; ++i) {
            const int size =
                WideCharToMultiByte(CP_UTF8, 0, wide_argv[i], -1, nullptr, 0, nullptr, nullptr);
            std::string arg(static_cast<size_t>(std::max(size, 1)), '\0');
            (void)WideCharToMultiByte(
                CP_UTF8, 0, wide_argv[i], -1, arg.data(), size, nullptr, nullptr);
            arg.pop_back(); // The terminator is part of `size`.
            args.push_back(std::move(arg));
        }
        LocalFree(static_cast<HLOCAL>(wide_argv));
        return args;
    }
#endif
    for (int i = 1; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }
    return args;
}

[[nodiscard]] std::string utf8_filename(const std::string& utf8_path) {
    const std::filesystem::path path(
        std::u8string(reinterpret_cast<const char8_t*>(utf8_path.data()), utf8_path.size()));
    const std::u8string name = path.filename().u8string();
    return {reinterpret_cast<const char*>(name.data()), name.size()};
}

} // namespace

int main(int argc, char** argv) {
    bool force_sw = false;
    std::string media_path;

    for (const std::string& arg : utf8_arguments(argc, argv)) {
        if (arg == "--sw") {
            force_sw = true;
        } else if (media_path.empty()) {
            media_path = arg;
        }
    }

    if (media_path.empty()) {
        std::fprintf(stderr, "Usage: koyukiplay [--sw] <local_media_file>\n");
        return 1;
    }

    const std::string filename = utf8_filename(media_path);

    SdlContext sdl;
    if (!sdl.ok) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    // Probe HW adapter LUID up front so Vulkan selects the matching physical GPU for zero-copy.
    koyuki::decode::AdapterLuid hw_luid{};
    if (!force_sw) {
        koyuki::decode::HwContext probe_hw;
        if (probe_hw.initialize().is_ok()) {
            hw_luid = probe_hw.adapter_luid();
        }
    }

    SdlWindowPtr window(SDL_CreateWindow("KoyukiPlay",
                                         1280,
                                         720,
                                         SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE |
                                             SDL_WINDOW_HIGH_PIXEL_DENSITY));
    if (!window) {
        std::fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        return 1;
    }

    koyuki::gpu::VulkanRenderer renderer;
    koyuki::gpu::VulkanInitConfig vk_cfg{};
    vk_cfg.window = window.get();
    vk_cfg.preferred_luid = hw_luid;

    auto vk_res = renderer.initialize(vk_cfg);
    if (vk_res.is_err()) {
        std::fprintf(stderr,
                     "Vulkan 1.3 renderer init failed: %.*s (code %d)\n",
                     static_cast<int>(vk_res.error().message.size()),
                     vk_res.error().message.data(),
                     vk_res.error().native_code);
        return 1;
    }

    auto imgui_res = renderer.init_imgui(window.get());
    const bool imgui_ok = imgui_res.is_ok();
    if (!imgui_ok) {
        koyuki::core::Logger::warn("app", "Dear ImGui Telemetry HUD unavailable");
    }

    koyuki::app::PlaybackEngine engine;
    koyuki::app::PlaybackOptions play_opts{};
    play_opts.enable_hw_decode = !force_sw;
    play_opts.prefer_zero_copy = renderer.d3d11_interop_supported();

    auto open_res = engine.open(media_path, play_opts);
    if (open_res.is_err()) {
        std::fprintf(stderr,
                     "Failed to open '%s': %.*s (code %d)\n",
                     media_path.c_str(),
                     static_cast<int>(open_res.error().message.size()),
                     open_res.error().message.data(),
                     open_res.error().native_code);
        renderer.shutdown();
        return 1;
    }

    const auto& info = open_res.value();
    if (info.width > 0 && info.height > 0) {
        const double scale = std::min({1.0,
                                       1280.0 / static_cast<double>(info.width),
                                       720.0 / static_cast<double>(info.height)});
        SDL_SetWindowSize(window.get(),
                          std::max(static_cast<int>(info.width * scale + 0.5), 1),
                          std::max(static_cast<int>(info.height * scale + 0.5), 1));
    }

    // Detect actual monitor refresh rate for Display-Aware 23.976 fps Frame Pacer.
    const SDL_DisplayID display_id = SDL_GetDisplayForWindow(window.get());
    if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(display_id);
        mode != nullptr && mode->refresh_rate > 0.0f) {
        engine.configure_display_hz(static_cast<double>(mode->refresh_rate));
    }

    koyuki::app::TelemetryHud hud;
    // Keep presented VideoFrame handles alive across Vulkan's kFramesInFlight=2 pipeline so
    // the decoder never overwrites a D3D11 shared surface or staging plane while GPU reads it.
    std::array<koyuki::core::FramePool<koyuki::decode::VideoFrame>::Handle, 3> in_flight_frames_{};
    size_t in_flight_idx = 0;
    // Newest picture that could not be shown because the window is minimized.
    koyuki::core::FramePool<koyuki::decode::VideoFrame>::Handle held_frame{};
    bool fullscreen = false;
    bool running = true;

    uint64_t last_title_ms = SDL_GetTicks();
    uint64_t fps_window_start_ms = last_title_ms;
    uint32_t fps_frames = 0;
    double render_fps = 0.0;

    while (running) {
        SDL_Event event{};
        while (SDL_PollEvent(&event)) {
            if (imgui_ok) {
                ImGui_ImplSDL3_ProcessEvent(&event);
            }

            if (event.type == SDL_EVENT_QUIT) {
                running = false;
            } else if (event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED ||
                       event.type == SDL_EVENT_WINDOW_RESIZED) {
                renderer.notify_resize(static_cast<uint32_t>(event.window.data1),
                                       static_cast<uint32_t>(event.window.data2));
            } else if (event.type == SDL_EVENT_KEY_DOWN) {
                const SDL_Keycode key = event.key.key;
                const bool shift = (event.key.mod & SDL_KMOD_SHIFT) != 0;

                if (key == SDLK_Q || key == SDLK_ESCAPE) {
                    running = false;
                } else if (key == SDLK_SPACE) {
                    engine.toggle_pause();
                } else if (key == SDLK_LEFT) {
                    engine.seek_relative_ns(shift ? -1 * kNsPerSec : -5 * kNsPerSec);
                } else if (key == SDLK_RIGHT) {
                    engine.seek_relative_ns(shift ? 1 * kNsPerSec : 5 * kNsPerSec);
                } else if (key == SDLK_PAGEUP) {
                    (void)engine.next_chapter();
                } else if (key == SDLK_PAGEDOWN) {
                    (void)engine.previous_chapter();
                } else if (key == SDLK_A) {
                    engine.cycle_audio_track();
                } else if (key == SDLK_S) {
                    engine.cycle_subtitle_track();
                } else if (key == SDLK_V) {
                    renderer.cycle_shader_mode();
                } else if (key == SDLK_N) {
                    engine.toggle_night_mode();
                } else if (key == SDLK_T) {
                    engine.toggle_temporal_interpolation();
                } else if (key == SDLK_F) {
                    fullscreen = !fullscreen;
                    SDL_SetWindowFullscreen(window.get(), fullscreen);
                    renderer.notify_resize(0, 0);
                } else if (key == SDLK_I) {
                    hud.toggle();
                } else if (key == SDLK_LEFTBRACKET) {
                    engine.set_speed(engine.stats().speed - 0.25);
                } else if (key == SDLK_RIGHTBRACKET) {
                    engine.set_speed(engine.stats().speed + 0.25);
                }
            }
        }

        const int64_t tick_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                    std::chrono::steady_clock::now().time_since_epoch())
                                    .count();
        engine.on_display_tick(tick_ns);

        if (engine.is_eof()) {
            running = false;
        }

        auto frame = engine.poll_video_frame();
        if ((SDL_GetWindowFlags(window.get()) & SDL_WINDOW_MINIMIZED) != 0) {
            // There is no vsync to wait for, so this loop would otherwise use a whole CPU core.
            if (frame) {
                held_frame = std::move(frame);
            }
            SDL_Delay(10);
            continue;
        }
        if (!frame) {
            frame = std::move(held_frame);
        }
        held_frame.reset();

        const uint32_t sub_w = renderer.video_area_width() > 0 ? renderer.video_area_width() : 1280u;
        const uint32_t sub_h =
            renderer.video_area_height() > 0 ? renderer.video_area_height() : 720u;
        const auto* subtitle_overlay = engine.update_subtitles(sub_w, sub_h);
        const float blend_alpha = engine.compute_blend_alpha();
        const auto st = engine.stats();
        const auto gpu_tel = renderer.telemetry();

        if (imgui_ok) {
            hud.build_frame(filename, info, st, gpu_tel, render_fps);
        }

        auto render_res = renderer.render_frame(
            frame ? frame.get() : nullptr,
            subtitle_overlay,
            blend_alpha,
            imgui_ok ? &koyuki::app::TelemetryHud::record_vulkan_draw_data : nullptr,
            nullptr);
        if (render_res.is_err()) {
            koyuki::core::Logger::error("gpu.vk", render_res.error().message);
        }
        if (!renderer.d3d11_interop_supported()) {
            engine.disable_zero_copy();
        }
        if (render_res.is_err() || renderer.swapchain_width() == 0) {
            SDL_Delay(10); // Nothing was presented, so nothing waited for vsync.
        }

        // Retain the submitted frame for 3 vsync ticks (> kFramesInFlight=2) before releasing
        // its FramePool / D3D11 shared surface slot back to the video decoder thread.
        in_flight_frames_[in_flight_idx] = std::move(frame);
        in_flight_idx = (in_flight_idx + 1u) % in_flight_frames_.size();

        ++fps_frames;
        const uint64_t now_ms = SDL_GetTicks();
        if (now_ms - fps_window_start_ms >= 500) {
            render_fps = (static_cast<double>(fps_frames) * 1000.0) /
                         static_cast<double>(now_ms - fps_window_start_ms);
            fps_frames = 0;
            fps_window_start_ms = now_ms;
        }

        if (now_ms - last_title_ms >= 250) {
            last_title_ms = now_ms;
            char title[1024]{}; // Longest NTFS name (765 bytes in UTF-8) plus the statistics
            std::snprintf(title,
                          sizeof(title),
                          "KoyukiPlay — %s %s| %s | %.2fx | drift %+.1f ms | GPU %.2f ms",
                          filename.c_str(),
                          st.paused ? "[PAUSED] " : "",
                          st.hw_decode_active ? (st.zero_copy_active ? "HW-ZC" : "HW") : "SW",
                          st.speed,
                          st.av_drift_ms,
                          gpu_tel.yuv_pass_ms);
            SDL_SetWindowTitle(window.get(), title);
        }
    }

    held_frame.reset();
    for (auto& h : in_flight_frames_) {
        h.reset();
    }
    engine.close();
    renderer.shutdown();
    return 0;
}
