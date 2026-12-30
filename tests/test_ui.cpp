// Drives the real window with made-up input and looks at the result. Pictures of every step are
// written to KOYUKI_UI_SHOTS_DIR. Needs a desktop and a GPU with Vulkan 1.3; skipped otherwise.
#include "app/image_writer.hpp"
#include "app/player_app.hpp"
#include "app/utf8_path.hpp"
#include "audio/silent_audio_sink.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <imgui.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

using koyuki::app::PlayerApp;
using koyuki::app::PlayerAppConfig;
using koyuki::app::PlayerState;

namespace {

std::string media(const char* name) {
    return koyuki::app::path_to_utf8(std::filesystem::path(KOYUKI_REGRESSION_MEDIA_DIR) /
                                     koyuki::app::path_from_utf8(name));
}

#define REQUIRE_MEDIA(name)                                                                        \
    if (!std::filesystem::exists(media(name))) {                                                   \
        SKIP("Regression media not generated (ffmpeg executable not found): " << (name));          \
    }

class Driver {
public:
    explicit Driver(PlayerAppConfig config = {}) {
        config.before_ui_frame = [this]() { feed_input(); };
        auto res = app.initialize(std::move(config));
        if (res.is_err()) {
            SKIP("No window with Vulkan 1.3 here: " << res.error().message);
        }
        frames(3);
    }

    void frames(int count) {
        for (int i = 0; i < count; ++i) {
            REQUIRE(app.run_frame());
        }
    }

    template <typename Done>
    bool run_until(Done&& done, uint64_t timeout_ms = 5000) {
        const uint64_t start = SDL_GetTicks();
        while (!done()) {
            if (SDL_GetTicks() - start > timeout_ms || !app.run_frame()) {
                return false;
            }
        }
        return true;
    }

    void move(float x, float y) {
        mouse_ = ImVec2(x, y);
        frames(2);
    }
    void press(int button = 0) {
        buttons_.emplace_back(button, true);
        frames(2);
    }
    void release(int button = 0) {
        buttons_.emplace_back(button, false);
        frames(2);
    }
    void click(float x, float y, int button = 0) {
        move(x, y);
        press(button);
        release(button);
    }

    void key(SDL_Keycode code, SDL_Keymod mod = SDL_KMOD_NONE) {
        SDL_Event event{};
        event.type = SDL_EVENT_KEY_DOWN;
        event.key.windowID = SDL_GetWindowID(app.window());
        event.key.key = code;
        event.key.mod = mod;
        event.key.down = true;
        SDL_PushEvent(&event);
        event.type = SDL_EVENT_KEY_UP;
        event.key.down = false;
        SDL_PushEvent(&event);
        frames(2);
    }

    koyuki::gpu::RgbaImage shot(const std::string& name) {
        app.renderer().request_window_capture();
        frames(1);
        auto image = app.renderer().take_window_capture();
        REQUIRE(image.width > 0);
        const std::filesystem::path dir = KOYUKI_UI_SHOTS_DIR;
        std::filesystem::create_directories(dir);
        const std::string path = koyuki::app::path_to_utf8(dir / (name + ".png"));
        REQUIRE(koyuki::app::write_png(path, image.pixels, image.width, image.height).is_ok());
        return image;
    }

    PlayerApp app{std::make_unique<koyuki::audio::SilentAudioSink>()};

private:
    void feed_input() {
        ImGuiIO& io = ImGui::GetIO();
        io.AddMousePosEvent(mouse_.x, mouse_.y);
        for (const auto& [button, down] : buttons_) {
            io.AddMouseButtonEvent(button, down);
        }
        buttons_.clear();
    }

    ImVec2 mouse_{-1.0f, -1.0f};
    std::vector<std::pair<int, bool>> buttons_{};
};

} // namespace

TEST_CASE("The window opens without a file and plays several in a row", "[ui]") {
    REQUIRE_MEDIA("sync.mkv");
    REQUIRE_MEDIA("video_only.mkv");
    Driver ui;
    (void)ui.shot("01_empty");
    REQUIRE(ui.app.session().state() == PlayerState::Empty);

    ui.app.open_file(media("sync.mkv"));
    REQUIRE(ui.run_until([&] { return ui.app.session().engine().stats().presented_frames > 10; }));
    ui.key(SDLK_I);
    (void)ui.shot("02_playing");

    for (int i = 0; i < 20; ++i) {
        ui.app.open_file(media(i % 2 == 0 ? "video_only.mkv" : "sync.mkv"));
        ui.frames(5);
        REQUIRE(ui.app.session().state() == PlayerState::Playing);
    }
    ui.app.open_file(media("missing.mkv"));
    ui.frames(3);
    REQUIRE(ui.app.session().state() == PlayerState::Failed);
    (void)ui.shot("03_failed");
}

TEST_CASE("The picture on screen can be read back", "[ui]") {
    REQUIRE_MEDIA("sync.mkv");
    Driver ui;
    REQUIRE(ui.app.renderer().read_picture().is_err());
    ui.app.open_file(media("sync.mkv"));
    REQUIRE(ui.run_until([&] { return ui.app.session().engine().stats().presented_frames > 3; }));
    auto picture = ui.app.renderer().read_picture();
    REQUIRE(picture.is_ok());
    REQUIRE(picture.value().width == 320);
    REQUIRE(picture.value().height == 180);
    const auto& pixels = picture.value().pixels;
    REQUIRE(koyuki::app::write_png(koyuki::app::path_to_utf8(
                                       std::filesystem::path(KOYUKI_UI_SHOTS_DIR) / "picture.png"),
                                   pixels, 320, 180)
                .is_ok());
    ui.frames(3);
}
