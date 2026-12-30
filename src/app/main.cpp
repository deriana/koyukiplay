#include "app/playback_engine.hpp"
#include "core/logger.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>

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

struct SdlRendererDeleter {
    void operator()(SDL_Renderer* r) const noexcept {
        if (r != nullptr) {
            SDL_DestroyRenderer(r);
        }
    }
};

struct SdlTextureDeleter {
    void operator()(SDL_Texture* t) const noexcept {
        if (t != nullptr) {
            SDL_DestroyTexture(t);
        }
    }
};

using SdlWindowPtr = std::unique_ptr<SDL_Window, SdlWindowDeleter>;
using SdlRendererPtr = std::unique_ptr<SDL_Renderer, SdlRendererDeleter>;
using SdlTexturePtr = std::unique_ptr<SDL_Texture, SdlTextureDeleter>;

constexpr int64_t kNsPerSec = 1'000'000'000LL;

[[nodiscard]] SDL_FRect compute_letterbox_rect(int win_w, int win_h, int vid_w, int vid_h) noexcept {
    if (win_w <= 0 || win_h <= 0 || vid_w <= 0 || vid_h <= 0) {
        return SDL_FRect{0.0f, 0.0f, static_cast<float>(win_w), static_cast<float>(win_h)};
    }
    const float win_aspect = static_cast<float>(win_w) / static_cast<float>(win_h);
    const float vid_aspect = static_cast<float>(vid_w) / static_cast<float>(vid_h);

    float dst_w = static_cast<float>(win_w);
    float dst_h = static_cast<float>(win_h);
    if (win_aspect > vid_aspect) {
        dst_w = dst_h * vid_aspect;
    } else {
        dst_h = dst_w / vid_aspect;
    }
    const float x = (static_cast<float>(win_w) - dst_w) * 0.5f;
    const float y = (static_cast<float>(win_h) - dst_h) * 0.5f;
    return SDL_FRect{x, y, dst_w, dst_h};
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "Usage: koyukiplay <local_media_file>\n");
        return 1;
    }

    const std::string media_path = argv[1];
    const std::string filename = std::filesystem::path(media_path).filename().string();

    SdlContext sdl;
    if (!sdl.ok) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    koyuki::app::PlaybackEngine engine;
    auto open_res = engine.open(media_path);
    if (open_res.is_err()) {
        std::fprintf(stderr,
                     "Failed to open '%s': %.*s (code %d)\n",
                     media_path.c_str(),
                     static_cast<int>(open_res.error().message.size()),
                     open_res.error().message.data(),
                     open_res.error().native_code);
        return 1;
    }

    const auto& info = open_res.value();
    const int init_w = info.width > 0 ? std::min(info.width, 1280) : 1280;
    const int init_h = info.height > 0 ? std::min(info.height, 720) : 720;

    SdlWindowPtr window(SDL_CreateWindow(
        "KoyukiPlay", init_w, init_h, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY));
    if (!window) {
        std::fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        return 1;
    }

    SdlRendererPtr renderer(SDL_CreateRenderer(window.get(), nullptr));
    if (!renderer) {
        std::fprintf(stderr, "SDL_CreateRenderer failed: %s\n", SDL_GetError());
        return 1;
    }
    SDL_SetRenderVSync(renderer.get(), 1);

    SdlTexturePtr texture{};
    int tex_w = 0;
    int tex_h = 0;
    bool fullscreen = false;
    bool running = true;
    uint64_t last_title_update_ms = 0;

    while (running) {
        SDL_Event event{};
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_EVENT_QUIT) {
                running = false;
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
                } else if (key == SDLK_F) {
                    fullscreen = !fullscreen;
                    SDL_SetWindowFullscreen(window.get(), fullscreen);
                } else if (key == SDLK_LEFTBRACKET) {
                    engine.set_speed(engine.stats().speed - 0.25);
                } else if (key == SDLK_RIGHTBRACKET) {
                    engine.set_speed(engine.stats().speed + 0.25);
                }
            }
        }

        if (auto frame = engine.poll_video_frame()) {
            if (!texture || tex_w != frame->width || tex_h != frame->height) {
                texture.reset(SDL_CreateTexture(renderer.get(),
                                                SDL_PIXELFORMAT_IYUV,
                                                SDL_TEXTUREACCESS_STREAMING,
                                                frame->width,
                                                frame->height));
                tex_w = frame->width;
                tex_h = frame->height;
            }

            if (texture) {
                SDL_UpdateYUVTexture(texture.get(),
                                     nullptr,
                                     frame->y_plane(),
                                     frame->y_stride,
                                     frame->u_plane(),
                                     frame->u_stride,
                                     frame->v_plane(),
                                     frame->v_stride);
            }
        }

        SDL_SetRenderDrawColor(renderer.get(), 10, 10, 12, 255);
        SDL_RenderClear(renderer.get());
        if (texture) {
            int win_w = 0;
            int win_h = 0;
            SDL_GetRenderOutputSize(renderer.get(), &win_w, &win_h);
            const SDL_FRect dst = compute_letterbox_rect(win_w, win_h, tex_w, tex_h);
            SDL_RenderTexture(renderer.get(), texture.get(), nullptr, &dst);
        }
        SDL_RenderPresent(renderer.get());

        const uint64_t now_ms = SDL_GetTicks();
        if (now_ms - last_title_update_ms >= 250) {
            last_title_update_ms = now_ms;
            const auto st = engine.stats();
            char title[256]{};
            std::snprintf(title,
                          sizeof(title),
                          "KoyukiPlay — %s %s| %.2fx | drift %+.1f ms | drop %llu",
                          filename.c_str(),
                          st.paused ? "[PAUSED] " : "",
                          st.speed,
                          st.av_drift_ms,
                          static_cast<unsigned long long>(st.dropped_frames));
            SDL_SetWindowTitle(window.get(), title);
        }

        if (engine.is_eof()) {
            running = false;
        }
    }

    engine.close();
    return 0;
}
