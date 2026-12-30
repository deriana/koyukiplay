#include "koyukiplay/c_api.h"

#include "app/playback_engine.hpp"
#include "audio/silent_audio_sink.hpp"
#include "core/result.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <thread>

struct KoyukiEngine {
    using Clock = std::chrono::steady_clock;

    ~KoyukiEngine() {
        {
            std::scoped_lock lock(mutex);
            stopping = true;
        }
        wake_presenter.notify_all();
        if (presenter.joinable()) {
            presenter.join();
        }
        current_frame.reset(); // Belongs to a pool inside `playback`.
    }

    // Stands in for a host that does not fetch video. Decoded pictures that nobody takes would
    // fill the frame pool, then stall the demuxer, and finally starve the audio.
    void run_presenter() {
        constexpr auto kTick = std::chrono::milliseconds(10);
        constexpr auto kHostTimeout = std::chrono::milliseconds(250);

        std::unique_lock lock(mutex);
        while (!stopping) {
            if (Clock::now() - last_host_poll > kHostTimeout && !playback->is_paused()) {
                while (playback->poll_video_frame()) {
                }
            }
            wake_presenter.wait_for(lock, kTick, [this]() { return stopping; });
        }
    }

    // Serializes host calls with the presenter thread; PlaybackEngine expects one control thread.
    mutable std::mutex mutex{};
    std::unique_ptr<koyuki::app::PlaybackEngine> playback{};
    koyuki::core::FramePool<koyuki::decode::VideoFrame>::Handle current_frame{};
    std::atomic<KoyukiShaderMode> shader_mode{KOYUKI_SHADER_OFF};
    std::atomic<double> gpu_pass_ms{0.0};

    std::condition_variable wake_presenter{};
    Clock::time_point last_host_poll{};
    bool stopping{false};
    std::thread presenter{};
};

namespace {

[[nodiscard]] int32_t to_c_pixel_format(koyuki::decode::PixelFormat format) noexcept {
    switch (format) {
        case koyuki::decode::PixelFormat::YUV420P10:
            return KOYUKI_PIXEL_YUV420P10;
        case koyuki::decode::PixelFormat::NV12:
            return KOYUKI_PIXEL_NV12;
        case koyuki::decode::PixelFormat::P010:
            return KOYUKI_PIXEL_P010;
        case koyuki::decode::PixelFormat::YUV420P8:
        case koyuki::decode::PixelFormat::D3D11Shared: // Never requested by open_file.
            break;
    }
    return KOYUKI_PIXEL_YUV420P;
}

[[nodiscard]] int32_t to_c_color_space(koyuki::decode::ColorSpace space) noexcept {
    switch (space) {
        case koyuki::decode::ColorSpace::BT2020:
            return KOYUKI_COLOR_BT2020;
        case koyuki::decode::ColorSpace::BT601:
            return KOYUKI_COLOR_BT601;
        case koyuki::decode::ColorSpace::BT709:
            break;
    }
    return KOYUKI_COLOR_BT709;
}

[[nodiscard]] int32_t to_c_color_transfer(koyuki::decode::ColorTransfer transfer) noexcept {
    switch (transfer) {
        case koyuki::decode::ColorTransfer::PQ:
            return KOYUKI_TRANSFER_PQ;
        case koyuki::decode::ColorTransfer::HLG:
            return KOYUKI_TRANSFER_HLG;
        case koyuki::decode::ColorTransfer::SDR:
            break;
    }
    return KOYUKI_TRANSFER_SDR;
}

[[nodiscard]] bool env_wants_headless_audio() noexcept {
#if defined(_MSC_VER)
    char* val = nullptr;
    size_t len = 0;
    if (_dupenv_s(&val, &len, "KOYUKI_HEADLESS_AUDIO") == 0 && val != nullptr) {
        const bool enabled = (val[0] == '1');
        std::free(val);
        return enabled;
    }
    return false;
#else
    const char* val = std::getenv("KOYUKI_HEADLESS_AUDIO");
    return val != nullptr && val[0] == '1';
#endif
}

[[nodiscard]] int to_c_error(koyuki::core::ErrorCode code) noexcept {
    return code == koyuki::core::ErrorCode::Ok ? 0 : -static_cast<int>(code);
}

} // namespace

extern "C" {

const char* koyuki_version(void) {
    return "0.1.0";
}

KoyukiEngine* koyuki_engine_create(void) {
    try {
        auto engine = std::make_unique<KoyukiEngine>();
        engine->playback = std::make_unique<koyuki::app::PlaybackEngine>(
            env_wants_headless_audio() ? std::make_unique<koyuki::audio::SilentAudioSink>()
                                       : nullptr);
        return engine.release();
    } catch (...) {
        return nullptr;
    }
}

void koyuki_engine_destroy(KoyukiEngine* engine) {
    delete engine;
}

int koyuki_engine_open_file(KoyukiEngine* engine, const char* utf8_path) {
    if (engine == nullptr || !engine->playback || utf8_path == nullptr || utf8_path[0] == '\0') {
        return -static_cast<int>(koyuki::core::ErrorCode::InvalidArgument);
    }

    try {
        koyuki::app::PlaybackOptions opts{};
        opts.enable_hw_decode = true;
        opts.prefer_zero_copy = false; // Headless C-ABI path transfers P010/NV12 safely
        opts.enable_subtitles = true;

        std::scoped_lock lock(engine->mutex);
        engine->current_frame.reset();
        auto res = engine->playback->open(utf8_path, opts);
        if (res.is_err()) {
            return to_c_error(res.error().code);
        }
        engine->last_host_poll = KoyukiEngine::Clock::now();
        if (!engine->presenter.joinable()) {
            engine->presenter = std::thread(&KoyukiEngine::run_presenter, engine);
        }
        return 0;
    } catch (...) {
        return -static_cast<int>(koyuki::core::ErrorCode::InternalError);
    }
}

void koyuki_engine_play(KoyukiEngine* engine) {
    if (engine == nullptr || !engine->playback) {
        return;
    }
    std::scoped_lock lock(engine->mutex);
    engine->playback->play();
}

void koyuki_engine_pause(KoyukiEngine* engine) {
    if (engine == nullptr || !engine->playback) {
        return;
    }
    std::scoped_lock lock(engine->mutex);
    engine->playback->pause();
}

int koyuki_engine_seek_ns(KoyukiEngine* engine, int64_t target_ns) {
    if (engine == nullptr || !engine->playback || !engine->playback->is_open()) {
        return -static_cast<int>(koyuki::core::ErrorCode::NotInitialized);
    }
    std::scoped_lock lock(engine->mutex);
    if (target_ns < 0) {
        return -static_cast<int>(koyuki::core::ErrorCode::InvalidArgument);
    }
    engine->playback->seek_ns(target_ns);
    return 0;
}

int koyuki_engine_set_audio_track(KoyukiEngine* engine, int32_t track_index) {
    if (engine == nullptr || !engine->playback) {
        return -static_cast<int>(koyuki::core::ErrorCode::NotInitialized);
    }
    try {
        std::scoped_lock lock(engine->mutex);
        auto res = engine->playback->set_audio_track(track_index);
        return res.is_ok() ? 0 : to_c_error(res.error().code);
    } catch (...) {
        return -static_cast<int>(koyuki::core::ErrorCode::InternalError);
    }
}

int koyuki_engine_set_sub_track(KoyukiEngine* engine, int32_t track_index) {
    if (engine == nullptr || !engine->playback) {
        return -static_cast<int>(koyuki::core::ErrorCode::NotInitialized);
    }
    try {
        std::scoped_lock lock(engine->mutex);
        auto res = engine->playback->set_subtitle_track(track_index);
        return res.is_ok() ? 0 : to_c_error(res.error().code);
    } catch (...) {
        return -static_cast<int>(koyuki::core::ErrorCode::InternalError);
    }
}

void koyuki_engine_set_volume(KoyukiEngine* engine, double volume) {
    if (engine == nullptr || !engine->playback) {
        return;
    }
    std::scoped_lock lock(engine->mutex);
    engine->playback->set_volume(volume);
}

void koyuki_engine_set_night_mode(KoyukiEngine* engine, uint8_t enabled) {
    if (engine == nullptr || !engine->playback) {
        return;
    }
    engine->playback->set_night_mode(enabled != 0);
}

void koyuki_engine_set_shader_mode(KoyukiEngine* engine, KoyukiShaderMode mode) {
    if (engine == nullptr) {
        return;
    }
    engine->shader_mode.store(mode, std::memory_order_release);
}

int koyuki_engine_poll_video_frame(KoyukiEngine* engine, KoyukiVideoFrame* out_frame) {
    if (out_frame == nullptr) {
        return -static_cast<int>(koyuki::core::ErrorCode::InvalidArgument);
    }
    std::memset(out_frame, 0, sizeof(KoyukiVideoFrame));
    if (engine == nullptr || !engine->playback || !engine->playback->is_open()) {
        return -static_cast<int>(koyuki::core::ErrorCode::NotInitialized);
    }

    std::scoped_lock lock(engine->mutex);
    engine->last_host_poll = KoyukiEngine::Clock::now();
    auto frame = engine->playback->poll_video_frame();
    if (!frame) {
        // The picture on screen may still be read from, so it is kept until a newer one is due.
        return 0;
    }
    engine->current_frame = std::move(frame);

    const koyuki::decode::VideoFrame& src = *engine->current_frame;
    out_frame->pts_ns = src.pts_ns;
    out_frame->planes[0] = src.y_plane();
    out_frame->planes[1] = src.u_plane();
    out_frame->strides[0] = src.y_stride;
    out_frame->strides[1] = src.u_stride;
    if (src.v_stride > 0) {
        out_frame->planes[2] = src.v_plane();
        out_frame->strides[2] = src.v_stride;
    }
    out_frame->width = src.width;
    out_frame->height = src.height;
    out_frame->sample_aspect = src.sample_aspect;
    out_frame->pixel_format = to_c_pixel_format(src.format);
    out_frame->color_space = to_c_color_space(src.color_space);
    out_frame->color_transfer = to_c_color_transfer(src.color_transfer);
    out_frame->full_range = src.color_range == koyuki::decode::ColorRange::Full ? 1u : 0u;
    return 1;
}

int koyuki_engine_render_subtitles(KoyukiEngine* engine,
                                   uint32_t width,
                                   uint32_t height,
                                   KoyukiSubtitleImage* out_image) {
    if (out_image == nullptr) {
        return -static_cast<int>(koyuki::core::ErrorCode::InvalidArgument);
    }
    std::memset(out_image, 0, sizeof(KoyukiSubtitleImage));
    if (width == 0 || height == 0) {
        return -static_cast<int>(koyuki::core::ErrorCode::InvalidArgument);
    }
    if (engine == nullptr || !engine->playback || !engine->playback->is_open()) {
        return -static_cast<int>(koyuki::core::ErrorCode::NotInitialized);
    }

    std::scoped_lock lock(engine->mutex);
    const auto* overlay = engine->playback->update_subtitles(width, height);
    if (overlay == nullptr) {
        return 0;
    }
    out_image->rgba = overlay->rgba.data();
    out_image->width = overlay->width;
    out_image->height = overlay->height;
    out_image->generation = overlay->generation;
    return 1;
}

void koyuki_engine_get_stats(const KoyukiEngine* engine, KoyukiStats* out_stats) {
    if (out_stats == nullptr) {
        return;
    }
    std::memset(out_stats, 0, sizeof(KoyukiStats));
    if (engine == nullptr || !engine->playback) {
        return;
    }

    std::scoped_lock lock(engine->mutex);
    const auto st = engine->playback->stats();
    const auto& info = engine->playback->media_info();
    out_stats->fps = info.fps;
    out_stats->av_drift_ms = st.av_drift_ms;
    out_stats->gpu_pass_ms = engine->gpu_pass_ms.load(std::memory_order_acquire);
    out_stats->dropped_frames = st.dropped_frames;
    out_stats->video_queue_fill = st.video_queue_fill;
    out_stats->audio_ring_fill_pct = st.audio_ring_fill_pct;
    out_stats->hw_decode_active = st.hw_decode_active ? 1u : 0u;
    out_stats->simd_avx2_active = st.simd_avx2_active ? 1u : 0u;
}

} // extern "C"
