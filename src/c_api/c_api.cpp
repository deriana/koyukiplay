#include "koyukiplay/c_api.h"

#include "app/playback_engine.hpp"
#include "audio/null_audio_sink.hpp"
#include "core/result.hpp"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>

struct KoyukiEngine {
    std::unique_ptr<koyuki::app::PlaybackEngine> playback{};
    std::atomic<KoyukiShaderMode> shader_mode{KOYUKI_SHADER_OFF};
    std::atomic<double> gpu_pass_ms{0.0};
    bool headless_audio{false};
};

namespace {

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
        auto* engine = new (std::nothrow) KoyukiEngine();
        if (engine == nullptr) {
            return nullptr;
        }
        engine->headless_audio = env_wants_headless_audio();
        if (engine->headless_audio) {
            engine->playback = std::make_unique<koyuki::app::PlaybackEngine>(
                std::make_unique<koyuki::audio::NullAudioSink>());
        } else {
            engine->playback = std::make_unique<koyuki::app::PlaybackEngine>();
        }
        return engine;
    } catch (...) {
        return nullptr;
    }
}

void koyuki_engine_destroy(KoyukiEngine* engine) {
    if (engine == nullptr) {
        return;
    }
    try {
        if (engine->playback) {
            engine->playback->close();
        }
        delete engine;
    } catch (...) {
        delete engine;
    }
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

        auto res = engine->playback->open(utf8_path, opts);
        if (res.is_err() && !engine->headless_audio &&
            res.error().code == koyuki::core::ErrorCode::IoError) {
            // If no OS audio endpoint exists (headless CI/server), fall back cleanly to NullAudioSink.
            engine->playback = std::make_unique<koyuki::app::PlaybackEngine>(
                std::make_unique<koyuki::audio::NullAudioSink>());
            engine->headless_audio = true;
            res = engine->playback->open(utf8_path, opts);
        }
        return res.is_ok() ? 0 : to_c_error(res.error().code);
    } catch (...) {
        return -static_cast<int>(koyuki::core::ErrorCode::InternalError);
    }
}

void koyuki_engine_play(KoyukiEngine* engine) {
    if (engine == nullptr || !engine->playback) {
        return;
    }
    engine->playback->play();
}

void koyuki_engine_pause(KoyukiEngine* engine) {
    if (engine == nullptr || !engine->playback) {
        return;
    }
    engine->playback->pause();
}

int koyuki_engine_seek_ns(KoyukiEngine* engine, int64_t target_ns) {
    if (engine == nullptr || !engine->playback || !engine->playback->is_open()) {
        return -static_cast<int>(koyuki::core::ErrorCode::NotInitialized);
    }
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
        auto res = engine->playback->set_subtitle_track(track_index);
        return res.is_ok() ? 0 : to_c_error(res.error().code);
    } catch (...) {
        return -static_cast<int>(koyuki::core::ErrorCode::InternalError);
    }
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

void koyuki_engine_get_stats(const KoyukiEngine* engine, KoyukiStats* out_stats) {
    if (out_stats == nullptr) {
        return;
    }
    std::memset(out_stats, 0, sizeof(KoyukiStats));
    if (engine == nullptr || !engine->playback) {
        return;
    }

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
