#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

// Drives the real window with made-up input and looks at the result. Pictures of every step are
// written to KOYUKI_UI_SHOTS_DIR. Needs a desktop and a GPU with Vulkan 1.3; skipped otherwise.
#include "app/image_writer.hpp"
#include "app/player_app.hpp"
#include "app/utf8_path.hpp"
#include "audio/silent_audio_sink.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <imgui.h>
#include <imgui_internal.h>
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
        if (config.ui_scale == 0.0f) {
            config.ui_scale = 1.0f; // The positions below are for this size.
        }
        auto res = app.initialize(std::move(config));
        if (res.is_err()) {
            SKIP("No window with Vulkan 1.3 here: " << res.error().message);
        }
        // Somebody may be typing while the window of the test is in front.
        SDL_SetEventFilter(
            [](void*, SDL_Event* event) {
                const bool key = event->type == SDL_EVENT_KEY_DOWN ||
                                 event->type == SDL_EVENT_KEY_UP;
                return event->type != SDL_EVENT_TEXT_INPUT &&
                       (!key || event->key.which == kMadeUpKeyboard);
            },
            nullptr);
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

    void open(const std::string& path) { app.open_files({path}); }

    void move(float x, float y) {
        mouse_ = ImVec2(x, y);
        frames(2);
    }
    void scroll(float steps) {
        wheel_ = steps;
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
        event.key.which = kMadeUpKeyboard;
        event.key.key = code;
        event.key.mod = mod;
        event.key.down = true;
        SDL_PushEvent(&event);
        event.type = SDL_EVENT_KEY_UP;
        event.key.down = false;
        SDL_PushEvent(&event);
        frames(2);
    }

    // What the system sends while a key is down, here once for every picture on screen.
    void repeat_key(SDL_Keycode code) {
        SDL_Event event{};
        event.type = SDL_EVENT_KEY_DOWN;
        event.key.windowID = SDL_GetWindowID(app.window());
        event.key.which = kMadeUpKeyboard;
        event.key.key = code;
        event.key.down = true;
        event.key.repeat = true;
        SDL_PushEvent(&event);
        frames(1);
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

    [[nodiscard]] float width() const { return ImGui::GetIO().DisplaySize.x; }
    [[nodiscard]] float height() const { return ImGui::GetIO().DisplaySize.y; }
    // Middle of the seek bar and of the row of buttons below it.
    [[nodiscard]] float seek_y() const { return height() - 84.0f; }
    [[nodiscard]] float buttons_y() const { return height() - 41.0f; }
    [[nodiscard]] double position_s() {
        return static_cast<double>(app.session().engine().stats().position_ns) / 1e9;
    }
    bool wait_for_picture() {
        const uint64_t before = app.session().engine().stats().presented_frames;
        return run_until([&] {
            return app.session().engine().stats().presented_frames > before + 5;
        });
    }

    PlayerApp app{std::make_unique<koyuki::audio::SilentAudioSink>()};

private:
    void feed_input() {
        // The real mouse may be over the window, or the window lose the focus, while somebody uses
        // the computer. Only the input made up here counts.
        auto& queue = ImGui::GetCurrentContext()->InputEventsQueue;
        for (int i = queue.Size; i-- > 0;) {
            const ImGuiInputEventType type = queue[i].Type;
            if (type == ImGuiInputEventType_MousePos || type == ImGuiInputEventType_MouseButton ||
                type == ImGuiInputEventType_MouseWheel || type == ImGuiInputEventType_Focus) {
                queue.erase(queue.Data + i);
            }
        }
        ImGuiIO& io = ImGui::GetIO();
        io.AddMousePosEvent(mouse_.x, mouse_.y);
        for (const auto& [button, down] : buttons_) {
            io.AddMouseButtonEvent(button, down);
        }
        buttons_.clear();
        if (wheel_ != 0.0f) {
            io.AddMouseWheelEvent(0.0f, wheel_);
            wheel_ = 0.0f;
        }
    }

    static constexpr SDL_KeyboardID kMadeUpKeyboard = 0x4B6F;

    ImVec2 mouse_{-1.0f, -1.0f};
    std::vector<std::pair<int, bool>> buttons_{};
    float wheel_{0.0f};
};

// A folder with settings for a window of a known size.
struct ConfigFolder {
    std::filesystem::path path{std::filesystem::temp_directory_path() / "koyuki_ui_config"};

    explicit ConfigFolder(const std::string& settings = {}) {
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
        std::ofstream(path / "settings.txt") << "window_width=1100\nwindow_height=620\n" << settings;
    }
    ~ConfigFolder() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
    ConfigFolder(const ConfigFolder&) = delete;
    ConfigFolder& operator=(const ConfigFolder&) = delete;

    [[nodiscard]] PlayerAppConfig config() const {
        PlayerAppConfig result{};
        result.config_dir = path;
        return result;
    }
    [[nodiscard]] std::string settings() const {
        std::ifstream file(path / "settings.txt");
        return {std::istreambuf_iterator<char>(file), {}};
    }
};

// A new folder with copies of a video under the given names.
struct VideoFolder {
    std::filesystem::path path{std::filesystem::temp_directory_path() / "koyuki_ui_videos"};

    explicit VideoFolder(std::initializer_list<const char*> names) {
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
        for (const char* name : names) {
            std::filesystem::copy_file(koyuki::app::path_from_utf8(media("sync.mkv")),
                                       path / koyuki::app::path_from_utf8(name));
        }
    }
    ~VideoFolder() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
    VideoFolder(const VideoFolder&) = delete;
    VideoFolder& operator=(const VideoFolder&) = delete;

    [[nodiscard]] std::string file(const char* name) const {
        return koyuki::app::path_to_utf8(path / koyuki::app::path_from_utf8(name));
    }
};

std::string anime() {
    return koyuki::app::path_to_utf8(std::filesystem::path(KOYUKI_TEST_MEDIA_DIR) /
                                     "phase3_anime_chapters_dual_ass.mkv");
}

} // namespace

TEST_CASE("The window opens without a file and plays several in a row", "[ui]") {
    REQUIRE_MEDIA("sync.mkv");
    REQUIRE_MEDIA("video_only.mkv");
    const ConfigFolder folder;
    Driver ui(folder.config());
    ui.frames(20);
    (void)ui.shot("01_start");
    REQUIRE(ui.app.session().state() == PlayerState::Empty);

    ui.open(anime());
    REQUIRE(ui.wait_for_picture());
    ui.move(500, 300);
    ui.frames(30);
    ui.key(SDLK_I);
    (void)ui.shot("02_playing");
    ui.key(SDLK_I);

    for (int i = 0; i < 20; ++i) {
        ui.open(media(i % 2 == 0 ? "video_only.mkv" : "sync.mkv"));
        ui.frames(5);
        REQUIRE(ui.app.session().state() == PlayerState::Playing);
    }
    ui.open(media("missing.mkv"));
    ui.frames(20);
    REQUIRE(ui.app.session().state() == PlayerState::Failed);
    (void)ui.shot("03_failed");
}

#if defined(_WIN32) || defined(__linux__)
TEST_CASE("A second start plays its file in the window that is open", "[ui]") {
    REQUIRE_MEDIA("sync.mkv");
    REQUIRE_MEDIA("video_only.mkv");
    using koyuki::app::SingleInstance;
    const std::string name = "koyuki-ui-test-" + std::to_string(SDL_GetTicksNS());
    SingleInstance running(name);
    REQUIRE(running.listen());

    const ConfigFolder folder;
    PlayerAppConfig config = folder.config();
    config.instance = &running;
    Driver ui(std::move(config));
    const VideoFolder videos({"Show 1.mkv", "Show 2.mkv"});
    ui.open(videos.file("Show 1.mkv"));
    REQUIRE(ui.wait_for_picture());
    REQUIRE(ui.app.playlist().items().size() == 2);

    const auto start_again = [&](const std::vector<std::string>& paths) {
        auto answer = std::async(std::launch::async,
                                 [&] { return SingleInstance(name).hand_over(paths); });
        REQUIRE(ui.run_until([&] {
            return answer.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        }));
        REQUIRE(answer.get() == SingleInstance::HandOver::Taken);
        ui.frames(2);
    };
    start_again({media("video_only.mkv")});
    REQUIRE(ui.app.session().filename() == "video_only.mkv");
    REQUIRE(ui.app.session().state() == PlayerState::Playing);
    REQUIRE(ui.wait_for_picture());
    // The files from before stay in the playlist.
    REQUIRE(ui.app.playlist().items().size() == 3);
    REQUIRE(ui.app.playlist().current() == 2U);

    // A file that is in the list already is not added again.
    start_again({videos.file("Show 2.mkv")});
    REQUIRE(ui.app.session().filename() == "Show 2.mkv");
    REQUIRE(ui.app.playlist().items().size() == 3);
    REQUIRE(ui.app.playlist().current() == 1U);

    // Several files: the first one plays.
    start_again({media("sync.mkv"), media("video_only.mkv")});
    REQUIRE(ui.app.session().filename() == "sync.mkv");
    REQUIRE(ui.app.playlist().items().size() == 4);
    REQUIRE(ui.app.playlist().current() == 3U);
    start_again({media("video_only.mkv")});

    // Without a file, what plays goes on.
    start_again({});
    REQUIRE(ui.app.session().filename() == "video_only.mkv");
    REQUIRE(ui.app.session().state() == PlayerState::Playing);
}
#endif

#if defined(_WIN32)
TEST_CASE("The buttons on the taskbar control the player, also while it is minimized", "[ui]") {
    REQUIRE_MEDIA("sync.mkv");
    const ConfigFolder folder;
    Driver ui(folder.config());
    REQUIRE(ui.run_until([&] { return ui.app.taskbar().visible(); }));
    const VideoFolder videos({"Show 1.mkv", "Show 2.mkv"});
    ui.open(videos.file("Show 1.mkv"));
    REQUIRE(ui.wait_for_picture());

    const auto hwnd = static_cast<HWND>(SDL_GetPointerProperty(
        SDL_GetWindowProperties(ui.app.window()), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    const auto click = [&](unsigned place) {
        const unsigned id = koyuki::app::TaskbarButtons::kFirstButtonId + place;
        constexpr unsigned kClicked = 0x1800; // THBN_CLICKED
        REQUIRE(PostMessageW(hwnd, WM_COMMAND, MAKEWPARAM(id, kClicked), 0) != FALSE);
        ui.frames(3);
    };
    const auto& session = ui.app.session();
    for (const bool minimized : {false, true}) {
        INFO("minimized " << minimized);
        if (minimized) {
            SDL_MinimizeWindow(ui.app.window());
            ui.frames(3);
        }
        click(1);
        REQUIRE(session.state() == PlayerState::Paused);
        click(1);
        REQUIRE(session.state() == PlayerState::Playing);
        click(2);
        REQUIRE(session.filename() == "Show 2.mkv");
        click(2); // The last one
        REQUIRE(session.filename() == "Show 2.mkv");
        click(0);
        REQUIRE(session.filename() == "Show 1.mkv");
        REQUIRE(session.state() == PlayerState::Playing);
    }
}
#endif

TEST_CASE("The first video decides the size of a new window", "[ui]") {
    REQUIRE_MEDIA("sync.mkv");
    Driver ui;
    ui.open(anime());
    REQUIRE(ui.wait_for_picture());
    const auto& info = ui.app.session().media_info();
    REQUIRE(ui.width() / ui.height() ==
            Catch::Approx(static_cast<double>(info.width) / info.height).margin(0.02));
    ui.move(200, 100);
    ui.frames(20);
    (void)ui.shot("04_fitted");
}

TEST_CASE("Mouse and buttons control playback", "[ui]") {
    const ConfigFolder folder;
    Driver ui(folder.config());
    ui.open(anime());
    REQUIRE(ui.wait_for_picture());
    auto& session = ui.app.session();

    // A click on the picture leaves playback alone, the main button does not.
    ui.click(500, 300);
    ui.frames(5);
    REQUIRE(session.state() == PlayerState::Playing);
    ui.click(41, ui.buttons_y());
    REQUIRE(session.state() == PlayerState::Paused);
    ui.click(500, 300);
    ui.frames(5);
    REQUIRE(session.state() == PlayerState::Paused);
    ui.click(41, ui.buttons_y());
    REQUIRE(session.state() == PlayerState::Playing);
    ui.key(SDLK_SPACE);
    REQUIRE(session.state() == PlayerState::Paused);

    // A click on the seek bar jumps, a drag follows
    const double length = static_cast<double>(session.media_info().duration_ns) / 1e9;
    ui.click(ui.width() * 0.5f, ui.seek_y());
    REQUIRE(ui.position_s() == Catch::Approx(length * 0.5).margin(length * 0.02));
    REQUIRE(session.state() == PlayerState::Paused);
    ui.press();
    for (float x = 0.5f; x < 0.8f; x += 0.02f) {
        ui.move(ui.width() * x, ui.seek_y());
    }
    REQUIRE(session.is_scrubbing());
    ui.frames(20);
    (void)ui.shot("05_seeking");
    ui.release();
    REQUIRE_FALSE(session.is_scrubbing());
    REQUIRE(ui.position_s() > length * 0.7);
    REQUIRE(session.state() == PlayerState::Paused);

    // Volume: slider, wheel, mute
    ui.click(256.0f + 110.0f * 0.4f, ui.buttons_y());
    REQUIRE(session.engine().volume() == Catch::Approx(0.5).margin(0.02));
    ui.move(500, 300);
    ui.scroll(2.0f);
    REQUIRE(session.engine().volume() == Catch::Approx(0.6).margin(0.02));
    ui.click(233, ui.buttons_y());
    REQUIRE(session.engine().muted());
    ui.key(SDLK_UP);
    REQUIRE_FALSE(session.engine().muted());

    // Stop closes the file, play opens it again
    ui.click(139, ui.buttons_y());
    REQUIRE(session.state() == PlayerState::Empty);
    ui.click(41, ui.buttons_y());
    REQUIRE(session.state() == PlayerState::Playing);
}

TEST_CASE("Controls hide during playback and come back with the mouse", "[ui]") {
    const ConfigFolder folder;
    Driver ui(folder.config());
    ui.open(anime());
    ui.move(500, 300);
    auto& bars = ui.app.ui();
    const auto hidden = [&] { return !bars.controls_visible(); };
    const auto no_cursor = [] { return ImGui::GetMouseCursor() == ImGuiMouseCursor_None; };
    REQUIRE(ui.wait_for_picture());
    REQUIRE(ui.run_until(hidden, 1500));
    REQUIRE(ui.run_until(no_cursor));
    (void)ui.shot("06_hidden");

    // In the middle of the video only the cursor comes back.
    ui.move(510, 300);
    REQUIRE_FALSE(no_cursor());
    ui.click(520, 310);
    ui.scroll(-1.0f);
    ui.frames(10);
    REQUIRE(hidden());

    // Each edge shows its own bar, for a moment longer than the mouse is there.
    ui.move(500, ui.buttons_y());
    REQUIRE((bars.control_bar_visible() && !bars.menu_bar_visible()));
    ui.frames(20);
    (void)ui.shot("38_bottom_edge");
    ui.move(500, 300);
    REQUIRE(bars.control_bar_visible());
    REQUIRE(ui.run_until(hidden, 1500));
    ui.move(500, 10);
    REQUIRE((bars.menu_bar_visible() && !bars.control_bar_visible()));
    ui.move(500, 300);
    REQUIRE(ui.run_until(hidden, 1500));

    // The right-click menu brings up neither, and a menu keeps the bar it belongs to.
    ui.click(500, 300, 1);
    ui.frames(10);
    REQUIRE(hidden());
    ui.key(SDLK_ESCAPE);
    ui.key(SDLK_HOME);
    ui.click(110, 15); // Playback
    ui.move(150, 200);
    REQUIRE_FALSE(ui.run_until([&] { return !bars.menu_bar_visible(); }, 1500));
    REQUIRE_FALSE(bars.control_bar_visible());
    ui.key(SDLK_ESCAPE);
    REQUIRE(ui.run_until(hidden, 1500));

    // Resting on the controls keeps them, and so does a pause.
    ui.key(SDLK_HOME);
    ui.move(500, ui.buttons_y());
    REQUIRE_FALSE(ui.run_until([&] { return !ui.app.ui().controls_visible(); }, 3500));
    ui.key(SDLK_SPACE);
    ui.move(500, 300);
    REQUIRE_FALSE(ui.run_until([&] { return !ui.app.ui().controls_visible(); }, 3500));
}

TEST_CASE("Menus open, act and close with Escape", "[ui]") {
    const ConfigFolder folder;
    Driver ui(folder.config());
    ui.open(anime());
    REQUIRE(ui.wait_for_picture());
    const auto any_popup = [] {
        return ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
    };

    ui.move(500, 200);
    REQUIRE(ui.run_until([&] { return !ui.app.ui().controls_visible(); }));
    ui.click(110, 15); // Playback
    ui.frames(20);
    REQUIRE(any_popup());
    (void)ui.shot("07_menu");
    ui.key(SDLK_ESCAPE);
    ui.frames(3);
    REQUIRE_FALSE(any_popup());
    REQUIRE(ui.app.session().state() == PlayerState::Playing);

    ui.click(500, 200, 1);
    ui.frames(10);
    REQUIRE(any_popup());
    (void)ui.shot("08_context_menu");
    // A click beside the menu only closes it.
    ui.click(1000, 400);
    ui.frames(3);
    REQUIRE_FALSE(any_popup());
    REQUIRE(ui.app.session().state() == PlayerState::Playing);

    ui.click(ui.width() - 125.0f, ui.buttons_y());
    ui.frames(10);
    REQUIRE(any_popup());
    (void)ui.shot("09_subtitles");
    ui.key(SDLK_ESCAPE);
    ui.frames(3);

    ui.key(SDLK_F1);
    ui.frames(20);
    (void)ui.shot("10_keys");
    ui.key(SDLK_ESCAPE);
    ui.frames(20);
}

TEST_CASE("Settings are kept for the next start", "[ui]") {
    const ConfigFolder folder("volume=0.4\nalways_show_controls=1\n");
    {
        Driver ui(folder.config());
        REQUIRE(ui.width() == 1100.0f);
        REQUIRE(ui.app.session().engine().volume() == Catch::Approx(0.4));
        ui.open(anime());
        REQUIRE(ui.wait_for_picture());
        ui.move(500, 300);
        // The picture sits between the bars instead of below them.
        REQUIRE(ui.app.renderer().video_area_height() < 620 - 104);
        (void)ui.shot("11_always_shown");
        ui.key(SDLK_DOWN);
        ui.key(SDLK_N);
    }
    REQUIRE(folder.settings().find("volume=0.35\n") != std::string::npos);
    REQUIRE(folder.settings().find("night_mode=1\n") != std::string::npos);
}

TEST_CASE("The next episode follows by itself", "[ui]") {
    REQUIRE_MEDIA("short_audio.mkv");
    const std::filesystem::path series =
        std::filesystem::temp_directory_path() / "koyuki_ui_series";
    std::filesystem::remove_all(series);
    std::filesystem::create_directories(series);
    for (const char* name : {"雪の日 第9話.mkv", "雪の日 第10話.mkv"}) {
        std::filesystem::copy_file(koyuki::app::path_from_utf8(media("short_audio.mkv")),
                                   series / koyuki::app::path_from_utf8(name));
    }
    {
        const ConfigFolder folder;
        Driver ui(folder.config());
        ui.open(koyuki::app::path_to_utf8(series / koyuki::app::path_from_utf8("雪の日 第9話.mkv")));
        REQUIRE(ui.app.playlist().items().size() == 2);
        REQUIRE(ui.run_until(
            [&] { return ui.app.session().filename() == "雪の日 第10話.mkv"; }, 8000));
        REQUIRE(ui.app.session().state() == PlayerState::Playing);
        REQUIRE(std::string(SDL_GetWindowTitle(ui.app.window())) == "雪の日 第10話.mkv - KoyukiPlay");
        REQUIRE(ui.run_until([&] { return ui.app.session().state() == PlayerState::Ended; }, 8000));
        ui.frames(10);
        (void)ui.shot("12_ended");
        ui.key(SDLK_LEFT, SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT);
        REQUIRE(ui.app.session().filename() == "雪の日 第9話.mkv");
    }
    std::filesystem::remove_all(series);
}

TEST_CASE("The picture on screen can be read back", "[ui]") {
    REQUIRE_MEDIA("sync.mkv");
    Driver ui;
    REQUIRE(ui.app.renderer().read_picture().is_err());
    ui.open(media("sync.mkv"));
    REQUIRE(ui.wait_for_picture());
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

TEST_CASE("A double click switches to fullscreen and back without pausing", "[ui]") {
    const ConfigFolder folder;
    Driver ui(folder.config());
    ui.open(anime());
    REQUIRE(ui.wait_for_picture());
    const auto fullscreen = [&] {
        return (SDL_GetWindowFlags(ui.app.window()) & SDL_WINDOW_FULLSCREEN) != 0;
    };
    ui.move(500, 300);
    for (int i = 0; i < 2; ++i) {
        ui.press();
        ui.release();
    }
    REQUIRE(ui.run_until(fullscreen));
    REQUIRE(ui.app.session().state() == PlayerState::Playing);
    ui.frames(30);
    (void)ui.shot("13_fullscreen");
    ui.key(SDLK_ESCAPE);
    REQUIRE(ui.run_until([&] { return !fullscreen(); }));
    // The size of the fullscreen window is not the one to remember.
    ui.frames(10);
    REQUIRE(ui.app.settings().window_width == 1100);
}

TEST_CASE("The controls fit a small window and a large display scale", "[ui]") {
    {
        Driver ui; // As small as it gets
        SDL_SetWindowSize(ui.app.window(), 10, 10);
        REQUIRE(ui.run_until([&] { return ui.width() < 500.0f; }));
        ui.frames(20);
        (void)ui.shot("14_small_start");
        ui.open(anime());
        SDL_SetWindowSize(ui.app.window(), 10, 10);
        REQUIRE(ui.wait_for_picture());
        ui.move(200, 100);
        ui.frames(20);
        (void)ui.shot("15_small");
        ui.key(SDLK_F1);
        ui.frames(5);
        (void)ui.shot("16_small_keys");
    }
    PlayerAppConfig config{};
    config.ui_scale = 1.5f;
    Driver ui(config);
    ui.frames(20);
    (void)ui.shot("17_scale_150");
}
TEST_CASE("The playlist sits beside the video", "[ui]") {
    REQUIRE_MEDIA("sync.mkv");
    const VideoFolder videos({"雪の日 1.mkv", "雪の日 2.mkv", "雪の日 3.mkv",
                              "A film with a name that is much too long for the panel.mkv"});
    const ConfigFolder folder;
    Driver ui(folder.config());
    ui.open(videos.file("雪の日 1.mkv"));
    REQUIRE(ui.wait_for_picture());
    REQUIRE(ui.app.playlist().items().size() == 4);
    REQUIRE(ui.app.renderer().video_area_width() == 1100);

    ui.key(SDLK_L);
    ui.frames(3);
    REQUIRE(ui.app.ui().playlist_visible());
    REQUIRE(ui.app.renderer().video_area_width() == 1100 - 330);
    const auto row_y = [](int index) { return 88.0f + 30.0f * static_cast<float>(index); };
    ui.move(900, row_y(3));
    REQUIRE(ui.run_until([&] { return !ui.app.ui().controls_visible(); }));
    (void)ui.shot("18_playlist");
    ui.click(900, row_y(2));
    REQUIRE(ui.app.session().filename() == "雪の日 2.mkv");
    ui.click(1100 - 25, row_y(3)); // The cross at the end of the row
    REQUIRE(ui.app.playlist().items().size() == 3);
    REQUIRE(ui.app.session().filename() == "雪の日 2.mkv");

    ui.key(SDLK_R, SDL_KMOD_LCTRL);
    REQUIRE(ui.app.settings().repeat == koyuki::app::RepeatMode::All);
    ui.key(SDLK_S, SDL_KMOD_LCTRL);
    REQUIRE(ui.app.settings().shuffle);
    ui.click(ui.width() - 169.0f, ui.buttons_y());
    REQUIRE_FALSE(ui.app.ui().playlist_visible());
    ui.frames(3);
    REQUIRE(ui.app.renderer().video_area_width() == 1100);
}

TEST_CASE("Files continue where they were left", "[ui]") {
    REQUIRE_MEDIA("sync.mkv");
    const VideoFolder videos({"雪の日 1.mkv", "雪の日 2.mkv"});
    const ConfigFolder folder;
    {
        std::ofstream file(folder.path / "history.txt", std::ios::binary);
        file << "6000\t" << videos.file("雪の日 1.mkv") << "\n1000\tC:\\gone.mkv\n";
    }
    {
        Driver ui(folder.config());
        ui.frames(20);
        (void)ui.shot("19_start_recent");
        ui.open(videos.file("雪の日 1.mkv"));
        REQUIRE(ui.position_s() == Catch::Approx(6.0).margin(0.5));
        REQUIRE(ui.wait_for_picture());
        ui.move(500, 300);
        (void)ui.shot("20_continuing");
        ui.open(videos.file("雪の日 2.mkv"));
        REQUIRE(ui.position_s() < 1.0);
    }
    {
        Driver ui(folder.config());
        const auto& entries = ui.app.history().entries();
        REQUIRE(entries.size() == 3);
        REQUIRE(entries[0].name == "雪の日 2.mkv");
        ui.app.run_command({koyuki::app::Command::ClearHistory});
        REQUIRE(ui.app.history().entries().empty());
    }
    REQUIRE(std::filesystem::file_size(folder.path / "history.txt") == 0);
}

TEST_CASE("Subtitle files are loaded by name, by hand and with a delay", "[ui]") {
    REQUIRE_MEDIA("sync.mkv");
    const VideoFolder videos({"雪の日 1.mkv"});
    const auto write = [&videos](const char* name, const char* text) {
        std::ofstream(koyuki::app::path_from_utf8(videos.file(name)), std::ios::binary)
            << "1\n00:00:00,000 --> 00:00:09,000\n" << text << "\n";
        return videos.file(name);
    };
    (void)write("雪の日 1.id.srt", "Dimuat sendiri 雪");
    const std::string other = write("other.srt", "By hand");

    const ConfigFolder folder;
    Driver ui(folder.config());
    ui.app.open_files({other});
    REQUIRE(ui.app.session().state() == PlayerState::Empty);

    ui.open(videos.file("雪の日 1.mkv"));
    auto& engine = ui.app.session().engine();
    REQUIRE(engine.stats().subtitle_track_count == 2);
    REQUIRE(engine.stats().active_subtitle_track == 1);
    REQUIRE(ui.wait_for_picture());
    ui.move(500, 300);
    (void)ui.shot("21_subtitle_file");

    ui.app.open_files({other});
    REQUIRE(ui.app.session().state() == PlayerState::Playing);
    REQUIRE(engine.stats().active_subtitle_track == 2);
    ui.key(SDLK_H);
    ui.key(SDLK_H);
    REQUIRE(engine.stats().subtitle_delay_ns == 100'000'000);
    ui.key(SDLK_J);
    REQUIRE(engine.stats().audio_delay_ns == -50'000'000);
    ui.click(ui.width() - 125.0f, ui.buttons_y());
    ui.frames(10);
    (void)ui.shot("22_subtitle_menu");
}

TEST_CASE("The sound panel changes the equalizer", "[ui]") {
    const ConfigFolder folder;
    {
        Driver ui(folder.config());
        ui.open(anime());
        REQUIRE(ui.wait_for_picture());
        ui.key(SDLK_E);
        ui.frames(20);
        const ImGuiWindow* panel = ImGui::FindWindowByName("Sound");
        REQUIRE(panel != nullptr);
        (void)ui.shot("23_sound");
        // The second slider from the left, pulled to the top
        const ImVec2 at(panel->Pos.x + 90.0f, panel->Pos.y + panel->Size.y * 0.55f);
        ui.move(at.x, at.y);
        ui.press();
        ui.move(at.x, panel->Pos.y);
        ui.release();
        REQUIRE(ui.app.settings().equalizer);
        REQUIRE(ui.app.settings().equalizer_gains_db[1] == 12.0f);
        ui.frames(10);
        (void)ui.shot("24_sound_changed");
        ui.key(SDLK_ESCAPE);
    }
    REQUIRE(folder.settings().find("eq_62=12\n") != std::string::npos);
}

TEST_CASE("The seek bar shows small pictures", "[ui]") {
    const ConfigFolder folder;
    Driver ui(folder.config());
    ui.open(anime());
    REQUIRE(ui.wait_for_picture());
    REQUIRE_FALSE(ui.app.ui().has_thumbnail());
    ui.move(ui.width() * 0.6f, ui.seek_y());
    REQUIRE(ui.run_until([&] { return ui.app.ui().has_thumbnail(); }));
    REQUIRE(ui.run_until([&] { return !ui.app.ui().menu_bar_visible(); }));
    ui.frames(5);
    (void)ui.shot("25_seek_preview");
    ui.move(70, ui.seek_y());
    ui.frames(20);
    (void)ui.shot("26_seek_preview_edge");
    ui.open(anime());
    REQUIRE_FALSE(ui.app.ui().has_thumbnail());
}

TEST_CASE("Aspect ratio, zoom, single steps and a repeated section", "[ui]") {
    const ConfigFolder folder;
    Driver ui(folder.config());
    ui.open(anime());
    REQUIRE(ui.wait_for_picture());
    auto& session = ui.app.session();
    ui.move(500, 300);

    ui.key(SDLK_R); // 16:9
    ui.key(SDLK_R); // 4:3
    ui.frames(3);
    const uint32_t height = ui.app.renderer().video_area_height();
    REQUIRE(ui.app.renderer().video_area_width() ==
            Catch::Approx(static_cast<double>(height) * 4.0 / 3.0).margin(2.0));
    (void)ui.shot("27_aspect");
    ui.key(SDLK_MINUS, SDL_KMOD_LCTRL);
    ui.key(SDLK_MINUS, SDL_KMOD_LCTRL);
    ui.frames(3);
    REQUIRE(ui.app.renderer().video_area_height() == Catch::Approx(height * 0.8).margin(2.0));
    ui.key(SDLK_0, SDL_KMOD_LCTRL);
    ui.app.run_command({koyuki::app::Command::SetAspect, 0.0});

    ui.key(SDLK_HOME);
    REQUIRE(ui.run_until([&] { return ui.position_s() > 1.0; }));
    ui.key(SDLK_PERIOD);
    REQUIRE(session.state() == PlayerState::Paused);
    ui.frames(20);
    const double paused_at = ui.position_s();
    ui.key(SDLK_PERIOD);
    ui.frames(20);
    const double stepped = ui.position_s() - paused_at;
    REQUIRE((stepped > 0.01 && stepped < 0.06));
    ui.key(SDLK_COMMA);
    ui.frames(20);
    REQUIRE(ui.position_s() < paused_at + stepped);

    ui.key(SDLK_SPACE);
    const double start = ui.position_s();
    ui.key(SDLK_B);
    REQUIRE(ui.run_until([&] { return ui.position_s() > start + 0.8; }));
    ui.key(SDLK_B);
    const double end = static_cast<double>(session.repeat_end_ns()) / 1e9;
    (void)ui.shot("28_repeat");
    int rounds = 0;
    double before = ui.position_s();
    const uint64_t begin = SDL_GetTicks();
    while (SDL_GetTicks() - begin < 3000) {
        ui.frames(1);
        const double now = ui.position_s();
        REQUIRE((now > start - 0.1 && now < end + 0.1));
        rounds += now < before - 0.3 ? 1 : 0;
        before = now;
    }
    REQUIRE(rounds >= 2);
    ui.key(SDLK_B);
    REQUIRE(ui.run_until([&] { return ui.position_s() > end + 0.3; }));
}

TEST_CASE("Screenshots are saved with subtitles", "[ui]") {
    const std::filesystem::path shots = std::filesystem::temp_directory_path() / "koyuki_ui_saved";
    std::filesystem::remove_all(shots);
    const ConfigFolder folder("screenshot_folder=" + koyuki::app::path_to_utf8(shots) + "\n");
    const auto count = [&shots] {
        std::error_code ignored;
        return std::distance(std::filesystem::directory_iterator(shots, ignored), {});
    };
    {
        Driver ui(folder.config());
        ui.key(SDLK_S, SDL_KMOD_LSHIFT);
        ui.frames(5);
        REQUIRE_FALSE(std::filesystem::exists(shots));
        ui.open(anime());
        REQUIRE(ui.run_until([&] { return ui.position_s() > 1.0; }));
        ui.key(SDLK_SPACE);
        ui.key(SDLK_S, SDL_KMOD_LSHIFT);
        REQUIRE(ui.run_until([&] { return count() == 1; }));
        ui.frames(30);
        ui.move(500, 300);
        (void)ui.shot("29_screenshot_saved");
    }
    const std::filesystem::path copy =
        std::filesystem::path(KOYUKI_UI_SHOTS_DIR) / "30_screenshot_itself.png";
    std::filesystem::copy_file(std::filesystem::directory_iterator(shots)->path(),
                               copy,
                               std::filesystem::copy_options::overwrite_existing);
    REQUIRE(std::filesystem::file_size(copy) > 1000);
    std::filesystem::remove_all(shots);
}

TEST_CASE("The settings window changes settings and keys", "[ui]") {
    const ConfigFolder folder;
    {
        Driver ui(folder.config());
        ui.open(anime());
        REQUIRE(ui.wait_for_picture());
        ui.click(ui.width() - 213.0f, ui.buttons_y());
        ui.frames(20);
        const ImGuiWindow* panel = ImGui::FindWindowByName("Settings");
        REQUIRE(panel != nullptr);
        const ImVec2 at = panel->Pos;
        ui.move(at.x + 620.0f, at.y + 40.0f);
        REQUIRE(ui.run_until([&] { return !ui.app.ui().controls_visible(); }));
        (void)ui.shot("31_settings_general");
        // Tabs are looked up by name, so their widths do not matter.
        const auto open_tab = [&](const char* name) {
            const ImGuiTabBar* bar = nullptr;
            ImGuiContext& context = *ImGui::GetCurrentContext();
            for (int i = 0; i < context.TabBars.GetMapSize(); ++i) {
                bar = context.TabBars.TryGetMapData(i) != nullptr ? context.TabBars.TryGetMapData(i)
                                                                  : bar;
            }
            REQUIRE(bar != nullptr);
            for (const ImGuiTabItem& tab : bar->Tabs) {
                if (std::string(ImGui::TabBarGetTabName(const_cast<ImGuiTabBar*>(bar),
                                                        const_cast<ImGuiTabItem*>(&tab))) == name) {
                    ui.click(bar->BarRect.Min.x + tab.Offset + tab.Width * 0.5f,
                             bar->BarRect.GetCenter().y);
                    ui.move(at.x + 320.0f, at.y + 490.0f);
                    ui.frames(10);
                    return;
                }
            }
            FAIL("no such tab: " << name);
        };
        open_tab("Video");
        (void)ui.shot("32_settings_video");
        open_tab("Audio");
        (void)ui.shot("33_settings_audio");
        open_tab("Subtitles");
        (void)ui.shot("34_settings_subtitles");
        open_tab("Keys");
        (void)ui.shot("35_settings_keys");

        // The first row is "Open file". Give it the key of "Play / pause".
        ui.click(at.x + 480.0f, at.y + 133.0f);
        REQUIRE(ui.app.ui().waiting_for_key() == koyuki::app::Command::OpenFile);
        (void)ui.shot("36_settings_new_key");
        ui.key(SDLK_ESCAPE);
        REQUIRE_FALSE(ui.app.ui().waiting_for_key().has_value());
        ui.click(at.x + 480.0f, at.y + 133.0f);
        ui.key(SDLK_SPACE);
        REQUIRE(ui.app.session().state() == PlayerState::Playing);
        REQUIRE(ui.app.settings().keys.text(koyuki::app::Command::OpenFile) == "Space");
        REQUIRE(ui.app.settings().keys.text(koyuki::app::Command::PlayPause).empty());
        ui.key(SDLK_ESCAPE);
        ui.frames(3);
        ui.key(SDLK_P, SDL_KMOD_LCTRL);
    }
    REQUIRE(folder.settings().find("key.open_file=Space\n") != std::string::npos);
    REQUIRE(folder.settings().find("key.play_pause=\n") != std::string::npos);
}

TEST_CASE("The statistics show what the interface costs", "[ui]") {
    const ConfigFolder folder;
    Driver ui(folder.config());
    ui.open(anime());
    REQUIRE(ui.wait_for_picture());
    ui.key(SDLK_I);
    ui.key(SDLK_L);
    ui.key(SDLK_P, SDL_KMOD_LCTRL);
    ui.frames(120);
    (void)ui.shot("37_statistics");
}

TEST_CASE("An arrow skips ten seconds and three with Shift", "[ui]") {
    REQUIRE_MEDIA("long.mkv");
    const ConfigFolder folder;
    Driver ui(folder.config());
    ui.open(media("long.mkv"));
    REQUIRE(ui.wait_for_picture());
    ui.key(SDLK_SPACE);
    const double start = ui.position_s();
    const auto reaches = [&](double seconds) {
        return ui.run_until([&] { return std::abs(ui.position_s() - seconds) < 0.5; });
    };
    ui.key(SDLK_RIGHT);
    REQUIRE(reaches(start + 10.0));
    ui.key(SDLK_RIGHT, SDL_KMOD_LSHIFT);
    REQUIRE(reaches(start + 13.0));
    ui.key(SDLK_LEFT);
    REQUIRE(reaches(start + 3.0));
    ui.key(SDLK_LEFT, SDL_KMOD_LSHIFT);
    REQUIRE(reaches(start));
}

TEST_CASE("Holding an arrow shows pictures on the way", "[ui]") {
    REQUIRE_MEDIA("long.mkv");
    const ConfigFolder folder;
    Driver ui(folder.config());
    ui.open(media("long.mkv"));
    REQUIRE(ui.wait_for_picture());
    const double start = ui.position_s();
    const auto& session = ui.app.session();

    int pictures = 0;
    double last = start;
    REQUIRE(ui.run_until([&] {
        ui.repeat_key(SDLK_RIGHT);
        if (!session.engine().is_seeking() && ui.position_s() > last + 5.0) {
            last = ui.position_s();
            ++pictures;
        }
        return pictures == 8;
    }));
    REQUIRE(session.is_skimming());
    ui.key(SDLK_RIGHT); // Ends with the key going up
    REQUIRE_FALSE(session.is_skimming());
    REQUIRE(session.state() == PlayerState::Playing);
    REQUIRE(ui.position_s() > start + 75.0);
    REQUIRE(ui.wait_for_picture());
}

TEST_CASE("Ctrl with an arrow skips one minute", "[ui]") {
    REQUIRE_MEDIA("long.mkv");
    const ConfigFolder folder;
    Driver ui(folder.config());
    ui.open(media("long.mkv")); // 200 seconds
    REQUIRE(ui.wait_for_picture());
    ui.key(SDLK_SPACE);
    const double start = ui.position_s();
    const auto reaches = [&](double seconds) {
        return ui.run_until([&] { return std::abs(ui.position_s() - seconds) < 0.5; });
    };
    ui.key(SDLK_RIGHT, SDL_KMOD_LCTRL);
    REQUIRE(reaches(start + 60.0));
    // Twice in a row, without waiting for the first
    ui.key(SDLK_RIGHT, SDL_KMOD_LCTRL);
    ui.key(SDLK_LEFT, SDL_KMOD_LCTRL);
    ui.key(SDLK_RIGHT, SDL_KMOD_LCTRL);
    REQUIRE(reaches(start + 120.0));
    ui.key(SDLK_LEFT, SDL_KMOD_LCTRL);
    ui.key(SDLK_LEFT, SDL_KMOD_LCTRL);
    ui.key(SDLK_LEFT, SDL_KMOD_LCTRL);
    REQUIRE(reaches(0.0)); // Not before the start
    REQUIRE(ui.app.session().filename() == "long.mkv");
    REQUIRE(ui.app.session().state() == PlayerState::Paused);
}

TEST_CASE("Long names in the playlist keep the number of the episode", "[ui]") {
    REQUIRE_MEDIA("sync.mkv");
    const VideoFolder videos({"[Group] The Vampire Who Stays at Home BD - 06.mkv",
                              "[Group] The Vampire Who Stays at Home BD - 07.mkv",
                              "[Group] The Vampire Who Stays at Home BD - 08 END.mkv",
                              "[Group] The Vampire Who Stays at Home NCED BD.mkv",
                              "[Group] The Vampire Who Stays at Home NCOP BD.mkv",
                              "[Subs] Quiet Snow - 01 (1080p) [HEVC 10bit FLAC] [ABCD1234].mkv",
                              "[Subs] Quiet Snow - 02 (1080p) [HEVC 10bit FLAC] [EF567890].mkv",
                              "[Subs] The Long Winter of the Quiet Snow - 01 (1080p) [ABCD1234].mkv",
                              "[Subs] The Long Winter of the Quiet Snow - 02 (1080p) [EF567890].mkv",
                              "雪の降る静かな町でひとり暮らしをする魔法使いの物語 第1話.mkv",
                              "雪の降る静かな町でひとり暮らしをする魔法使いの物語 第2話.mkv"});
    const ConfigFolder folder;
    Driver ui(folder.config());
    ui.open(videos.file("[Group] The Vampire Who Stays at Home BD - 07.mkv"));
    REQUIRE(ui.wait_for_picture());
    REQUIRE(ui.app.playlist().items().size() == 11);
    ui.key(SDLK_L);
    ui.move(900, 88.0f + 30.0f * 2.0f);
    ui.frames(10);
    (void)ui.shot("39_playlist_long_names");
}

#if defined(_WIN32)
TEST_CASE("Leaving fullscreen brings back a maximized window without a detour", "[ui]") {
    REQUIRE_MEDIA("sync.mkv");
    const ConfigFolder folder;
    Driver ui(folder.config());
    ui.open(media("sync.mkv"));
    REQUIRE(ui.wait_for_picture());
    SDL_Window* window = ui.app.window();
    const auto has = [&](SDL_WindowFlags flag) { return (SDL_GetWindowFlags(window) & flag) != 0; };
    const auto rect = [&] {
        SDL_Rect result{};
        SDL_GetWindowPosition(window, &result.x, &result.y);
        SDL_GetWindowSize(window, &result.w, &result.h);
        return result;
    };
    const auto same = [](const SDL_Rect& a, const SDL_Rect& b) { return SDL_RectsEqual(&a, &b); };
    const SDL_Rect restored = rect();
    REQUIRE(SDL_MaximizeWindow(window));
    REQUIRE(ui.run_until([&] { return has(SDL_WINDOW_MAXIMIZED); }));
    ui.frames(5);
    const SDL_Rect maximized = rect();
    REQUIRE(maximized.w > restored.w);

    for (int i = 0; i < 2; ++i) {
        ui.key(SDLK_F);
        REQUIRE(ui.run_until([&] { return has(SDL_WINDOW_FULLSCREEN); }));
        ui.frames(5);
        ui.key(SDLK_F);
        REQUIRE_FALSE(has(SDL_WINDOW_FULLSCREEN));
        REQUIRE(has(SDL_WINDOW_MAXIMIZED));
        REQUIRE(same(rect(), maximized));
        REQUIRE(ui.app.renderer().swapchain_width() == static_cast<uint32_t>(maximized.w));
    }
    REQUIRE(SDL_RestoreWindow(window));
    REQUIRE(ui.run_until([&] { return !has(SDL_WINDOW_MAXIMIZED); }));
    ui.frames(5);
    REQUIRE(same(rect(), restored));
}

TEST_CASE("The picture follows the window while Windows holds up the events", "[ui]") {
    REQUIRE_MEDIA("sync.mkv");
    const ConfigFolder folder;
    Driver ui(folder.config());
    ui.open(media("sync.mkv"));
    REQUIRE(ui.wait_for_picture());

    // Runs after the watcher of the player: by then the picture must have the new size.
    struct Watch {
        PlayerApp& app;
        int resizes{0};
        int behind{0};
        static bool SDLCALL see(void* data, SDL_Event* event) {
            auto& self = *static_cast<Watch*>(data);
            if (event->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
                ++self.resizes;
                self.behind += self.app.renderer().swapchain_width() !=
                                       static_cast<uint32_t>(event->window.data1)
                                   ? 1
                                   : 0;
            }
            return true;
        }
    } watch{ui.app};
    const auto hwnd = static_cast<HWND>(
        SDL_GetPointerProperty(SDL_GetWindowProperties(ui.app.window()),
                               SDL_PROP_WINDOW_WIN32_HWND_POINTER,
                               nullptr));
    REQUIRE(SDL_AddEventWatch(&Watch::see, &watch));
    // As with the buttons in the title bar
    REQUIRE(PostMessageW(hwnd, WM_SYSCOMMAND, SC_MAXIMIZE, 0) != FALSE);
    const bool maximized = ui.run_until([&] { return watch.resizes == 1; });
    REQUIRE(PostMessageW(hwnd, WM_SYSCOMMAND, SC_RESTORE, 0) != FALSE);
    const bool restored = ui.run_until([&] { return watch.resizes == 2; });
    SDL_RemoveEventWatch(&Watch::see, &watch);
    REQUIRE(maximized);
    REQUIRE(restored);
    REQUIRE(watch.behind == 0);
}
#endif

TEST_CASE("The floating window stays on top in the corner and goes back", "[ui]") {
    REQUIRE_MEDIA("sync.mkv");
    const ConfigFolder folder;
    Driver ui(folder.config());
    ui.open(media("sync.mkv"));
    REQUIRE(ui.wait_for_picture());
    SDL_Window* window = ui.app.window();
    const auto has = [&](SDL_WindowFlags flag) { return (SDL_GetWindowFlags(window) & flag) != 0; };
    const auto rect = [&] {
        SDL_Rect result{};
        SDL_GetWindowPosition(window, &result.x, &result.y);
        SDL_GetWindowSize(window, &result.w, &result.h);
        return result;
    };
    // Elsewhere than on Windows, windows change a little later.
    const auto settle = [&] {
        (void)SDL_SyncWindow(window);
        ui.frames(5);
    };
    const auto require_same = [](const SDL_Rect& a, const SDL_Rect& b) {
        INFO("from " << b.x << "," << b.y << " " << b.w << "x" << b.h << " to " << a.x << "," << a.y
                     << " " << a.w << "x" << a.h);
        REQUIRE(SDL_RectsEqual(&a, &b));
    };
    settle();
    const SDL_Rect before = rect();
    REQUIRE_FALSE(has(SDL_WINDOW_ALWAYS_ON_TOP));

    ui.key(SDLK_P);
    settle();
    REQUIRE(has(SDL_WINDOW_BORDERLESS));
    REQUIRE(has(SDL_WINDOW_ALWAYS_ON_TOP));
    const SDL_Rect tiny = rect();
    const auto& info = ui.app.session().media_info();
    REQUIRE(tiny.w < before.w);
    REQUIRE(std::abs(static_cast<double>(tiny.w) / tiny.h -
                     static_cast<double>(info.width) / info.height) < 0.02);
    SDL_Rect room{};
    REQUIRE(SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window), &room));
    REQUIRE(tiny.x + tiny.w <= room.x + room.w);
    REQUIRE(tiny.y + tiny.h <= room.y + room.h);
    REQUIRE(tiny.x + tiny.w > room.x + room.w - 100);

    // The pin is the first of the three buttons at the top right.
    ui.move(ui.width() - 105.0f, 22.0f);
    ui.frames(20);
    REQUIRE(ui.app.ui().menu_bar_visible());
    (void)ui.shot("40_floating");
    ui.click(ui.width() - 105.0f, 22.0f);
    ui.frames(2);
    REQUIRE_FALSE(has(SDL_WINDOW_ALWAYS_ON_TOP));
    REQUIRE_FALSE(ui.app.settings().floating_on_top);
    ui.key(SDLK_T, SDL_KMOD_LCTRL);
    REQUIRE(has(SDL_WINDOW_ALWAYS_ON_TOP));

    ui.key(SDLK_ESCAPE);
    settle();
    REQUIRE_FALSE(has(SDL_WINDOW_BORDERLESS));
    REQUIRE_FALSE(has(SDL_WINDOW_ALWAYS_ON_TOP));
    require_same(rect(), before);
    // The small size is not the one to open with next time.
    REQUIRE(ui.app.settings().window_width == before.w);

    ui.key(SDLK_P);
    ui.key(SDLK_F);
    REQUIRE(ui.run_until([&] { return has(SDL_WINDOW_FULLSCREEN); }));
    ui.key(SDLK_F);
    REQUIRE(ui.run_until([&] { return !has(SDL_WINDOW_FULLSCREEN); }));
    settle();
    require_same(rect(), before);
}
