#include "audio/wasapi_sink.hpp"

#include "audio/miniaudio_sink.hpp"
#include "core/logger.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <audioclient.h>
#include <avrt.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <windows.h>

#include <algorithm>
#include <cstring>
#include <thread>
#endif

namespace koyuki::audio {

#if defined(_WIN32)

namespace {

template <typename T>
struct ComDeleter {
    void operator()(T* ptr) const noexcept {
        if (ptr != nullptr) {
            ptr->Release();
        }
    }
};

template <typename T>
using ComPtr = std::unique_ptr<T, ComDeleter<T>>;

struct HandleDeleter {
    void operator()(HANDLE h) const noexcept {
        if (h != nullptr && h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
        }
    }
};

using UniqueHandle = std::unique_ptr<void, HandleDeleter>;

} // namespace

struct WasapiSink::Impl {
    bool com_initialized{false};
    ComPtr<IMMDevice> device{};
    ComPtr<IAudioClient> client{};
    ComPtr<IAudioRenderClient> render_client{};
    UniqueHandle sample_event{};
    UniqueHandle stop_event{};

    UINT32 buffer_frames{0};
    AudioRenderCallback callback{nullptr};
    void* user_data{nullptr};
    uint32_t channels{2};
    std::atomic<bool> stop_flag{false};
    std::thread render_thread{};

    // Real-time audio pump thread: zero heap allocation, zero mutex.
    void render_loop() noexcept {
        DWORD task_idx = 0;
        HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_idx);

        const HANDLE wait_handles[2] = {stop_event.get(), sample_event.get()};
        while (!stop_flag.load(std::memory_order_acquire)) {
            const DWORD wait_res = WaitForMultipleObjects(2, wait_handles, FALSE, 50);
            if (wait_res == WAIT_OBJECT_0 || stop_flag.load(std::memory_order_acquire)) {
                break;
            }

            UINT32 padding = 0;
            if (FAILED(client->GetCurrentPadding(&padding))) {
                continue;
            }
            const UINT32 avail = buffer_frames > padding ? (buffer_frames - padding) : 0;
            if (avail == 0) {
                continue;
            }

            BYTE* raw_buf = nullptr;
            if (FAILED(render_client->GetBuffer(avail, &raw_buf)) || raw_buf == nullptr) {
                continue;
            }

            auto* out_f32 = reinterpret_cast<float*>(raw_buf);
            if (callback != nullptr) {
                callback(out_f32, static_cast<size_t>(avail), channels, user_data);
            } else {
                std::memset(out_f32,
                            0,
                            static_cast<size_t>(avail) * static_cast<size_t>(channels) *
                                sizeof(float));
            }
            (void)render_client->ReleaseBuffer(avail, 0);
        }

        if (mmcss != nullptr) {
            AvRevertMmThreadCharacteristics(mmcss);
        }
    }
};

WasapiSink::WasapiSink() noexcept = default;

WasapiSink::~WasapiSink() noexcept {
    close();
}

core::Result<void> WasapiSink::open(AudioSpec spec,
                                    AudioRenderCallback callback,
                                    void* user_data) {
    close();

    if (callback == nullptr || spec.sample_rate == 0 || spec.channels == 0) {
        return core::Error{core::ErrorCode::InvalidArgument, "invalid WASAPI audio spec"};
    }

    auto impl = std::make_unique<Impl>();

    const HRESULT co_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(co_hr)) {
        impl->com_initialized = true;
    } else if (co_hr != RPC_E_CHANGED_MODE) {
        return core::Error{core::ErrorCode::IoError, "CoInitializeEx failed", co_hr};
    }

    IMMDeviceEnumerator* raw_enum = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator),
                                  nullptr,
                                  CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator),
                                  reinterpret_cast<void**>(&raw_enum));
    if (FAILED(hr) || raw_enum == nullptr) {
        return core::Error{core::ErrorCode::IoError, "MMDeviceEnumerator creation failed", hr};
    }
    ComPtr<IMMDeviceEnumerator> enumerator(raw_enum);

    IMMDevice* raw_dev = nullptr;
    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &raw_dev);
    if (FAILED(hr) || raw_dev == nullptr) {
        return core::Error{core::ErrorCode::IoError, "no default WASAPI audio render device", hr};
    }
    impl->device.reset(raw_dev);

    IAudioClient* raw_client = nullptr;
    hr = impl->device->Activate(
        __uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&raw_client));
    if (FAILED(hr) || raw_client == nullptr) {
        return core::Error{core::ErrorCode::IoError, "IAudioClient activation failed", hr};
    }
    impl->client.reset(raw_client);

    WAVEFORMATEXTENSIBLE wf{};
    wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wf.Format.nChannels = static_cast<WORD>(spec.channels);
    wf.Format.nSamplesPerSec = spec.sample_rate;
    wf.Format.wBitsPerSample = 32;
    wf.Format.nBlockAlign = static_cast<WORD>(spec.channels * sizeof(float));
    wf.Format.nAvgBytesPerSec = spec.sample_rate * wf.Format.nBlockAlign;
    wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wf.Samples.wValidBitsPerSample = 32;
    wf.dwChannelMask = (spec.channels == 1) ? SPEAKER_FRONT_CENTER
                                            : (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT);
    wf.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;

    REFERENCE_TIME default_period = 0;
    REFERENCE_TIME min_period = 0;
    (void)impl->client->GetDevicePeriod(&default_period, &min_period);
    const REFERENCE_TIME req_duration = default_period > 0 ? default_period : 100'000; // 10 ms

    const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                        AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    hr = impl->client->Initialize(
        AUDCLNT_SHAREMODE_SHARED, flags, req_duration, 0, &wf.Format, nullptr);
    if (FAILED(hr)) {
        return core::Error{core::ErrorCode::IoError, "IAudioClient::Initialize failed", hr};
    }

    impl->sample_event.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    impl->stop_event.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!impl->sample_event || !impl->stop_event) {
        return core::Error{core::ErrorCode::InternalError, "CreateEventW failed for WASAPI"};
    }

    hr = impl->client->SetEventHandle(impl->sample_event.get());
    if (FAILED(hr)) {
        return core::Error{core::ErrorCode::IoError, "IAudioClient::SetEventHandle failed", hr};
    }

    hr = impl->client->GetBufferSize(&impl->buffer_frames);
    if (FAILED(hr) || impl->buffer_frames == 0) {
        return core::Error{core::ErrorCode::IoError, "IAudioClient::GetBufferSize failed", hr};
    }

    IAudioRenderClient* raw_render = nullptr;
    hr = impl->client->GetService(
        __uuidof(IAudioRenderClient), reinterpret_cast<void**>(&raw_render));
    if (FAILED(hr) || raw_render == nullptr) {
        return core::Error{core::ErrorCode::IoError, "IAudioRenderClient GetService failed", hr};
    }
    impl->render_client.reset(raw_render);

    REFERENCE_TIME stream_latency = 0;
    (void)impl->client->GetStreamLatency(&stream_latency);
    const int64_t buf_ns = static_cast<int64_t>(
        (static_cast<uint64_t>(impl->buffer_frames) * 1'000'000'000ULL) / spec.sample_rate);
    const int64_t hw_ns = static_cast<int64_t>(stream_latency) * 100LL; // 100-ns units -> ns
    latency_ns_ = std::max(buf_ns, hw_ns);

    impl->callback = callback;
    impl->user_data = user_data;
    impl->channels = spec.channels;

    spec_ = spec;
    spec_.period_frames = impl->buffer_frames;
    callback_ = callback;
    user_data_ = user_data;
    impl_ = std::move(impl);
    core::Logger::info("audio.wasapi", "opened native event-driven WASAPI audio sink");
    return core::Result<void>::ok();
}

core::Result<void> WasapiSink::start() {
    if (!impl_ || !impl_->client || !impl_->render_client) {
        return core::Error{core::ErrorCode::NotInitialized, "WasapiSink is not open"};
    }
    if (running_.load(std::memory_order_acquire)) {
        return core::Result<void>::ok();
    }

    // Pre-fill initial buffer with silence before starting WASAPI event stream.
    BYTE* raw_buf = nullptr;
    if (SUCCEEDED(impl_->render_client->GetBuffer(impl_->buffer_frames, &raw_buf)) &&
        raw_buf != nullptr) {
        std::memset(raw_buf,
                    0,
                    static_cast<size_t>(impl_->buffer_frames) *
                        static_cast<size_t>(impl_->channels) * sizeof(float));
        (void)impl_->render_client->ReleaseBuffer(impl_->buffer_frames, 0);
    }

    ResetEvent(impl_->stop_event.get());
    impl_->stop_flag.store(false, std::memory_order_release);

    const HRESULT hr = impl_->client->Start();
    if (FAILED(hr)) {
        return core::Error{core::ErrorCode::IoError, "IAudioClient::Start failed", hr};
    }

    running_.store(true, std::memory_order_release);
    impl_->render_thread = std::thread(&Impl::render_loop, impl_.get());
    return core::Result<void>::ok();
}

void WasapiSink::stop() noexcept {
    if (!impl_) {
        return;
    }
    if (running_.exchange(false, std::memory_order_acq_rel)) {
        impl_->stop_flag.store(true, std::memory_order_release);
        if (impl_->stop_event) {
            SetEvent(impl_->stop_event.get());
        }
        if (impl_->render_thread.joinable()) {
            impl_->render_thread.join();
        }
        if (impl_->client) {
            (void)impl_->client->Stop();
        }
    }
}

void WasapiSink::close() noexcept {
    stop();
    if (impl_) {
        impl_->render_client.reset();
        impl_->client.reset();
        impl_->device.reset();
        impl_->sample_event.reset();
        impl_->stop_event.reset();
        if (impl_->com_initialized) {
            CoUninitialize();
            impl_->com_initialized = false;
        }
        impl_.reset();
    }
    callback_ = nullptr;
    user_data_ = nullptr;
    latency_ns_ = 0;
}

#else

struct WasapiSink::Impl {};

WasapiSink::WasapiSink() noexcept = default;
WasapiSink::~WasapiSink() noexcept = default;

core::Result<void> WasapiSink::open(AudioSpec, AudioRenderCallback, void*) {
    return core::Error{core::ErrorCode::Unsupported, "WASAPI is Windows-only"};
}

core::Result<void> WasapiSink::start() {
    return core::Error{core::ErrorCode::Unsupported, "WASAPI is Windows-only"};
}

void WasapiSink::stop() noexcept {}
void WasapiSink::close() noexcept {}

#endif

std::unique_ptr<IAudioSink> create_native_audio_sink() {
#if defined(_WIN32)
    return std::make_unique<WasapiSink>();
#else
    return std::make_unique<MiniaudioSink>();
#endif
}

} // namespace koyuki::audio
