#include "audio/miniaudio_sink.hpp"

#include <cstring>

#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_ENGINE
#define MA_NO_NODE_GRAPH
#define MA_NO_RESOURCE_MANAGER
#define MINIAUDIO_IMPLEMENTATION

#if defined(_MSC_VER)
#pragma warning(push, 0)
#elif defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wpedantic"
#endif

#include <miniaudio.h>

#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace koyuki::audio {

struct MiniaudioSink::Impl {
    ma_device device{};
    bool initialized{false};
    AudioRenderCallback callback{nullptr};
    void* user_data{nullptr};
    uint32_t channels{2};

    // OS real-time audio callback: zero allocation, zero locks.
    static void data_callback(ma_device* dev,
                              void* output,
                              const void* /*input*/,
                              ma_uint32 frame_count) noexcept {
        auto* self = static_cast<Impl*>(dev->pUserData);
        auto* out_f32 = static_cast<float*>(output);
        if (self != nullptr && self->callback != nullptr) {
            self->callback(out_f32,
                           static_cast<size_t>(frame_count),
                           self->channels,
                           self->user_data);
        } else if (out_f32 != nullptr && self != nullptr) {
            std::memset(out_f32,
                        0,
                        static_cast<size_t>(frame_count) * static_cast<size_t>(self->channels) *
                            sizeof(float));
        }
    }
};

MiniaudioSink::MiniaudioSink() noexcept = default;

MiniaudioSink::~MiniaudioSink() noexcept {
    close();
}

core::Result<void> MiniaudioSink::open(AudioSpec spec,
                                       AudioRenderCallback callback,
                                       void* user_data) {
    close();

    if (callback == nullptr || spec.sample_rate == 0 || spec.channels == 0) {
        return core::Error{core::ErrorCode::InvalidArgument, "invalid audio sink configuration"};
    }

    auto impl = std::make_unique<Impl>();
    impl->callback = callback;
    impl->user_data = user_data;
    impl->channels = spec.channels;

    ma_device_config config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_f32;
    config.playback.channels = spec.channels;
    config.sampleRate = spec.sample_rate;
    config.periodSizeInFrames = spec.period_frames;
    config.periods = 2;
    config.dataCallback = &Impl::data_callback;
    config.pUserData = impl.get();

    const ma_result res = ma_device_init(nullptr, &config, &impl->device);
    if (res != MA_SUCCESS) {
        return core::Error{core::ErrorCode::IoError,
                           "ma_device_init failed",
                           static_cast<int32_t>(res)};
    }

    impl->initialized = true;
    spec_ = spec;
    spec_.sample_rate = impl->device.sampleRate;
    spec_.channels = impl->device.playback.channels;
    spec_.period_frames = impl->device.playback.internalPeriodSizeInFrames;
    impl->channels = spec_.channels;

    const uint64_t total_buf_frames =
        static_cast<uint64_t>(impl->device.playback.internalPeriodSizeInFrames) *
        static_cast<uint64_t>(impl->device.playback.internalPeriods);
    latency_ns_ = spec_.sample_rate > 0
                      ? static_cast<int64_t>((total_buf_frames * 1'000'000'000ULL) /
                                             static_cast<uint64_t>(spec_.sample_rate))
                      : 0;

    callback_ = callback;
    user_data_ = user_data;
    impl_ = std::move(impl);
    return core::Result<void>::ok();
}

core::Result<void> MiniaudioSink::start() {
    if (!impl_ || !impl_->initialized) {
        return core::Error{core::ErrorCode::NotInitialized, "MiniaudioSink is not open"};
    }
    if (running_.load(std::memory_order_acquire)) {
        return core::Result<void>::ok();
    }

    const ma_result res = ma_device_start(&impl_->device);
    if (res != MA_SUCCESS) {
        return core::Error{core::ErrorCode::IoError,
                           "ma_device_start failed",
                           static_cast<int32_t>(res)};
    }
    running_.store(true, std::memory_order_release);
    return core::Result<void>::ok();
}

void MiniaudioSink::stop() noexcept {
    if (!impl_ || !impl_->initialized) {
        return;
    }
    if (running_.exchange(false, std::memory_order_acq_rel)) {
        ma_device_stop(&impl_->device);
    }
}

void MiniaudioSink::close() noexcept {
    stop();
    if (impl_) {
        if (impl_->initialized) {
            ma_device_uninit(&impl_->device);
            impl_->initialized = false;
        }
        impl_.reset();
    }
    callback_ = nullptr;
    user_data_ = nullptr;
    latency_ns_ = 0;
}

} // namespace koyuki::audio
