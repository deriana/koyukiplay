#include "decode/hw_context.hpp"

#include "core/logger.hpp"

#include <cstring>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <d3d11.h>
#include <dxgi1_2.h>
#include <windows.h>

extern "C" {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4244)
#endif
#include <libavutil/hwcontext_d3d11va.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
}
#elif defined(__linux__)
#include <dlfcn.h>
#endif

namespace koyuki::decode {

namespace {

struct AVBufferRefDeleter {
    void operator()(AVBufferRef* ref) const noexcept {
        if (ref != nullptr) {
            av_buffer_unref(&ref);
        }
    }
};

using AVBufferRefPtr = std::unique_ptr<AVBufferRef, AVBufferRefDeleter>;

#if defined(__linux__)
// Some builds of FFmpeg load these when they are first used, and end the program if one is missing.
[[nodiscard]] bool has_vaapi_libraries() noexcept {
    for (const char* name : {"libdrm.so.2", "libva.so.2", "libva-drm.so.2"}) {
        void* library = dlopen(name, RTLD_LAZY | RTLD_LOCAL);
        if (library == nullptr) {
            return false;
        }
        dlclose(library);
    }
    return true;
}
#endif

#if defined(_WIN32)
struct SharedSurfaceSlot {
    ID3D11Texture2D* texture{nullptr};
    ID3D11Query* copy_done_query{nullptr};
    HANDLE nt_handle{nullptr};
    UINT width{0};
    UINT height{0};
    DXGI_FORMAT format{DXGI_FORMAT_UNKNOWN};
    uint64_t generation{0};

    void release() noexcept {
        if (copy_done_query != nullptr) {
            copy_done_query->Release();
            copy_done_query = nullptr;
        }
        if (nt_handle != nullptr) {
            CloseHandle(nt_handle);
            nt_handle = nullptr;
        }
        if (texture != nullptr) {
            texture->Release();
            texture = nullptr;
        }
    }
};
#endif

} // namespace

struct HwContext::Impl {
    AVBufferRefPtr device_ref{};

#if defined(_WIN32)
    std::array<SharedSurfaceSlot, kSharedSurfaceCount> shared_slots{};
    uint64_t next_generation{0};

    void release_shared_surfaces() noexcept {
        for (auto& slot : shared_slots) {
            slot.release();
        }
    }

    // Recreates only the slot about to be written. The others may hold frames of the previous
    // resolution that are still queued for display, and their handles must stay open.
    [[nodiscard]] bool ensure_shared_surface(
        SharedSurfaceSlot& slot, ID3D11Device* dev, UINT w, UINT h, DXGI_FORMAT fmt) noexcept {
        if (dev == nullptr || w == 0 || h == 0) {
            return false;
        }
        if (slot.texture != nullptr && slot.width == w && slot.height == h && slot.format == fmt) {
            return true;
        }
        slot.release();

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = fmt;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
        HRESULT hr = dev->CreateTexture2D(&desc, nullptr, &slot.texture);

        if (SUCCEEDED(hr)) {
            D3D11_QUERY_DESC qdesc{};
            qdesc.Query = D3D11_QUERY_EVENT;
            hr = dev->CreateQuery(&qdesc, &slot.copy_done_query);
        }
        if (SUCCEEDED(hr)) {
            IDXGIResource1* dxgi_res = nullptr;
            hr = slot.texture->QueryInterface(__uuidof(IDXGIResource1),
                                              reinterpret_cast<void**>(&dxgi_res));
            if (SUCCEEDED(hr)) {
                hr = dxgi_res->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &slot.nt_handle);
                dxgi_res->Release();
            }
        }
        if (FAILED(hr)) {
            slot.release();
            return false;
        }

        slot.width = w;
        slot.height = h;
        slot.format = fmt;
        slot.generation = ++next_generation;
        return true;
    }
#endif
};

HwContext::HwContext() noexcept = default;

HwContext::~HwContext() noexcept {
    shutdown();
}

core::Result<void> HwContext::initialize() {
    shutdown();

    auto impl = std::make_unique<Impl>();

#if defined(_WIN32)
    AVBufferRef* raw_ref = nullptr;
    const int ret = av_hwdevice_ctx_create(&raw_ref, AV_HWDEVICE_TYPE_D3D11VA, nullptr, nullptr, 0);
    if (ret < 0 || raw_ref == nullptr) {
        return demux::ffmpeg_error(ret, "av_hwdevice_ctx_create(D3D11VA) failed");
    }

    impl->device_ref.reset(raw_ref);

    // Extract DXGI adapter LUID so VulkanRenderer selects the matching physical GPU.
    auto* hw_dev = reinterpret_cast<AVHWDeviceContext*>(raw_ref->data);
    auto* d3d11_ctx = static_cast<AVD3D11VADeviceContext*>(hw_dev->hwctx);
    if (d3d11_ctx != nullptr && d3d11_ctx->device != nullptr) {
        IDXGIDevice* dxgi_dev = nullptr;
        if (SUCCEEDED(d3d11_ctx->device->QueryInterface(__uuidof(IDXGIDevice),
                                                        reinterpret_cast<void**>(&dxgi_dev))) &&
            dxgi_dev != nullptr) {
            IDXGIAdapter* adapter = nullptr;
            if (SUCCEEDED(dxgi_dev->GetAdapter(&adapter)) && adapter != nullptr) {
                DXGI_ADAPTER_DESC desc{};
                if (SUCCEEDED(adapter->GetDesc(&desc))) {
                    static_assert(sizeof(desc.AdapterLuid) == 8);
                    std::memcpy(adapter_luid_.bytes.data(), &desc.AdapterLuid, 8);
                    adapter_luid_.valid = true;
                }
                adapter->Release();
            }
            dxgi_dev->Release();
        }
    }

    impl_ = std::move(impl);
    backend_ = HwBackend::D3D11VA;
    hw_pix_fmt_ = AV_PIX_FMT_D3D11;
    core::Logger::info("decode.hw", "initialized D3D11VA hardware decode context");
    return core::Result<void>::ok();

#elif defined(__linux__)
    if (!has_vaapi_libraries()) {
        return core::Error{core::ErrorCode::Unsupported, "The VA-API libraries are not installed"};
    }
    AVDictionary* options = nullptr;
    // Through X11 it would need yet another library.
    av_dict_set(&options, "connection_type", "drm", 0);
    AVBufferRef* raw_ref = nullptr;
    const int ret =
        av_hwdevice_ctx_create(&raw_ref, AV_HWDEVICE_TYPE_VAAPI, nullptr, options, 0);
    av_dict_free(&options);
    if (ret < 0 || raw_ref == nullptr) {
        return demux::ffmpeg_error(ret, "av_hwdevice_ctx_create(VAAPI) failed");
    }

    impl->device_ref.reset(raw_ref);
    impl_ = std::move(impl);
    backend_ = HwBackend::VAAPI;
    hw_pix_fmt_ = AV_PIX_FMT_VAAPI;
    core::Logger::info("decode.hw", "initialized VA-API hardware decode context");
    return core::Result<void>::ok();

#else
    return core::Error{core::ErrorCode::Unsupported, "hardware decode not supported on platform"};
#endif
}

void HwContext::shutdown() noexcept {
    if (impl_) {
#if defined(_WIN32)
        impl_->release_shared_surfaces();
#endif
        impl_->device_ref.reset();
        impl_.reset();
    }
    backend_ = HwBackend::None;
    hw_pix_fmt_ = AV_PIX_FMT_NONE;
    adapter_luid_ = AdapterLuid{};
}

AVBufferRef* HwContext::device_ref() const noexcept {
    return impl_ ? impl_->device_ref.get() : nullptr;
}

bool HwContext::export_d3d11_frame(const AVFrame* hw_frame,
                                   uint32_t pool_slot_index,
                                   VideoFrame& out_frame) noexcept {
#if defined(_WIN32)
    if (!impl_ || !impl_->device_ref || hw_frame == nullptr ||
        hw_frame->format != AV_PIX_FMT_D3D11 || hw_frame->data[0] == nullptr ||
        pool_slot_index >= kSharedSurfaceCount) {
        return false;
    }

    auto* src_tex = reinterpret_cast<ID3D11Texture2D*>(hw_frame->data[0]);
    const auto src_slice = static_cast<UINT>(reinterpret_cast<uintptr_t>(hw_frame->data[1]));

    D3D11_TEXTURE2D_DESC src_desc{};
    src_tex->GetDesc(&src_desc);

    PixelFormat surface_fmt = PixelFormat::NV12;
    if (src_desc.Format == DXGI_FORMAT_NV12) {
        surface_fmt = PixelFormat::NV12;
    } else if (src_desc.Format == DXGI_FORMAT_P010) {
        surface_fmt = PixelFormat::P010;
    } else {
        return false;
    }

    auto* hw_dev = reinterpret_cast<AVHWDeviceContext*>(impl_->device_ref->data);
    auto* d3d11_ctx = static_cast<AVD3D11VADeviceContext*>(hw_dev->hwctx);
    if (d3d11_ctx == nullptr || d3d11_ctx->device == nullptr ||
        d3d11_ctx->device_context == nullptr) {
        return false;
    }

    const UINT w = static_cast<UINT>(hw_frame->width);
    const UINT h = static_cast<UINT>(hw_frame->height);

    if (d3d11_ctx->lock != nullptr) {
        d3d11_ctx->lock(d3d11_ctx->lock_ctx);
    }

    // Bind strictly to the caller's FramePool slot index so no unpresented frame is ever overwritten.
    SharedSurfaceSlot& slot = impl_->shared_slots[pool_slot_index];
    if (!impl_->ensure_shared_surface(slot, d3d11_ctx->device, w, h, src_desc.Format)) {
        if (d3d11_ctx->unlock != nullptr) {
            d3d11_ctx->unlock(d3d11_ctx->lock_ctx);
        }
        return false;
    }

    D3D11_BOX src_box{};
    src_box.left = 0;
    src_box.top = 0;
    src_box.front = 0;
    src_box.right = w;
    src_box.bottom = h;
    src_box.back = 1;

    // GPU-to-GPU VRAM copy + D3D11 event query wait on the decoder thread guarantees
    // cross-API coherence before Vulkan samples this shared texture in yuv_to_rgb.comp.
    d3d11_ctx->device_context->CopySubresourceRegion(
        slot.texture, 0, 0, 0, 0, src_tex, src_slice, &src_box);
    d3d11_ctx->device_context->End(slot.copy_done_query);
    d3d11_ctx->device_context->Flush();

    for (int spin = 0; spin < 2000; ++spin) {
        const HRESULT qhr = d3d11_ctx->device_context->GetData(
            slot.copy_done_query, nullptr, 0, 0);
        if (qhr == S_OK || FAILED(qhr)) {
            break;
        }
        if (spin > 32) {
            std::this_thread::yield();
        }
    }

    if (d3d11_ctx->unlock != nullptr) {
        d3d11_ctx->unlock(d3d11_ctx->lock_ctx);
    }

    out_frame.format = PixelFormat::D3D11Shared;
    out_frame.hw_surface_format = surface_fmt;
    out_frame.width = static_cast<int>(w);
    out_frame.height = static_cast<int>(h);
    out_frame.hw_decoded = true;
    out_frame.zero_copy = true;
    out_frame.shared_nt_handle = slot.nt_handle;
    out_frame.shared_slot_index = pool_slot_index;
    out_frame.shared_generation = slot.generation;
    return true;
#else
    (void)hw_frame;
    (void)pool_slot_index;
    (void)out_frame;
    return false;
#endif
}

} // namespace koyuki::decode
