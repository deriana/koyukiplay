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
#include <chrono>
#include <cstring>
#include <thread>
#include <vector>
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

    AudioSpec spec{};
    UINT32 buffer_frames{0};
    AudioRenderCallback callback{nullptr};
    void* user_data{nullptr};
    std::vector<float> discard_buffer{}; // One 10 ms block, used only while the device is gone
    std::atomic<bool> stop_flag{false};
    std::thread render_thread{};

    ~Impl() {
        // COM objects have to be released before COM itself is shut down.
        release_device();
        if (com_initialized) {
            CoUninitialize();
        }
    }

    void release_device() noexcept {
        render_client.reset();
        client.reset();
        device.reset();
    }

    // Opens the current default render endpoint for `spec`, bound to `sample_event`.
    [[nodiscard]] core::Result<void> open_device() {
        release_device();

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
            return core::Error{
                core::ErrorCode::IoError, "no default WASAPI audio render device", hr};
        }
        device.reset(raw_dev);

        IAudioClient* raw_client = nullptr;
        hr = device->Activate(
            __uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&raw_client));
        if (FAILED(hr) || raw_client == nullptr) {
            return core::Error{core::ErrorCode::IoError, "IAudioClient activation failed", hr};
        }
        client.reset(raw_client);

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
        (void)client->GetDevicePeriod(&default_period, &min_period);
        const REFERENCE_TIME req_duration = default_period > 0 ? default_period : 100'000; // 10 ms

        const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        hr = client->Initialize(
            AUDCLNT_SHAREMODE_SHARED, flags, req_duration, 0, &wf.Format, nullptr);
        if (FAILED(hr)) {
            return core::Error{core::ErrorCode::IoError, "IAudioClient::Initialize failed", hr};
        }

        hr = client->SetEventHandle(sample_event.get());
        if (FAILED(hr)) {
            return core::Error{core::ErrorCode::IoError, "IAudioClient::SetEventHandle failed", hr};
        }

        hr = client->GetBufferSize(&buffer_frames);
        if (FAILED(hr) || buffer_frames == 0) {
            return core::Error{core::ErrorCode::IoError, "IAudioClient::GetBufferSize failed", hr};
        }

        IAudioRenderClient* raw_render = nullptr;
        hr = client->GetService(
            __uuidof(IAudioRenderClient), reinterpret_cast<void**>(&raw_render));
        if (FAILED(hr) || raw_render == nullptr) {
            return core::Error{
                core::ErrorCode::IoError, "IAudioRenderClient GetService failed", hr};
        }
        render_client.reset(raw_render);
        return core::Result<void>::ok();
    }

    [[nodiscard]] HRESULT start_stream() noexcept {
        // Pre-fill initial buffer with silence before starting WASAPI event stream.
        BYTE* raw_buf = nullptr;
        if (SUCCEEDED(render_client->GetBuffer(buffer_frames, &raw_buf)) && raw_buf != nullptr) {
            std::memset(raw_buf,
                        0,
                        static_cast<size_t>(buffer_frames) * static_cast<size_t>(spec.channels) *
                            sizeof(float));
            (void)render_client->ReleaseBuffer(buffer_frames, 0);
        }
        return client->Start();
    }

    // Keeps consuming audio in real time without a device, so the audio-master clock and the
    // video keep running, and retries the default endpoint once per second. Returns false when
    // the sink is being stopped.
    [[nodiscard]] bool run_without_device() {
        using Clock = std::chrono::steady_clock;
        constexpr auto kBlock = std::chrono::milliseconds(10);
        constexpr auto kRetryInterval = std::chrono::seconds(1);

        core::Logger::warn("audio.wasapi", "audio device lost; waiting for a new one");
        release_device();
        const size_t block_frames = discard_buffer.size() / spec.channels;
        auto next_block = Clock::now();
        auto next_retry = next_block + kRetryInterval;

        while (!stop_flag.load(std::memory_order_acquire)) {
            const auto now = Clock::now();
            if (now >= next_retry) {
                if (open_device().is_ok() && SUCCEEDED(start_stream())) {
                    core::Logger::info("audio.wasapi", "audio device recovered");
                    return true;
                }
                release_device();
                next_retry = Clock::now() + kRetryInterval;
            }
            while (next_block <= now) {
                callback(discard_buffer.data(), block_frames, spec.channels, user_data);
                next_block += kBlock;
            }
            if (WaitForSingleObject(stop_event.get(), 10) == WAIT_OBJECT_0) {
                return false;
            }
        }
        return false;
    }

    // Real-time audio pump thread: zero heap allocation, zero mutex while a device is present.
    void render_loop() noexcept {
        // Reopening a lost device creates COM objects on this thread.
        const bool com_ready = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        DWORD task_idx = 0;
        HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_idx);

        const HANDLE wait_handles[2] = {stop_event.get(), sample_event.get()};
        while (!stop_flag.load(std::memory_order_acquire)) {
            const DWORD wait_res = WaitForMultipleObjects(2, wait_handles, FALSE, 50);
            if (wait_res == WAIT_OBJECT_0 || stop_flag.load(std::memory_order_acquire)) {
                break;
            }

            const HRESULT hr = render_block();
            // Unplugged, disabled, reformatted, or the audio service restarted: this client can
            // never recover, unlike transient GetBuffer errors.
            const bool lost = hr == AUDCLNT_E_DEVICE_INVALIDATED ||
                              hr == AUDCLNT_E_RESOURCES_INVALIDATED ||
                              hr == AUDCLNT_E_SERVICE_NOT_RUNNING;
            if (lost && !run_without_device()) {
                break;
            }
        }

        if (mmcss != nullptr) {
            AvRevertMmThreadCharacteristics(mmcss);
        }
        if (com_ready) {
            CoUninitialize();
        }
    }

    [[nodiscard]] HRESULT render_block() noexcept {
        UINT32 padding = 0;
        HRESULT hr = client->GetCurrentPadding(&padding);
        if (FAILED(hr)) {
            return hr;
        }
        const UINT32 avail = buffer_frames > padding ? (buffer_frames - padding) : 0;
        if (avail == 0) {
            return S_OK;
        }

        BYTE* raw_buf = nullptr;
        hr = render_client->GetBuffer(avail, &raw_buf);
        if (FAILED(hr) || raw_buf == nullptr) {
            return hr;
        }
        callback(reinterpret_cast<float*>(raw_buf),
                 static_cast<size_t>(avail),
                 spec.channels,
                 user_data);
        return render_client->ReleaseBuffer(avail, 0);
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

    impl->spec = spec;
    impl->callback = callback;
    impl->user_data = user_data;
    impl->discard_buffer.assign(
        static_cast<size_t>(std::max<uint32_t>(spec.sample_rate / 100, 1)) * spec.channels, 0.0f);
    impl->sample_event.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    impl->stop_event.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!impl->sample_event || !impl->stop_event) {
        return core::Error{core::ErrorCode::InternalError, "CreateEventW failed for WASAPI"};
    }

    if (auto res = impl->open_device(); res.is_err()) {
        return res;
    }

    REFERENCE_TIME stream_latency = 0;
    (void)impl->client->GetStreamLatency(&stream_latency);
    const int64_t buf_ns = static_cast<int64_t>(
        (static_cast<uint64_t>(impl->buffer_frames) * 1'000'000'000ULL) / spec.sample_rate);
    const int64_t hw_ns = static_cast<int64_t>(stream_latency) * 100LL; // 100-ns units -> ns
    latency_ns_ = std::max(buf_ns, hw_ns);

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

    ResetEvent(impl_->stop_event.get());
    impl_->stop_flag.store(false, std::memory_order_release);

    const HRESULT hr = impl_->start_stream();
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
    impl_.reset();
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
