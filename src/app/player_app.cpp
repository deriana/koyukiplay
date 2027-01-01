#include "app/player_app.hpp"

#include "core/logger.hpp"

#include "app/ui/imgui_include.hpp"

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <algorithm>
#include <chrono>

namespace koyuki::app {

namespace {

[[nodiscard]] int64_t steady_now_ns() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
}

} // namespace

PlayerApp::SdlLibrary::~SdlLibrary() noexcept {
    if (ok) {
        SDL_Quit();
    }
}

PlayerApp::PlayerApp(std::unique_ptr<audio::IAudioSink> audio_sink)
    : session_(std::move(audio_sink)) {}

PlayerApp::~PlayerApp() noexcept {
    SDL_RemoveEventWatch(&PlayerApp::draw_during_resize, this);
    if (window_) {
        remember_position();
        save_history();
        save_settings();
    }
    session_.stop();
    renderer_.shutdown();
}

core::Result<void> PlayerApp::initialize(PlayerAppConfig config) {
    config_ = std::move(config);
    load_settings();
    actions_.reserve(16);

    sdl_.ok = SDL_Init(SDL_INIT_VIDEO);
    if (!sdl_.ok) {
        core::Logger::error("app", SDL_GetError());
        return core::Error{core::ErrorCode::InternalError, "SDL could not start"};
    }

    // Vulkan has to run on the GPU that decodes, or decoded textures cannot be shared.
    decode::AdapterLuid decoder_luid{};
    if (!config_.force_software_decode) {
        decode::HwContext probe;
        if (probe.initialize().is_ok()) {
            decoder_luid = probe.adapter_luid();
        }
    }

    window_.reset(SDL_CreateWindow(
        "KoyukiPlay",
        1280,
        720,
        SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY |
            SDL_WINDOW_HIDDEN));
    if (!window_) {
        core::Logger::error("app", SDL_GetError());
        return core::Error{core::ErrorCode::InternalError, "The window could not be created"};
    }

    set_normal_minimum_size();
    // The window opens as it was left; the first time it takes the size of the video.
    window_fitted_ = settings_.window_width > 0 && settings_.window_height > 0;
    int width = window_fitted_ ? settings_.window_width : to_window_units(1280.0f);
    int height = window_fitted_ ? settings_.window_height : to_window_units(720.0f);
    if (SDL_Rect room{};
        SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window_.get()), &room)) {
        width = std::min(width, room.w);
        height = std::min(height, room.h);
    }
    SDL_SetWindowSize(window_.get(), width, height);
    SDL_SetWindowPosition(window_.get(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    if (settings_.window_maximized) {
        SDL_MaximizeWindow(window_.get());
    }
    SDL_SetWindowAlwaysOnTop(window_.get(), settings_.always_on_top);
    taskbar_.attach(window_.get());
    SDL_ShowWindow(window_.get());

    gpu::VulkanInitConfig vulkan_config{};
    vulkan_config.window = window_.get();
    vulkan_config.preferred_luid = decoder_luid;
    if (auto res = renderer_.initialize(vulkan_config); res.is_err()) {
        core::Logger::error("app", res.error().message);
        return core::Error{core::ErrorCode::Unsupported,
                           "This computer has no graphics driver with Vulkan 1.3",
                           res.error().native_code};
    }
    ui_ready_ = renderer_.init_imgui(window_.get()).is_ok();
    if (ui_ready_) {
        ui_.load_fonts();
        update_ui_scale();
    } else {
        core::Logger::warn("app", "Dear ImGui is unavailable; only the keyboard works");
    }

    (void)SDL_AddEventWatch(&PlayerApp::draw_during_resize, this);
    session_.set_release_pictures([this]() { release_pictures(); });
    apply_settings();

    fps_window_start_ms_ = SDL_GetTicks();
    last_input_ms_ = fps_window_start_ms_;
    return core::Result<void>::ok();
}

void PlayerApp::release_pictures() noexcept {
    renderer_.clear_picture();
    held_frame_.reset();
    for (FrameHandle& frame : in_flight_frames_) {
        frame.reset();
    }
}

float PlayerApp::ui_scale() const {
    if (config_.ui_scale > 0.0f) {
        return config_.ui_scale;
    }
    const float display = SDL_GetWindowDisplayScale(window_.get());
    const float density = SDL_GetWindowPixelDensity(window_.get());
    return display > 0.0f && density > 0.0f ? display / density : 1.0f;
}

void PlayerApp::update_ui_scale() {
    const float scale = ui_scale();
    if (ui_ready_ && scale != applied_ui_scale_) {
        applied_ui_scale_ = scale;
        ui_.set_scale(scale);
    }
}

void PlayerApp::update_display_rate() {
    const SDL_DisplayID display = SDL_GetDisplayForWindow(window_.get());
    if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(display);
        mode != nullptr && mode->refresh_rate > 0.0f) {
        session_.engine().configure_display_hz(static_cast<double>(mode->refresh_rate));
    }
}

void PlayerApp::update_title() {
    std::string title =
        session_.has_media() ? session_.filename() + " - KoyukiPlay" : std::string("KoyukiPlay");
    if (title != title_) {
        title_ = std::move(title);
        SDL_SetWindowTitle(window_.get(), title_.c_str());
    }
}

void PlayerApp::process_event(const SDL_Event& event) {
    if (ui_ready_) {
        ImGui_ImplSDL3_ProcessEvent(&event);
    }

    switch (event.type) {
        case SDL_EVENT_QUIT:
            running_ = false;
            break;
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_RESIZED:
            renderer_.notify_resize(static_cast<uint32_t>(event.window.data1),
                                    static_cast<uint32_t>(event.window.data2));
            remember_window_size();
            break;
        case SDL_EVENT_WINDOW_MAXIMIZED:
        case SDL_EVENT_WINDOW_RESTORED:
            remember_window_size();
            break;
        case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
            update_display_rate();
            break;
        case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
            update_ui_scale();
            break;
        case SDL_EVENT_KEY_DOWN:
            handle_key(event.key);
            break;
        case SDL_EVENT_KEY_UP:
            handle_key_up(event.key);
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            session_.end_skimming(); // The key may be released in another window.
            break;
        case SDL_EVENT_DROP_BEGIN:
        case SDL_EVENT_DROP_FILE:
        case SDL_EVENT_DROP_COMPLETE:
            handle_file_drop(event);
            break;
        default:
            break;
    }
    const bool window_event =
        event.type >= SDL_EVENT_WINDOW_FIRST && event.type <= SDL_EVENT_WINDOW_LAST;
    const bool input_event =
        event.type >= SDL_EVENT_KEY_DOWN && event.type < SDL_EVENT_CLIPBOARD_UPDATE;
    if (window_event || input_event) {
        last_input_ms_ = SDL_GetTicks();
    }
}

void PlayerApp::build_ui(const PlaybackStats& stats) {
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    if (config_.before_ui_frame) {
        config_.before_ui_frame();
    }
    ImGui::NewFrame();
    const ui::UiView view{.state = session_.state(),
                          .session = session_,
                          .stats = stats,
                          .playlist = playlist_,
                          .history = history_,
                          .settings = settings_,
                          .aspect = aspect_,
                          .zoom = zoom_,
                          .fullscreen = is_fullscreen(),
                          .floating = floating_,
                          .on_top = is_on_top(),
                          .statistics_visible = hud_.is_visible()};
    ui_.draw(view, actions_);
    hud_.draw(session_.filename(),
              session_.media_info(),
              session_.engine().subtitle_tracks(),
              stats,
              renderer_.telemetry(),
              render_fps_,
              ui_ms_);
    ImGui::Render();

    const ui::Insets insets = ui_.insets();
    const ImVec2 density = ImGui::GetIO().DisplayFramebufferScale;
    gpu::VideoView video_view{};
    video_view.inset_top = static_cast<uint32_t>(insets.top * density.y + 0.5f);
    video_view.inset_right = static_cast<uint32_t>(insets.right * density.x + 0.5f);
    video_view.inset_bottom = static_cast<uint32_t>(insets.bottom * density.y + 0.5f);
    video_view.aspect = ui::kAspects[aspect_].ratio;
    video_view.zoom = zoom_;
    renderer_.set_video_view(video_view);
}

void PlayerApp::record_ui(void* vk_command_buffer, void* /*user_data*/) {
    ImDrawData* draw_data = ImGui::GetDrawData();
    if (draw_data != nullptr && draw_data->CmdListsCount > 0) {
        ImGui_ImplVulkan_RenderDrawData(draw_data, static_cast<VkCommandBuffer>(vk_command_buffer));
    }
}

bool PlayerApp::run_frame() {
    waiting_for_events_ = true;
    // Nothing moves while no video plays, so wait for input instead of redrawing at full rate.
    constexpr uint64_t kIdleAfterMs = 1000;
    if (session_.state() != PlayerState::Playing &&
        SDL_GetTicks() - last_input_ms_ > kIdleAfterMs) {
        (void)SDL_WaitEventTimeout(nullptr, 50);
    }
    SDL_Event event{};
    while (SDL_PollEvent(&event)) {
        // Pictures are only drawn from inside SDL while it waits for the user.
        waiting_for_events_ = false;
        process_event(event);
        waiting_for_events_ = true;
    }
    waiting_for_events_ = false;
    return running_ && draw_frame();
}

void PlayerApp::update_taskbar() {
    for (const Command command : taskbar_.take_clicks()) {
        run_command({command});
    }
    taskbar_.update({.playing = session_.state() == PlayerState::Playing,
                     .can_play = session_.has_media() || playlist_.current().has_value(),
                     .can_go_back = playlist_.previous(settings_.repeat).has_value(),
                     .can_go_on = playlist_.next(settings_.repeat).has_value()});
}

bool PlayerApp::draw_frame() {
    take_dialog_result();
    take_handed_over_files();
    update_taskbar();
    update_floating_window();

    PlaybackEngine& engine = session_.engine();
    engine.on_display_tick(steady_now_ns());
    session_.update();
    if (session_.is_skimming()) {
        show_position();
    }
    if (session_.state() == PlayerState::Ended && last_state_ != PlayerState::Ended) {
        advance_after_end();
    }
    last_state_ = session_.state();
    allow_screen_saver(last_state_ != PlayerState::Playing);

    FrameHandle frame = engine.poll_video_frame();
    if ((SDL_GetWindowFlags(window_.get()) & SDL_WINDOW_MINIMIZED) != 0) {
        // There is no vsync to wait for, so this loop would otherwise use a whole CPU core.
        if (frame) {
            held_frame_ = std::move(frame);
        }
        SDL_Delay(10);
        return true;
    }
    if (!frame) {
        frame = std::move(held_frame_);
    }
    held_frame_.reset();
    if (frame) {
        sample_aspect_ = frame->sample_aspect;
    }
    if (thumbnail_expected_) {
        if (const auto thumbnail = thumbnailer_.take()) {
            thumbnail_expected_ = false;
            ui_.set_thumbnail(*thumbnail);
        }
    }
    report_screenshot();

    const uint32_t subtitle_w = std::max(renderer_.video_area_width(), 1u);
    const uint32_t subtitle_h = std::max(renderer_.video_area_height(), 1u);
    const auto* subtitles = engine.update_subtitles(subtitle_w, subtitle_h);
    const float blend_alpha = engine.compute_blend_alpha();

    if (ui_ready_) {
        const int64_t start_ns = steady_now_ns();
        build_ui(engine.stats());
        ui_ms_ += (static_cast<double>(steady_now_ns() - start_ns) / 1e6 - ui_ms_) * 0.05;
    }
    auto res = renderer_.render_frame(frame ? frame.get() : nullptr,
                                      subtitles,
                                      blend_alpha,
                                      ui_ready_ ? &PlayerApp::record_ui : nullptr,
                                      nullptr);
    if (res.is_err()) {
        core::Logger::error("gpu.vk", res.error().message);
    }
    if (!renderer_.d3d11_interop_supported()) {
        engine.disable_zero_copy();
    }
    if (res.is_err() || renderer_.swapchain_width() == 0) {
        SDL_Delay(10); // Nothing was presented, so nothing waited for vsync.
    }

    in_flight_frames_[in_flight_index_] = std::move(frame);
    in_flight_index_ = (in_flight_index_ + 1u) % in_flight_frames_.size();

    // Only now, because opening another file takes back every picture used above.
    for (const Action& action : actions_) {
        run_command(action);
    }
    actions_.clear();

    ++fps_frames_;
    const uint64_t now_ms = SDL_GetTicks();
    if (now_ms - fps_window_start_ms_ >= 500) {
        render_fps_ = (static_cast<double>(fps_frames_) * 1000.0) /
                      static_cast<double>(now_ms - fps_window_start_ms_);
        fps_frames_ = 0;
        fps_window_start_ms_ = now_ms;
    }
    if (save_settings_at_ms_ != 0 && now_ms >= save_settings_at_ms_) {
        save_settings();
    }
    if (now_ms >= save_history_at_ms_ && last_state_ == PlayerState::Playing) {
        // So that a crash or power cut costs little of the position.
        constexpr uint64_t kSaveEveryMs = 30'000;
        save_history_at_ms_ = now_ms + kSaveEveryMs;
        remember_position();
        save_history();
    }
    return running_;
}

void PlayerApp::run() {
    while (run_frame()) {
    }
}

} // namespace koyuki::app
