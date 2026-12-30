#include "gpu/vulkan_renderer.hpp"

#include "core/logger.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define VK_USE_PLATFORM_WIN32_KHR
#endif

#define VOLK_IMPLEMENTATION
#include <volk.h>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#if defined(KOYUKI_ENABLE_IMGUI)
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#endif

#include "anime_upscale_comp_spv.hpp"
#include "present_frag_spv.hpp"
#include "present_vert_spv.hpp"
#include "subtitle_blend_frag_spv.hpp"
#include "yuv_to_rgb_comp_spv.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <optional>
#include <utility>
#include <vector>

namespace koyuki::gpu {

namespace {

constexpr uint32_t kFramesInFlight = 2;

struct YuvPushConstants {
    uint32_t width{0};
    uint32_t height{0};
    uint32_t format_mode{0};
    uint32_t color_space{0};
    uint32_t color_transfer{0};
    uint32_t color_range{0};
    float hdr_peak_nits{203.0f};
    float pad{0.0f};
};

struct UpscalePushConstants {
    uint32_t src_width{0};
    uint32_t src_height{0};
    uint32_t dst_width{0};
    uint32_t dst_height{0};
    uint32_t mode{1};
    float sharpness{0.65f};
    float pad0{0.0f};
    float pad1{0.0f};
};

struct PresentPushConstants {
    float scale_x{1.0f};
    float scale_y{1.0f};
    float offset_x{0.0f};
    float offset_y{0.0f};
    float blend_alpha{1.0f};
    float pad{0.0f};
};

struct AllocatedImage {
    VkImage image{VK_NULL_HANDLE};
    VkDeviceMemory memory{VK_NULL_HANDLE};
    VkImageView view{VK_NULL_HANDLE};
    VkImageView secondary_view{VK_NULL_HANDLE}; // Plane 1 view for imported D3D11 multi-planar image
    VkFormat format{VK_FORMAT_UNDEFINED};
    uint32_t width{0};
    uint32_t height{0};
    VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};

    void destroy(VkDevice dev) noexcept {
        if (secondary_view != VK_NULL_HANDLE) {
            vkDestroyImageView(dev, secondary_view, nullptr);
            secondary_view = VK_NULL_HANDLE;
        }
        if (view != VK_NULL_HANDLE) {
            vkDestroyImageView(dev, view, nullptr);
            view = VK_NULL_HANDLE;
        }
        if (image != VK_NULL_HANDLE) {
            vkDestroyImage(dev, image, nullptr);
            image = VK_NULL_HANDLE;
        }
        if (memory != VK_NULL_HANDLE) {
            vkFreeMemory(dev, memory, nullptr);
            memory = VK_NULL_HANDLE;
        }
        format = VK_FORMAT_UNDEFINED;
        width = 0;
        height = 0;
        layout = VK_IMAGE_LAYOUT_UNDEFINED;
    }
};

struct StagingBuffer {
    VkBuffer buffer{VK_NULL_HANDLE};
    VkDeviceMemory memory{VK_NULL_HANDLE};
    void* mapped{nullptr};
    VkDeviceSize size{0};

    void destroy(VkDevice dev) noexcept {
        if (mapped != nullptr && memory != VK_NULL_HANDLE) {
            vkUnmapMemory(dev, memory);
            mapped = nullptr;
        }
        if (buffer != VK_NULL_HANDLE) {
            vkDestroyBuffer(dev, buffer, nullptr);
            buffer = VK_NULL_HANDLE;
        }
        if (memory != VK_NULL_HANDLE) {
            vkFreeMemory(dev, memory, nullptr);
            memory = VK_NULL_HANDLE;
        }
        size = 0;
    }
};

struct FrameSync {
    VkCommandBuffer cmd{VK_NULL_HANDLE};
    VkSemaphore image_available{VK_NULL_HANDLE};
    VkSemaphore render_finished{VK_NULL_HANDLE};
    VkFence in_flight{VK_NULL_HANDLE};
    StagingBuffer staging{};
    StagingBuffer subtitle_staging{};
    uint32_t query_count{0}; // Timestamps written by this slot's last video frame
};

#if defined(_WIN32)
struct ImportedD3D11Slot {
    AllocatedImage image{};
    uint64_t generation{0};
    void* handle{nullptr};

    void destroy(VkDevice dev) noexcept {
        image.destroy(dev);
        generation = 0;
        handle = nullptr;
    }
};
#endif

[[nodiscard]] core::Error vk_error(VkResult res, std::string_view msg) noexcept {
    return core::Error{core::ErrorCode::InternalError, msg, static_cast<int32_t>(res)};
}

// IEEE 754 half to an 8-bit colour channel; everything outside [0, 1] is clamped.
[[nodiscard]] uint8_t half_to_unorm8(uint16_t half) noexcept {
    const uint32_t exponent = (half >> 10U) & 0x1FU;
    const uint32_t mantissa = half & 0x3FFU;
    if ((half & 0x8000U) != 0 || exponent == 0) {
        return 0; // Negative, zero, or far below 1/255
    }
    if (exponent >= 15U) {
        return exponent == 31U && mantissa != 0 ? 0 : 255; // NaN, or at least 1.0
    }
    // value = (1024 + mantissa) * 2^(exponent - 25)
    const uint32_t shift = 25U - exponent;
    return static_cast<uint8_t>(((1024U + mantissa) * 255U + (1U << (shift - 1U))) >> shift);
}

[[nodiscard]] uint32_t find_memory_type(VkPhysicalDevice phys,
                                        uint32_t type_filter,
                                        VkMemoryPropertyFlags properties) noexcept {
    VkPhysicalDeviceMemoryProperties mem_props{};
    vkGetPhysicalDeviceMemoryProperties(phys, &mem_props);
    for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
        if ((type_filter & (1u << i)) != 0 &&
            (mem_props.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    return UINT32_MAX;
}

void cmd_transition_image(VkCommandBuffer cmd,
                          VkImage image,
                          VkImageLayout old_layout,
                          VkImageLayout new_layout,
                          VkPipelineStageFlags2 src_stage,
                          VkAccessFlags2 src_access,
                          VkPipelineStageFlags2 dst_stage,
                          VkAccessFlags2 dst_access) noexcept {
    VkImageMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    barrier.srcStageMask = src_stage;
    barrier.srcAccessMask = src_access;
    barrier.dstStageMask = dst_stage;
    barrier.dstAccessMask = dst_access;
    barrier.oldLayout = old_layout;
    barrier.newLayout = new_layout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.baseMipLevel = 0;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.baseArrayLayer = 0;
    barrier.subresourceRange.layerCount = 1;

    VkDependencyInfo dep{};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(cmd, &dep);
}

VKAPI_ATTR VkBool32 VKAPI_CALL
debug_messenger_callback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                         VkDebugUtilsMessageTypeFlagsEXT /*type*/,
                         const VkDebugUtilsMessengerCallbackDataEXT* data,
                         void* user_data) {
    auto* error_counter = static_cast<std::atomic<uint64_t>*>(user_data);
    const char* msg = (data != nullptr && data->pMessage != nullptr) ? data->pMessage : "";
    if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) {
        if (error_counter != nullptr) {
            error_counter->fetch_add(1, std::memory_order_relaxed);
        }
        core::Logger::error("vulkan.val", msg);
    } else if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0) {
        core::Logger::warn("vulkan.val", msg);
    }
    return VK_FALSE;
}

} // namespace

struct VulkanRenderer::Impl {
    bool initialized{false};
    bool headless{false};
    bool validation_enabled{false};
    bool d3d11_interop_supported{false};
    bool imgui_initialized{false};
    bool swapchain_dirty{false};
    bool swapchain_readable{false};
    bool capture_requested{false};
    RgbaImage window_capture{};

    SDL_Window* window{nullptr};
    std::string adapter_name{};
    float timestamp_period_ns{1.0f};
    std::atomic<uint64_t> validation_errors{0};
    double last_yuv_pass_ms{0.0};
    double last_upscale_pass_ms{0.0};
    ShaderMode shader_mode{ShaderMode::Off};


    VkInstance instance{VK_NULL_HANDLE};
    VkDebugUtilsMessengerEXT debug_messenger{VK_NULL_HANDLE};
    VkSurfaceKHR surface{VK_NULL_HANDLE};
    VkPhysicalDevice physical_device{VK_NULL_HANDLE};
    VkDevice device{VK_NULL_HANDLE};
    uint32_t queue_family{UINT32_MAX};
    VkQueue queue{VK_NULL_HANDLE};

    VkSwapchainKHR swapchain{VK_NULL_HANDLE};
    VkFormat swapchain_format{VK_FORMAT_B8G8R8A8_UNORM};
    VkExtent2D swapchain_extent{0, 0};
    std::vector<VkImage> swapchain_images{};
    std::vector<VkImageView> swapchain_views{};
    std::vector<VkSemaphore> swapchain_render_finished{};

    VkCommandPool cmd_pool{VK_NULL_HANDLE};
    VkQueryPool timestamp_pool{VK_NULL_HANDLE};
    bool timestamps_supported{false};

    std::array<FrameSync, kFramesInFlight> frames{};
    uint32_t frame_index{0};

    VkSampler linear_sampler{VK_NULL_HANDLE};

    // Compute pipeline (yuv_to_rgb.comp)
    VkDescriptorSetLayout compute_set_layout{VK_NULL_HANDLE};
    VkPipelineLayout compute_pipe_layout{VK_NULL_HANDLE};
    VkPipeline compute_pipeline{VK_NULL_HANDLE};

    // Upscale/sharpening compute pipeline (anime_upscale.comp)
    VkDescriptorSetLayout upscale_set_layout{VK_NULL_HANDLE};
    VkPipelineLayout upscale_pipe_layout{VK_NULL_HANDLE};
    VkPipeline upscale_pipeline{VK_NULL_HANDLE};

    VkDescriptorPool descriptor_pool{VK_NULL_HANDLE};
    std::array<VkDescriptorSet, kFramesInFlight> compute_sets{};
    std::array<VkDescriptorSet, kFramesInFlight> upscale_sets{};
    std::array<VkDescriptorSet, kFramesInFlight> present_sets{};

    // Graphics present pipeline (present.vert / present.frag, Vulkan 1.3 dynamic rendering)
    VkDescriptorSetLayout present_set_layout{VK_NULL_HANDLE};
    VkPipelineLayout present_pipe_layout{VK_NULL_HANDLE};
    VkPipeline present_pipeline{VK_NULL_HANDLE};

    // GPU subtitle alpha-compositing pipeline (present.vert / subtitle_blend.frag)
    VkDescriptorSetLayout subtitle_set_layout{VK_NULL_HANDLE};
    VkPipelineLayout subtitle_pipe_layout{VK_NULL_HANDLE};
    VkPipeline subtitle_pipeline{VK_NULL_HANDLE};
    std::array<VkDescriptorSet, kFramesInFlight> subtitle_sets{};
    AllocatedImage subtitle_image{};
    uint64_t uploaded_sub_generation{0};
    bool has_subtitle_content{false};

    // Video plane textures (CPU upload path) + double-buffered RGBA16F compute targets (curr/prev)
    std::array<AllocatedImage, 3> plane_images{};
    AllocatedImage dummy_plane{}; // 1x1 fallback bound to unused plane 2 in NV12/P010 mode
    std::array<AllocatedImage, 2> rgba_outputs{};
    std::array<AllocatedImage, 2> upscaled_outputs{};
    uint32_t curr_rgba_idx{0};
    bool has_prev_frame{false};
    bool has_upscaled_curr{false};
    bool has_upscaled_prev{false};
    float sample_aspect{1.0f};
    VideoView view{};
    decode::PixelFormat active_upload_fmt{decode::PixelFormat::YUV420P8};
    uint32_t video_width{0};
    uint32_t video_height{0};
    bool has_frame{false};

#if defined(_WIN32)
    std::array<ImportedD3D11Slot, decode::HwContext::kSharedSurfaceCount> d3d11_slots{};
#endif

    [[nodiscard]] core::Result<VkShaderModule> create_shader_module(const uint32_t* words,
                                                                    size_t word_count) const {
        VkShaderModuleCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        info.codeSize = word_count * sizeof(uint32_t);
        info.pCode = words;
        VkShaderModule mod = VK_NULL_HANDLE;
        const VkResult res = vkCreateShaderModule(device, &info, nullptr, &mod);
        if (res != VK_SUCCESS) {
            return vk_error(res, "vkCreateShaderModule failed");
        }
        return mod;
    }

    [[nodiscard]] core::Result<void> create_image_2d(AllocatedImage& out,
                                                     uint32_t w,
                                                     uint32_t h,
                                                     VkFormat fmt,
                                                     VkImageUsageFlags usage) const {
        out.destroy(device);

        VkImageCreateInfo img_info{};
        img_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        img_info.imageType = VK_IMAGE_TYPE_2D;
        img_info.format = fmt;
        img_info.extent = {w, h, 1};
        img_info.mipLevels = 1;
        img_info.arrayLayers = 1;
        img_info.samples = VK_SAMPLE_COUNT_1_BIT;
        img_info.tiling = VK_IMAGE_TILING_OPTIMAL;
        img_info.usage = usage;
        img_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        img_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

        VkResult res = vkCreateImage(device, &img_info, nullptr, &out.image);
        if (res != VK_SUCCESS) {
            return vk_error(res, "vkCreateImage failed");
        }

        VkMemoryRequirements mem_req{};
        vkGetImageMemoryRequirements(device, out.image, &mem_req);
        const uint32_t mem_idx =
            find_memory_type(physical_device, mem_req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (mem_idx == UINT32_MAX) {
            out.destroy(device);
            return core::Error{core::ErrorCode::OutOfMemory, "no device-local Vulkan memory type"};
        }

        VkMemoryAllocateInfo alloc_info{};
        alloc_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc_info.allocationSize = mem_req.size;
        alloc_info.memoryTypeIndex = mem_idx;
        res = vkAllocateMemory(device, &alloc_info, nullptr, &out.memory);
        if (res != VK_SUCCESS) {
            out.destroy(device);
            return vk_error(res, "vkAllocateMemory(image) failed");
        }

        res = vkBindImageMemory(device, out.image, out.memory, 0);
        if (res != VK_SUCCESS) {
            out.destroy(device);
            return vk_error(res, "vkBindImageMemory failed");
        }

        VkImageViewCreateInfo view_info{};
        view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view_info.image = out.image;
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = fmt;
        view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        view_info.subresourceRange.baseMipLevel = 0;
        view_info.subresourceRange.levelCount = 1;
        view_info.subresourceRange.baseArrayLayer = 0;
        view_info.subresourceRange.layerCount = 1;
        res = vkCreateImageView(device, &view_info, nullptr, &out.view);
        if (res != VK_SUCCESS) {
            out.destroy(device);
            return vk_error(res, "vkCreateImageView failed");
        }

        out.format = fmt;
        out.width = w;
        out.height = h;
        out.layout = VK_IMAGE_LAYOUT_UNDEFINED;
        return core::Result<void>::ok();
    }

    [[nodiscard]] core::Result<void> ensure_staging_buffer(
        StagingBuffer& buf,
        VkDeviceSize min_size,
        VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VkMemoryPropertyFlags preferred = 0) const {
        if (buf.size >= min_size && buf.mapped != nullptr) {
            return core::Result<void>::ok();
        }
        buf.destroy(device);

        VkBufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = min_size;
        info.usage = usage;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VkResult res = vkCreateBuffer(device, &info, nullptr, &buf.buffer);
        if (res != VK_SUCCESS) {
            return vk_error(res, "vkCreateBuffer(staging) failed");
        }

        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, buf.buffer, &req);
        constexpr VkMemoryPropertyFlags kRequired =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        uint32_t mem_idx =
            find_memory_type(physical_device, req.memoryTypeBits, kRequired | preferred);
        if (mem_idx == UINT32_MAX) {
            mem_idx = find_memory_type(physical_device, req.memoryTypeBits, kRequired);
        }
        if (mem_idx == UINT32_MAX) {
            buf.destroy(device);
            return core::Error{core::ErrorCode::OutOfMemory, "no host-visible staging memory"};
        }

        VkMemoryAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = mem_idx;
        res = vkAllocateMemory(device, &alloc, nullptr, &buf.memory);
        if (res != VK_SUCCESS) {
            buf.destroy(device);
            return vk_error(res, "vkAllocateMemory(staging) failed");
        }

        res = vkBindBufferMemory(device, buf.buffer, buf.memory, 0);
        if (res != VK_SUCCESS) {
            buf.destroy(device);
            return vk_error(res, "vkBindBufferMemory failed");
        }

        res = vkMapMemory(device, buf.memory, 0, min_size, 0, &buf.mapped);
        if (res != VK_SUCCESS) {
            buf.destroy(device);
            return vk_error(res, "vkMapMemory(staging) failed");
        }

        buf.size = min_size;
        return core::Result<void>::ok();
    }

    [[nodiscard]] core::Result<void> ensure_video_targets(uint32_t w,
                                                          uint32_t h,
                                                          decode::PixelFormat fmt) {
        if (w == 0 || h == 0) {
            return core::Error{core::ErrorCode::InvalidArgument, "zero video dimensions"};
        }

        if (rgba_outputs[0].width != w || rgba_outputs[0].height != h) {
            vkDeviceWaitIdle(device);
            // Neither new target holds a picture yet, so there is nothing to show or blend with.
            has_frame = false;
            has_prev_frame = false;
            has_upscaled_curr = false;
            has_upscaled_prev = false;
            curr_rgba_idx = 0;
            for (auto& target : rgba_outputs) {
                auto res = create_image_2d(
                    target,
                    w,
                    h,
                    VK_FORMAT_R16G16B16A16_SFLOAT,
                    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
                if (res.is_err()) {
                    return res.error();
                }
            }
            video_width = w;
            video_height = h;
        }

        if (fmt == decode::PixelFormat::D3D11Shared) {
            return core::Result<void>::ok();
        }

        if (active_upload_fmt == fmt && plane_images[0].width == w && plane_images[0].height == h) {
            return core::Result<void>::ok();
        }

        vkDeviceWaitIdle(device);
        for (auto& plane : plane_images) {
            plane.destroy(device);
        }
        const uint32_t cw = (w + 1u) / 2u;
        const uint32_t ch = (h + 1u) / 2u;
        const VkImageUsageFlags plane_usage =
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        const bool is_16bit =
            fmt == decode::PixelFormat::P010 || fmt == decode::PixelFormat::YUV420P10;
        const bool interleaved_uv =
            fmt == decode::PixelFormat::NV12 || fmt == decode::PixelFormat::P010;
        const VkFormat single = is_16bit ? VK_FORMAT_R16_UNORM : VK_FORMAT_R8_UNORM;
        const VkFormat pair = is_16bit ? VK_FORMAT_R16G16_UNORM : VK_FORMAT_R8G8_UNORM;

        auto r1 = create_image_2d(plane_images[1], cw, ch, interleaved_uv ? pair : single, plane_usage);
        if (r1.is_err()) return r1.error();
        if (!interleaved_uv) {
            auto r2 = create_image_2d(plane_images[2], cw, ch, single, plane_usage);
            if (r2.is_err()) return r2.error();
        }
        // Luma goes last: its size is what marks the whole set as usable above.
        auto r0 = create_image_2d(plane_images[0], w, h, single, plane_usage);
        if (r0.is_err()) return r0.error();
        active_upload_fmt = fmt;
        return core::Result<void>::ok();
    }

#if defined(_WIN32)
    [[nodiscard]] bool ensure_d3d11_import(const decode::VideoFrame& frame,
                                           VkImageView& out_y_view,
                                           VkImageView& out_uv_view,
                                           VkImage& out_image) noexcept {
        if (!d3d11_interop_supported || frame.shared_nt_handle == nullptr ||
            frame.shared_slot_index >= d3d11_slots.size()) {
            return false;
        }

        ImportedD3D11Slot& slot = d3d11_slots[frame.shared_slot_index];
        if (slot.image.image != VK_NULL_HANDLE && slot.generation == frame.shared_generation &&
            slot.handle == frame.shared_nt_handle) {
            out_y_view = slot.image.view;
            out_uv_view = slot.image.secondary_view;
            out_image = slot.image.image;
            return true;
        }

        vkDeviceWaitIdle(device);
        slot.destroy(device);

        const bool is_p010 = (frame.hw_surface_format == decode::PixelFormat::P010);
        const VkFormat multi_fmt =
            is_p010 ? VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16
                    : VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
        const VkFormat y_fmt = is_p010 ? VK_FORMAT_R16_UNORM : VK_FORMAT_R8_UNORM;
        const VkFormat uv_fmt = is_p010 ? VK_FORMAT_R16G16_UNORM : VK_FORMAT_R8G8_UNORM;

        VkExternalMemoryImageCreateInfo ext_img{};
        ext_img.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
        ext_img.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;

        VkImageCreateInfo img_info{};
        img_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        img_info.pNext = &ext_img;
        img_info.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
        img_info.imageType = VK_IMAGE_TYPE_2D;
        img_info.format = multi_fmt;
        img_info.extent = {static_cast<uint32_t>(frame.width), static_cast<uint32_t>(frame.height), 1};
        img_info.mipLevels = 1;
        img_info.arrayLayers = 1;
        img_info.samples = VK_SAMPLE_COUNT_1_BIT;
        img_info.tiling = VK_IMAGE_TILING_OPTIMAL;
        img_info.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        img_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        img_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

        if (vkCreateImage(device, &img_info, nullptr, &slot.image.image) != VK_SUCCESS) {
            slot.destroy(device);
            return false;
        }

        VkMemoryRequirements mem_req{};
        vkGetImageMemoryRequirements(device, slot.image.image, &mem_req);

        VkMemoryWin32HandlePropertiesKHR handle_props{};
        handle_props.sType = VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR;
        if (vkGetMemoryWin32HandlePropertiesKHR == nullptr ||
            vkGetMemoryWin32HandlePropertiesKHR(
                device,
                VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
                static_cast<HANDLE>(frame.shared_nt_handle),
                &handle_props) != VK_SUCCESS) {
            slot.destroy(device);
            return false;
        }

        const uint32_t mem_idx = find_memory_type(
            physical_device, mem_req.memoryTypeBits & handle_props.memoryTypeBits, 0);
        if (mem_idx == UINT32_MAX) {
            slot.destroy(device);
            return false;
        }

        VkMemoryDedicatedAllocateInfo dedicated{};
        dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
        dedicated.image = slot.image.image;

        VkImportMemoryWin32HandleInfoKHR import_info{};
        import_info.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR;
        import_info.pNext = &dedicated;
        import_info.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
        import_info.handle = static_cast<HANDLE>(frame.shared_nt_handle);

        VkMemoryAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc.pNext = &import_info;
        alloc.allocationSize = mem_req.size;
        alloc.memoryTypeIndex = mem_idx;

        if (vkAllocateMemory(device, &alloc, nullptr, &slot.image.memory) != VK_SUCCESS ||
            vkBindImageMemory(device, slot.image.image, slot.image.memory, 0) != VK_SUCCESS) {
            slot.destroy(device);
            return false;
        }

        VkImageViewCreateInfo y_view_info{};
        y_view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        y_view_info.image = slot.image.image;
        y_view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        y_view_info.format = y_fmt;
        y_view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_PLANE_0_BIT;
        y_view_info.subresourceRange.levelCount = 1;
        y_view_info.subresourceRange.layerCount = 1;

        VkImageViewCreateInfo uv_view_info = y_view_info;
        uv_view_info.format = uv_fmt;
        uv_view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_PLANE_1_BIT;

        if (vkCreateImageView(device, &y_view_info, nullptr, &slot.image.view) != VK_SUCCESS ||
            vkCreateImageView(device, &uv_view_info, nullptr, &slot.image.secondary_view) !=
                VK_SUCCESS) {
            slot.destroy(device);
            return false;
        }

        slot.image.format = multi_fmt;
        slot.image.width = static_cast<uint32_t>(frame.width);
        slot.image.height = static_cast<uint32_t>(frame.height);
        slot.image.layout = VK_IMAGE_LAYOUT_UNDEFINED;
        slot.generation = frame.shared_generation;
        slot.handle = frame.shared_nt_handle;

        out_y_view = slot.image.view;
        out_uv_view = slot.image.secondary_view;
        out_image = slot.image.image;
        return true;
    }
#endif

    void destroy_swapchain() noexcept {
        for (VkSemaphore s : swapchain_render_finished) {
            if (s != VK_NULL_HANDLE) {
                vkDestroySemaphore(device, s, nullptr);
            }
        }
        swapchain_render_finished.clear();
        for (VkImageView v : swapchain_views) {
            if (v != VK_NULL_HANDLE) {
                vkDestroyImageView(device, v, nullptr);
            }
        }
        swapchain_views.clear();
        swapchain_images.clear();
        if (swapchain != VK_NULL_HANDLE) {
            vkDestroySwapchainKHR(device, swapchain, nullptr);
            swapchain = VK_NULL_HANDLE;
        }
    }

    [[nodiscard]] core::Result<void> create_swapchain() {
        if (headless || surface == VK_NULL_HANDLE || window == nullptr) {
            return core::Result<void>::ok();
        }

        int pixel_w = 0;
        int pixel_h = 0;
        SDL_GetWindowSizeInPixels(window, &pixel_w, &pixel_h);
        if (pixel_w <= 0 || pixel_h <= 0) {
            swapchain_extent = {0, 0};
            return core::Result<void>::ok();
        }

        VkSurfaceCapabilitiesKHR caps{};
        VkResult res = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_device, surface, &caps);
        if (res != VK_SUCCESS) {
            return vk_error(res, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR failed");
        }
        // Windows reports 0x0 for a minimized window, which is not a valid swapchain size.
        if (caps.currentExtent.width == 0 || caps.currentExtent.height == 0) {
            swapchain_extent = {0, 0};
            return core::Result<void>::ok();
        }

        vkDeviceWaitIdle(device);
        destroy_swapchain();

        uint32_t fmt_count = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device, surface, &fmt_count, nullptr);
        std::vector<VkSurfaceFormatKHR> formats(fmt_count);
        vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device, surface, &fmt_count, formats.data());

        VkSurfaceFormatKHR chosen = formats.empty()
                                        ? VkSurfaceFormatKHR{VK_FORMAT_B8G8R8A8_UNORM,
                                                             VK_COLOR_SPACE_SRGB_NONLINEAR_KHR}
                                        : formats[0];
        for (const auto& f : formats) {
            if (f.format == VK_FORMAT_B8G8R8A8_UNORM &&
                f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                chosen = f;
                break;
            }
        }

        VkExtent2D extent{};
        if (caps.currentExtent.width != UINT32_MAX) {
            extent = caps.currentExtent;
        } else {
            extent.width = std::clamp(
                static_cast<uint32_t>(pixel_w), caps.minImageExtent.width, caps.maxImageExtent.width);
            extent.height = std::clamp(
                static_cast<uint32_t>(pixel_h), caps.minImageExtent.height, caps.maxImageExtent.height);
        }

        uint32_t img_count = caps.minImageCount + 1;
        if (caps.maxImageCount > 0 && img_count > caps.maxImageCount) {
            img_count = caps.maxImageCount;
        }

        VkSwapchainCreateInfoKHR sc_info{};
        sc_info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        sc_info.surface = surface;
        sc_info.minImageCount = img_count;
        sc_info.imageFormat = chosen.format;
        sc_info.imageColorSpace = chosen.colorSpace;
        sc_info.imageExtent = extent;
        sc_info.imageArrayLayers = 1;
        swapchain_readable =
            (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
        sc_info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (swapchain_readable) {
            sc_info.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        }
        sc_info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        sc_info.preTransform = caps.currentTransform;
        sc_info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        sc_info.presentMode = VK_PRESENT_MODE_FIFO_KHR; // VSync-paced anti-tearing (PRD §4.2.3)
        sc_info.clipped = VK_TRUE;

        res = vkCreateSwapchainKHR(device, &sc_info, nullptr, &swapchain);
        if (res != VK_SUCCESS) {
            return vk_error(res, "vkCreateSwapchainKHR failed");
        }

        swapchain_format = chosen.format;
        swapchain_extent = extent;

        uint32_t actual_count = 0;
        vkGetSwapchainImagesKHR(device, swapchain, &actual_count, nullptr);
        swapchain_images.resize(actual_count);
        vkGetSwapchainImagesKHR(device, swapchain, &actual_count, swapchain_images.data());

        swapchain_views.resize(actual_count, VK_NULL_HANDLE);
        swapchain_render_finished.resize(actual_count, VK_NULL_HANDLE);
        for (uint32_t i = 0; i < actual_count; ++i) {
            VkImageViewCreateInfo v_info{};
            v_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            v_info.image = swapchain_images[i];
            v_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
            v_info.format = swapchain_format;
            v_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            v_info.subresourceRange.levelCount = 1;
            v_info.subresourceRange.layerCount = 1;
            res = vkCreateImageView(device, &v_info, nullptr, &swapchain_views[i]);
            if (res != VK_SUCCESS) {
                destroy_swapchain();
                return vk_error(res, "vkCreateImageView(swapchain) failed");
            }
            VkSemaphoreCreateInfo sem_ci{};
            sem_ci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
            res = vkCreateSemaphore(device, &sem_ci, nullptr, &swapchain_render_finished[i]);
            if (res != VK_SUCCESS) {
                destroy_swapchain();
                return vk_error(res, "vkCreateSemaphore(swapchain) failed");
            }
        }

        swapchain_dirty = false;
        return core::Result<void>::ok();
    }

    // The part of the window that pictures and subtitles may use.
    [[nodiscard]] VkRect2D video_area() const noexcept {
        VkRect2D area{{0, 0}, swapchain_extent};
        // Insets that leave next to nothing are ignored.
        if (view.inset_right + 64u <= area.extent.width) {
            area.extent.width -= view.inset_right;
        }
        const uint64_t vertical = uint64_t{view.inset_top} + view.inset_bottom;
        if (vertical + 64u <= area.extent.height) {
            area.offset.y = static_cast<int32_t>(view.inset_top);
            area.extent.height -= static_cast<uint32_t>(vertical);
        }
        return area;
    }

    // Where the whole picture lands, in whole pixels. Larger than the area when zoomed in.
    [[nodiscard]] VkRect2D video_rect() const noexcept {
        const VkRect2D area = video_area();
        if (video_width == 0 || video_height == 0 || area.extent.width == 0 ||
            area.extent.height == 0) {
            return area;
        }
        const double area_w = area.extent.width;
        const double area_h = area.extent.height;
        const double aspect = view.aspect > 0.0
                                  ? view.aspect
                                  : static_cast<double>(video_width) *
                                        static_cast<double>(sample_aspect) /
                                        static_cast<double>(video_height);
        const double height = std::min(area_h, area_w / aspect) * view.zoom;
        const auto whole = [](double length) {
            return static_cast<uint32_t>(std::clamp(length + 0.5, 1.0, 65536.0));
        };
        VkRect2D rect{};
        rect.extent = {whole(height * aspect), whole(height)};
        rect.offset.x =
            area.offset.x + (static_cast<int32_t>(area.extent.width) -
                             static_cast<int32_t>(rect.extent.width)) / 2;
        rect.offset.y =
            area.offset.y + (static_cast<int32_t>(area.extent.height) -
                             static_cast<int32_t>(rect.extent.height)) / 2;
        return rect;
    }

    // The visible part of the picture. Subtitles stay inside it, so zooming never cuts them off.
    [[nodiscard]] VkRect2D subtitle_rect() const noexcept {
        const VkRect2D area = video_area();
        const VkRect2D picture = video_rect();
        const auto overlap = [](int32_t a, uint32_t a_size, int32_t b, uint32_t b_size) {
            const int32_t start = std::max(a, b);
            const int32_t end =
                std::min(a + static_cast<int32_t>(a_size), b + static_cast<int32_t>(b_size));
            return std::pair{start, static_cast<uint32_t>(std::max(end - start, 0))};
        };
        const auto [x, width] =
            overlap(area.offset.x, area.extent.width, picture.offset.x, picture.extent.width);
        const auto [y, height] =
            overlap(area.offset.y, area.extent.height, picture.offset.y, picture.extent.height);
        return {{x, y}, {width, height}};
    }

    static void cmd_copy_to_buffer(VkCommandBuffer cmd,
                                   VkImage image,
                                   VkExtent2D extent,
                                   VkBuffer buffer) noexcept {
        VkBufferImageCopy region{};
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.layerCount = 1;
        region.imageExtent = {extent.width, extent.height, 1};
        vkCmdCopyImageToBuffer(
            cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);

        VkMemoryBarrier2 barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        VkDependencyInfo dep{};
        dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        dep.memoryBarrierCount = 1;
        dep.pMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(cmd, &dep);
    }

    [[nodiscard]] core::Result<void> ensure_readback_buffer(StagingBuffer& buf,
                                                            VkDeviceSize size) const {
        return ensure_staging_buffer(
            buf, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    }

    // Ends and submits `fs.cmd`. The fence is reset only here, so every earlier error return
    // leaves it signaled and the slot can be waited on again.
    [[nodiscard]] core::Result<void> submit(FrameSync& fs, VkSubmitInfo info) noexcept {
        VkResult res = vkEndCommandBuffer(fs.cmd);
        if (res == VK_SUCCESS) {
            info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            info.commandBufferCount = 1;
            info.pCommandBuffers = &fs.cmd;
            vkResetFences(device, 1, &fs.in_flight);
            res = vkQueueSubmit(queue, 1, &info, fs.in_flight);
        }
        if (res == VK_SUCCESS) {
            return core::Result<void>::ok();
        }

        // Nothing will signal the fence or consume the acquire semaphore any more.
        vkDeviceWaitIdle(device);
        vkDestroyFence(device, fs.in_flight, nullptr);
        vkDestroySemaphore(device, fs.image_available, nullptr);
        fs.in_flight = VK_NULL_HANDLE;
        fs.image_available = VK_NULL_HANDLE;
        VkFenceCreateInfo fence_info{};
        fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        VkSemaphoreCreateInfo sem_info{};
        sem_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        if (vkCreateFence(device, &fence_info, nullptr, &fs.in_flight) != VK_SUCCESS ||
            vkCreateSemaphore(device, &sem_info, nullptr, &fs.image_available) != VK_SUCCESS) {
            initialized = false; // Out of memory or device lost: refuse further frames.
        }
        swapchain_dirty = true;
        return vk_error(res, "vkQueueSubmit failed");
    }

    [[nodiscard]] core::Result<void> create_pipelines() {
        // 1. Sampler
        VkSamplerCreateInfo samp{};
        samp.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        samp.magFilter = VK_FILTER_LINEAR;
        samp.minFilter = VK_FILTER_LINEAR;
        samp.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samp.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samp.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        VkResult res = vkCreateSampler(device, &samp, nullptr, &linear_sampler);
        if (res != VK_SUCCESS) {
            return vk_error(res, "vkCreateSampler failed");
        }

        // 2. Compute descriptor set layout (3 sampled YUV planes + 1 RGBA16F storage image)
        std::array<VkDescriptorSetLayoutBinding, 4> comp_bindings{};
        for (uint32_t i = 0; i < 3; ++i) {
            comp_bindings[i].binding = i;
            comp_bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            comp_bindings[i].descriptorCount = 1;
            comp_bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        comp_bindings[3].binding = 3;
        comp_bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        comp_bindings[3].descriptorCount = 1;
        comp_bindings[3].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

        VkDescriptorSetLayoutCreateInfo comp_set_info{};
        comp_set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        comp_set_info.bindingCount = static_cast<uint32_t>(comp_bindings.size());
        comp_set_info.pBindings = comp_bindings.data();
        res = vkCreateDescriptorSetLayout(device, &comp_set_info, nullptr, &compute_set_layout);
        if (res != VK_SUCCESS) {
            return vk_error(res, "vkCreateDescriptorSetLayout(compute) failed");
        }

        VkPushConstantRange comp_pc{};
        comp_pc.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        comp_pc.size = sizeof(YuvPushConstants);

        VkPipelineLayoutCreateInfo comp_pl_info{};
        comp_pl_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        comp_pl_info.setLayoutCount = 1;
        comp_pl_info.pSetLayouts = &compute_set_layout;
        comp_pl_info.pushConstantRangeCount = 1;
        comp_pl_info.pPushConstantRanges = &comp_pc;
        res = vkCreatePipelineLayout(device, &comp_pl_info, nullptr, &compute_pipe_layout);
        if (res != VK_SUCCESS) {
            return vk_error(res, "vkCreatePipelineLayout(compute) failed");
        }

        auto comp_mod_res =
            create_shader_module(shaders::yuv_to_rgb_comp_spv.data(), shaders::yuv_to_rgb_comp_spv.size());
        if (comp_mod_res.is_err()) {
            return comp_mod_res.error();
        }
        VkShaderModule comp_mod = comp_mod_res.value();

        VkComputePipelineCreateInfo comp_ci{};
        comp_ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        comp_ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        comp_ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        comp_ci.stage.module = comp_mod;
        comp_ci.stage.pName = "main";
        comp_ci.layout = compute_pipe_layout;
        res = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &comp_ci, nullptr, &compute_pipeline);
        vkDestroyShaderModule(device, comp_mod, nullptr);
        if (res != VK_SUCCESS) {
            return vk_error(res, "vkCreateComputePipelines failed");
        }

        // 2b. Anime Upscale / CAS compute pipeline (anime_upscale.comp)
        std::array<VkDescriptorSetLayoutBinding, 2> up_bindings{};
        up_bindings[0].binding = 0;
        up_bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        up_bindings[0].descriptorCount = 1;
        up_bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        up_bindings[1].binding = 1;
        up_bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        up_bindings[1].descriptorCount = 1;
        up_bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

        VkDescriptorSetLayoutCreateInfo up_set_info{};
        up_set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        up_set_info.bindingCount = static_cast<uint32_t>(up_bindings.size());
        up_set_info.pBindings = up_bindings.data();
        res = vkCreateDescriptorSetLayout(device, &up_set_info, nullptr, &upscale_set_layout);
        if (res != VK_SUCCESS) {
            return vk_error(res, "vkCreateDescriptorSetLayout(upscale) failed");
        }

        VkPushConstantRange up_pc{};
        up_pc.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        up_pc.size = sizeof(UpscalePushConstants);

        VkPipelineLayoutCreateInfo up_pl_info{};
        up_pl_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        up_pl_info.setLayoutCount = 1;
        up_pl_info.pSetLayouts = &upscale_set_layout;
        up_pl_info.pushConstantRangeCount = 1;
        up_pl_info.pPushConstantRanges = &up_pc;
        res = vkCreatePipelineLayout(device, &up_pl_info, nullptr, &upscale_pipe_layout);
        if (res != VK_SUCCESS) {
            return vk_error(res, "vkCreatePipelineLayout(upscale) failed");
        }

        auto up_mod_res = create_shader_module(shaders::anime_upscale_comp_spv.data(),
                                               shaders::anime_upscale_comp_spv.size());
        if (up_mod_res.is_err()) {
            return up_mod_res.error();
        }
        VkShaderModule up_mod = up_mod_res.value();

        VkComputePipelineCreateInfo up_ci{};
        up_ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        up_ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        up_ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        up_ci.stage.module = up_mod;
        up_ci.stage.pName = "main";
        up_ci.layout = upscale_pipe_layout;
        res = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &up_ci, nullptr, &upscale_pipeline);
        vkDestroyShaderModule(device, up_mod, nullptr);
        if (res != VK_SUCCESS) {
            return vk_error(res, "vkCreateComputePipelines(upscale) failed");
        }

        // 3. Graphics present & GPU subtitle blend pipelines (only needed with a swapchain)
        if (!headless) {
            std::array<VkDescriptorSetLayoutBinding, 2> pres_bindings{};
            pres_bindings[0].binding = 0;
            pres_bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            pres_bindings[0].descriptorCount = 1;
            pres_bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
            pres_bindings[1].binding = 1;
            pres_bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            pres_bindings[1].descriptorCount = 1;
            pres_bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

            VkDescriptorSetLayoutCreateInfo pres_set_info{};
            pres_set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            pres_set_info.bindingCount = static_cast<uint32_t>(pres_bindings.size());
            pres_set_info.pBindings = pres_bindings.data();
            res = vkCreateDescriptorSetLayout(device, &pres_set_info, nullptr, &present_set_layout);
            if (res != VK_SUCCESS) {
                return vk_error(res, "vkCreateDescriptorSetLayout(present) failed");
            }

            VkPushConstantRange pres_pc{};
            pres_pc.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
            pres_pc.size = sizeof(PresentPushConstants);

            VkPipelineLayoutCreateInfo pres_pl_info{};
            pres_pl_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            pres_pl_info.setLayoutCount = 1;
            pres_pl_info.pSetLayouts = &present_set_layout;
            pres_pl_info.pushConstantRangeCount = 1;
            pres_pl_info.pPushConstantRanges = &pres_pc;
            res = vkCreatePipelineLayout(device, &pres_pl_info, nullptr, &present_pipe_layout);
            if (res != VK_SUCCESS) {
                return vk_error(res, "vkCreatePipelineLayout(present) failed");
            }

            auto vert_res =
                create_shader_module(shaders::present_vert_spv.data(), shaders::present_vert_spv.size());
            if (vert_res.is_err()) return vert_res.error();
            auto frag_res =
                create_shader_module(shaders::present_frag_spv.data(), shaders::present_frag_spv.size());
            if (frag_res.is_err()) {
                vkDestroyShaderModule(device, vert_res.value(), nullptr);
                return frag_res.error();
            }

            VkShaderModule vert_mod = vert_res.value();
            VkShaderModule frag_mod = frag_res.value();

            std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
            stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[0].module = vert_mod;
            stages[0].pName = "main";
            stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = frag_mod;
            stages[1].pName = "main";

            VkPipelineVertexInputStateCreateInfo vi{};
            vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

            VkPipelineInputAssemblyStateCreateInfo ia{};
            ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

            VkPipelineViewportStateCreateInfo vp{};
            vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
            vp.viewportCount = 1;
            vp.scissorCount = 1;

            VkPipelineRasterizationStateCreateInfo rs{};
            rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
            rs.polygonMode = VK_POLYGON_MODE_FILL;
            rs.cullMode = VK_CULL_MODE_NONE;
            rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
            rs.lineWidth = 1.0f;

            VkPipelineMultisampleStateCreateInfo ms{};
            ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

            VkPipelineColorBlendAttachmentState cb_att{};
            cb_att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

            VkPipelineColorBlendStateCreateInfo cb{};
            cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
            cb.attachmentCount = 1;
            cb.pAttachments = &cb_att;

            std::array<VkDynamicState, 2> dyn_states = {
                VK_DYNAMIC_STATE_VIEWPORT,
                VK_DYNAMIC_STATE_SCISSOR,
            };
            VkPipelineDynamicStateCreateInfo dyn{};
            dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
            dyn.dynamicStateCount = static_cast<uint32_t>(dyn_states.size());
            dyn.pDynamicStates = dyn_states.data();

            VkPipelineRenderingCreateInfo dyn_render{};
            dyn_render.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
            dyn_render.colorAttachmentCount = 1;
            dyn_render.pColorAttachmentFormats = &swapchain_format;

            VkGraphicsPipelineCreateInfo gfx{};
            gfx.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
            gfx.pNext = &dyn_render;
            gfx.stageCount = static_cast<uint32_t>(stages.size());
            gfx.pStages = stages.data();
            gfx.pVertexInputState = &vi;
            gfx.pInputAssemblyState = &ia;
            gfx.pViewportState = &vp;
            gfx.pRasterizationState = &rs;
            gfx.pMultisampleState = &ms;
            gfx.pColorBlendState = &cb;
            gfx.pDynamicState = &dyn;
            gfx.layout = present_pipe_layout;

            res = vkCreateGraphicsPipelines(
                device, VK_NULL_HANDLE, 1, &gfx, nullptr, &present_pipeline);
            vkDestroyShaderModule(device, frag_mod, nullptr);
            if (res != VK_SUCCESS) {
                vkDestroyShaderModule(device, vert_mod, nullptr);
                return vk_error(res, "vkCreateGraphicsPipelines(present) failed");
            }

            // Subtitle premultiplied-alpha blend pipeline
            VkDescriptorSetLayoutBinding sub_binding{};
            sub_binding.binding = 0;
            sub_binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            sub_binding.descriptorCount = 1;
            sub_binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

            VkDescriptorSetLayoutCreateInfo sub_set_info{};
            sub_set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            sub_set_info.bindingCount = 1;
            sub_set_info.pBindings = &sub_binding;
            res = vkCreateDescriptorSetLayout(device, &sub_set_info, nullptr, &subtitle_set_layout);
            if (res != VK_SUCCESS) {
                vkDestroyShaderModule(device, vert_mod, nullptr);
                return vk_error(res, "vkCreateDescriptorSetLayout(subtitle) failed");
            }

            VkPipelineLayoutCreateInfo sub_pl_info{};
            sub_pl_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            sub_pl_info.setLayoutCount = 1;
            sub_pl_info.pSetLayouts = &subtitle_set_layout;
            res = vkCreatePipelineLayout(device, &sub_pl_info, nullptr, &subtitle_pipe_layout);
            if (res != VK_SUCCESS) {
                vkDestroyShaderModule(device, vert_mod, nullptr);
                return vk_error(res, "vkCreatePipelineLayout(subtitle) failed");
            }

            auto sub_frag_res = create_shader_module(shaders::subtitle_blend_frag_spv.data(),
                                                     shaders::subtitle_blend_frag_spv.size());
            if (sub_frag_res.is_err()) {
                vkDestroyShaderModule(device, vert_mod, nullptr);
                return sub_frag_res.error();
            }
            VkShaderModule sub_frag_mod = sub_frag_res.value();
            stages[1].module = sub_frag_mod;

            cb_att.blendEnable = VK_TRUE;
            cb_att.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            cb_att.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            cb_att.colorBlendOp = VK_BLEND_OP_ADD;
            cb_att.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            cb_att.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            cb_att.alphaBlendOp = VK_BLEND_OP_ADD;
            gfx.layout = subtitle_pipe_layout;

            res = vkCreateGraphicsPipelines(
                device, VK_NULL_HANDLE, 1, &gfx, nullptr, &subtitle_pipeline);
            vkDestroyShaderModule(device, sub_frag_mod, nullptr);
            vkDestroyShaderModule(device, vert_mod, nullptr);
            if (res != VK_SUCCESS) {
                return vk_error(res, "vkCreateGraphicsPipelines(subtitle) failed");
            }
        }

        // 4. Descriptor pool + per-frame descriptor sets
        std::array<VkDescriptorPoolSize, 2> pool_sizes{};
        pool_sizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        pool_sizes[0].descriptorCount = kFramesInFlight * 10;
        pool_sizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        pool_sizes[1].descriptorCount = kFramesInFlight * 2;

        VkDescriptorPoolCreateInfo dp_info{};
        dp_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        dp_info.maxSets = kFramesInFlight * 4;
        dp_info.poolSizeCount = static_cast<uint32_t>(pool_sizes.size());
        dp_info.pPoolSizes = pool_sizes.data();
        res = vkCreateDescriptorPool(device, &dp_info, nullptr, &descriptor_pool);
        if (res != VK_SUCCESS) {
            return vk_error(res, "vkCreateDescriptorPool failed");
        }

        std::array<VkDescriptorSetLayout, kFramesInFlight> comp_layouts{};
        comp_layouts.fill(compute_set_layout);
        VkDescriptorSetAllocateInfo alloc_comp{};
        alloc_comp.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        alloc_comp.descriptorPool = descriptor_pool;
        alloc_comp.descriptorSetCount = kFramesInFlight;
        alloc_comp.pSetLayouts = comp_layouts.data();
        res = vkAllocateDescriptorSets(device, &alloc_comp, compute_sets.data());
        if (res != VK_SUCCESS) {
            return vk_error(res, "vkAllocateDescriptorSets(compute) failed");
        }

        std::array<VkDescriptorSetLayout, kFramesInFlight> up_layouts{};
        up_layouts.fill(upscale_set_layout);
        VkDescriptorSetAllocateInfo alloc_up{};
        alloc_up.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        alloc_up.descriptorPool = descriptor_pool;
        alloc_up.descriptorSetCount = kFramesInFlight;
        alloc_up.pSetLayouts = up_layouts.data();
        res = vkAllocateDescriptorSets(device, &alloc_up, upscale_sets.data());
        if (res != VK_SUCCESS) {
            return vk_error(res, "vkAllocateDescriptorSets(upscale) failed");
        }

        if (!headless) {
            std::array<VkDescriptorSetLayout, kFramesInFlight> pres_layouts{};
            pres_layouts.fill(present_set_layout);
            VkDescriptorSetAllocateInfo alloc_pres{};
            alloc_pres.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            alloc_pres.descriptorPool = descriptor_pool;
            alloc_pres.descriptorSetCount = kFramesInFlight;
            alloc_pres.pSetLayouts = pres_layouts.data();
            res = vkAllocateDescriptorSets(device, &alloc_pres, present_sets.data());
            if (res != VK_SUCCESS) {
                return vk_error(res, "vkAllocateDescriptorSets(present) failed");
            }

            std::array<VkDescriptorSetLayout, kFramesInFlight> sub_layouts{};
            sub_layouts.fill(subtitle_set_layout);
            VkDescriptorSetAllocateInfo alloc_sub{};
            alloc_sub.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            alloc_sub.descriptorPool = descriptor_pool;
            alloc_sub.descriptorSetCount = kFramesInFlight;
            alloc_sub.pSetLayouts = sub_layouts.data();
            res = vkAllocateDescriptorSets(device, &alloc_sub, subtitle_sets.data());
            if (res != VK_SUCCESS) {
                return vk_error(res, "vkAllocateDescriptorSets(subtitle) failed");
            }
        }

        // 5. 1x1 dummy plane for unused 3rd binding in 2-plane NV12/P010 mode
        auto dummy_res = create_image_2d(
            dummy_plane, 1, 1, VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        if (dummy_res.is_err()) {
            return dummy_res.error();
        }

        return core::Result<void>::ok();
    }

    // Records plane upload (or zero-copy D3D11 bind) + yuv_to_rgb.comp compute pass.
    [[nodiscard]] core::Result<void> record_yuv_compute(VkCommandBuffer cmd,
                                                        FrameSync& fs,
                                                        uint32_t fi,
                                                        const decode::VideoFrame& frame) {
        const auto w = static_cast<uint32_t>(frame.width);
        const auto h = static_cast<uint32_t>(frame.height);
        auto target_res = ensure_video_targets(w, h, frame.format);
        if (target_res.is_err()) {
            return target_res.error();
        }

        if (dummy_plane.layout == VK_IMAGE_LAYOUT_UNDEFINED) {
            cmd_transition_image(cmd,
                                 dummy_plane.image,
                                 VK_IMAGE_LAYOUT_UNDEFINED,
                                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                 VK_PIPELINE_STAGE_2_NONE,
                                 VK_ACCESS_2_NONE,
                                 VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                 VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            dummy_plane.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        }

        VkImageView view0 = VK_NULL_HANDLE;
        VkImageView view1 = VK_NULL_HANDLE;
        VkImageView view2 = dummy_plane.view;
        uint32_t fmt_mode = 0;

        bool used_d3d11_import = false;
#if defined(_WIN32)
        if (frame.format == decode::PixelFormat::D3D11Shared) {
            VkImage d3d_img = VK_NULL_HANDLE;
            if (ensure_d3d11_import(frame, view0, view1, d3d_img)) {
                used_d3d11_import = true;
                fmt_mode = (frame.hw_surface_format == decode::PixelFormat::P010) ? 1u : 0u;
                ImportedD3D11Slot& slot = d3d11_slots[frame.shared_slot_index];
                cmd_transition_image(cmd,
                                     d3d_img,
                                     slot.image.layout,
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                     VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
                                     VK_ACCESS_2_NONE,
                                     VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                     VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
                slot.image.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            } else {
                // The frame has no CPU copy. Callers watch d3d11_interop_supported() and switch
                // the decoder to CPU-backed frames.
                d3d11_interop_supported = false;
                return core::Error{core::ErrorCode::Unsupported, "D3D11 texture import failed"};
            }
        }
#endif

        if (!used_d3d11_import) {
            const size_t total_bytes = frame.total_plane_bytes();
            if (total_bytes == 0) {
                return core::Error{core::ErrorCode::InvalidArgument, "empty CPU frame plane data"};
            }
            auto stg_res = ensure_staging_buffer(fs.staging, static_cast<VkDeviceSize>(total_bytes));
            if (stg_res.is_err()) {
                return stg_res.error();
            }

            std::memcpy(fs.staging.mapped, frame.data.data(), total_bytes);

            const uint32_t cw = (w + 1u) / 2u;
            const uint32_t ch = (h + 1u) / 2u;

            auto upload_plane = [&](AllocatedImage& img,
                                    VkDeviceSize buf_offset,
                                    uint32_t pw,
                                    uint32_t ph) {
                cmd_transition_image(cmd,
                                     img.image,
                                     img.layout,
                                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                     VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                     VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                                     VK_PIPELINE_STAGE_2_COPY_BIT,
                                     VK_ACCESS_2_TRANSFER_WRITE_BIT);

                VkBufferImageCopy region{};
                region.bufferOffset = buf_offset;
                region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                region.imageSubresource.layerCount = 1;
                region.imageExtent = {pw, ph, 1};
                vkCmdCopyBufferToImage(cmd,
                                       fs.staging.buffer,
                                       img.image,
                                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                       1,
                                       &region);

                cmd_transition_image(cmd,
                                     img.image,
                                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                     VK_PIPELINE_STAGE_2_COPY_BIT,
                                     VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                     VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                     VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
                img.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            };

            upload_plane(plane_images[0], 0, w, h);
            upload_plane(plane_images[1], static_cast<VkDeviceSize>(frame.u_offset), cw, ch);
            view0 = plane_images[0].view;
            view1 = plane_images[1].view;

            if (frame.format == decode::PixelFormat::NV12) {
                fmt_mode = 0u;
            } else if (frame.format == decode::PixelFormat::P010) {
                fmt_mode = 1u;
            } else if (frame.format == decode::PixelFormat::YUV420P10) {
                fmt_mode = 3u;
                upload_plane(plane_images[2], static_cast<VkDeviceSize>(frame.v_offset), cw, ch);
                view2 = plane_images[2].view;
            } else {
                fmt_mode = 2u;
                upload_plane(plane_images[2], static_cast<VkDeviceSize>(frame.v_offset), cw, ch);
                view2 = plane_images[2].view;
            }
        }

        // Flip double-buffered RGBA16F target so previous frame stays resident for interpolation.
        if (has_frame) {
            curr_rgba_idx = 1u - curr_rgba_idx;
            has_prev_frame = true;
        }
        AllocatedImage& dst_rgba = rgba_outputs[curr_rgba_idx];
        sample_aspect = frame.sample_aspect;

        // Update compute descriptors for this frame-in-flight slot.
        std::array<VkDescriptorImageInfo, 4> img_infos{};
        img_infos[0] = {linear_sampler, view0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        img_infos[1] = {linear_sampler, view1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        img_infos[2] = {linear_sampler, view2, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        img_infos[3] = {VK_NULL_HANDLE, dst_rgba.view, VK_IMAGE_LAYOUT_GENERAL};

        std::array<VkWriteDescriptorSet, 4> writes{};
        for (uint32_t i = 0; i < 4; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = compute_sets[fi];
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType =
                (i < 3) ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            writes[i].pImageInfo = &img_infos[i];
        }
        vkUpdateDescriptorSets(
            device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);

        cmd_transition_image(cmd,
                             dst_rgba.image,
                             dst_rgba.layout,
                             VK_IMAGE_LAYOUT_GENERAL,
                             VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                             VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                             VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                             VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

        if (timestamps_supported) {
            vkCmdResetQueryPool(cmd, timestamp_pool, fi * 4, 4);
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, timestamp_pool, fi * 4);
        }

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute_pipeline);
        vkCmdBindDescriptorSets(
            cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute_pipe_layout, 0, 1, &compute_sets[fi], 0, nullptr);

        YuvPushConstants pc{};
        pc.width = w;
        pc.height = h;
        pc.format_mode = fmt_mode;
        pc.color_space = static_cast<uint32_t>(frame.color_space);
        pc.color_transfer = static_cast<uint32_t>(frame.color_transfer);
        pc.color_range = static_cast<uint32_t>(frame.color_range);
        pc.hdr_peak_nits = 203.0f;

        vkCmdPushConstants(
            cmd, compute_pipe_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, (w + 15u) / 16u, (h + 15u) / 16u, 1u);

        if (timestamps_supported) {
            vkCmdWriteTimestamp2(
                cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, timestamp_pool, fi * 4 + 1);
            fs.query_count = 2;
        }

        cmd_transition_image(cmd,
                             dst_rgba.image,
                             VK_IMAGE_LAYOUT_GENERAL,
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                             VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                             VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                             VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                                 VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                             VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        dst_rgba.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        has_frame = true;
        return core::Result<void>::ok();
    }

    // Dispatches anime_upscale.comp (CAS or Anime4K-style restore/upscale) onto upscaled_outputs.
    [[nodiscard]] core::Result<void> record_upscale_compute(VkCommandBuffer cmd,
                                                            uint32_t fi,
                                                            uint32_t dst_w,
                                                            uint32_t dst_h,
                                                            ShaderMode mode) {
        if (mode == ShaderMode::Off || !has_frame || dst_w == 0 || dst_h == 0) {
            has_upscaled_curr = false;
            return core::Result<void>::ok();
        }

        if (upscaled_outputs[0].width != dst_w || upscaled_outputs[0].height != dst_h) {
            vkDeviceWaitIdle(device);
            has_upscaled_curr = false;
            has_upscaled_prev = false;
            for (auto& img : upscaled_outputs) {
                auto r = create_image_2d(img,
                                         dst_w,
                                         dst_h,
                                         VK_FORMAT_R16G16B16A16_SFLOAT,
                                         VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
                if (r.is_err()) {
                    return r.error();
                }
            }
        }

        const AllocatedImage& src_img = rgba_outputs[curr_rgba_idx];
        AllocatedImage& dst_img = upscaled_outputs[curr_rgba_idx];

        std::array<VkDescriptorImageInfo, 2> infos{};
        infos[0] = {linear_sampler, src_img.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        infos[1] = {VK_NULL_HANDLE, dst_img.view, VK_IMAGE_LAYOUT_GENERAL};

        std::array<VkWriteDescriptorSet, 2> writes{};
        writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[0].dstSet = upscale_sets[fi];
        writes[0].dstBinding = 0;
        writes[0].descriptorCount = 1;
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[0].pImageInfo = &infos[0];

        writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[1].dstSet = upscale_sets[fi];
        writes[1].dstBinding = 1;
        writes[1].descriptorCount = 1;
        writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        writes[1].pImageInfo = &infos[1];
        vkUpdateDescriptorSets(
            device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);

        cmd_transition_image(cmd,
                             dst_img.image,
                             dst_img.layout,
                             VK_IMAGE_LAYOUT_GENERAL,
                             VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                             VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                             VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                             VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

        if (timestamps_supported) {
            vkCmdWriteTimestamp2(
                cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, timestamp_pool, fi * 4 + 2);
        }

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, upscale_pipeline);
        vkCmdBindDescriptorSets(cmd,
                                VK_PIPELINE_BIND_POINT_COMPUTE,
                                upscale_pipe_layout,
                                0,
                                1,
                                &upscale_sets[fi],
                                0,
                                nullptr);

        UpscalePushConstants upc{};
        upc.src_width = video_width;
        upc.src_height = video_height;
        upc.dst_width = dst_w;
        upc.dst_height = dst_h;
        upc.mode = static_cast<uint32_t>(mode);
        upc.sharpness = 0.65f;

        vkCmdPushConstants(
            cmd, upscale_pipe_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(upc), &upc);
        vkCmdDispatch(cmd, (dst_w + 15u) / 16u, (dst_h + 15u) / 16u, 1u);

        if (timestamps_supported) {
            vkCmdWriteTimestamp2(
                cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, timestamp_pool, fi * 4 + 3);
            frames[fi].query_count = 4;
        }

        cmd_transition_image(cmd,
                             dst_img.image,
                             VK_IMAGE_LAYOUT_GENERAL,
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                             VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                             VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                             VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                             VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        dst_img.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        if (has_upscaled_curr) {
            has_upscaled_prev = true;
        }
        has_upscaled_curr = true;
        return core::Result<void>::ok();
    }

    // Uploads premultiplied RGBA8 subtitle overlay only when libass generation changed.
    [[nodiscard]] core::Result<void> record_subtitle_upload(VkCommandBuffer cmd,
                                                            FrameSync& fs,
                                                            const sub::SubtitleOverlay& overlay) {
        if (!overlay.has_content || overlay.width == 0 || overlay.height == 0 ||
            overlay.rgba.empty()) {
            has_subtitle_content = false;
            uploaded_sub_generation = overlay.generation;
            return core::Result<void>::ok();
        }

        if (overlay.generation == uploaded_sub_generation &&
            subtitle_image.width == overlay.width && subtitle_image.height == overlay.height &&
            subtitle_image.image != VK_NULL_HANDLE) {
            has_subtitle_content = true;
            return core::Result<void>::ok();
        }

        if (subtitle_image.width != overlay.width || subtitle_image.height != overlay.height ||
            subtitle_image.image == VK_NULL_HANDLE) {
            vkDeviceWaitIdle(device);
            auto img_res = create_image_2d(
                subtitle_image,
                overlay.width,
                overlay.height,
                VK_FORMAT_R8G8B8A8_UNORM,
                VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
            if (img_res.is_err()) {
                return img_res.error();
            }
        }

        const size_t total_bytes =
            static_cast<size_t>(overlay.width) * static_cast<size_t>(overlay.height) * 4U;
        auto stg_res = ensure_staging_buffer(fs.subtitle_staging, static_cast<VkDeviceSize>(total_bytes));
        if (stg_res.is_err()) {
            return stg_res.error();
        }
        std::memcpy(fs.subtitle_staging.mapped, overlay.rgba.data(), total_bytes);

        cmd_transition_image(cmd,
                             subtitle_image.image,
                             subtitle_image.layout,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                             VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                             VK_PIPELINE_STAGE_2_COPY_BIT,
                             VK_ACCESS_2_TRANSFER_WRITE_BIT);

        VkBufferImageCopy region{};
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.layerCount = 1;
        region.imageExtent = {overlay.width, overlay.height, 1};
        vkCmdCopyBufferToImage(cmd,
                               fs.subtitle_staging.buffer,
                               subtitle_image.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               1,
                               &region);

        cmd_transition_image(cmd,
                             subtitle_image.image,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                             VK_PIPELINE_STAGE_2_COPY_BIT,
                             VK_ACCESS_2_TRANSFER_WRITE_BIT,
                             VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                             VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        subtitle_image.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        uploaded_sub_generation = overlay.generation;
        has_subtitle_content = true;
        return core::Result<void>::ok();
    }
};

VulkanRenderer::VulkanRenderer() noexcept = default;

VulkanRenderer::~VulkanRenderer() noexcept {
    shutdown();
}

core::Result<void> VulkanRenderer::initialize(const VulkanInitConfig& config) {
    shutdown();

    if (volkInitialize() != VK_SUCCESS) {
        return core::Error{core::ErrorCode::Unsupported, "volkInitialize failed (no Vulkan loader)"};
    }

    auto impl = std::make_unique<Impl>();
    impl->window = config.window;
    impl->headless = (config.window == nullptr);

    // Instance extensions
    std::vector<const char*> inst_exts;
    if (!impl->headless) {
        uint32_t sdl_ext_count = 0;
        const char* const* sdl_exts = SDL_Vulkan_GetInstanceExtensions(&sdl_ext_count);
        if (sdl_exts == nullptr || sdl_ext_count == 0) {
            return core::Error{core::ErrorCode::InternalError,
                               "SDL_Vulkan_GetInstanceExtensions failed"};
        }
        inst_exts.assign(sdl_exts, sdl_exts + sdl_ext_count);
    }

    // Optional Vulkan Validation Layers on Debug builds
    std::vector<const char*> inst_layers;
    if (config.enable_validation) {
        uint32_t layer_count = 0;
        vkEnumerateInstanceLayerProperties(&layer_count, nullptr);
        std::vector<VkLayerProperties> layers(layer_count);
        vkEnumerateInstanceLayerProperties(&layer_count, layers.data());
        for (const auto& l : layers) {
            if (std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation") == 0) {
                inst_layers.push_back("VK_LAYER_KHRONOS_validation");
                inst_exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
                impl->validation_enabled = true;
                break;
            }
        }
        if (!impl->validation_enabled) {
            core::Logger::info("gpu.vk",
                               "VK_LAYER_KHRONOS_validation not installed; continuing without layers");
        }
    }

    VkApplicationInfo app_info{};
    app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName = "KoyukiPlay";
    app_info.applicationVersion = VK_MAKE_API_VERSION(0, 0, 2, 0);
    app_info.pEngineName = "KoyukiPlay";
    app_info.engineVersion = VK_MAKE_API_VERSION(0, 0, 2, 0);
    app_info.apiVersion = VK_API_VERSION_1_3;

    VkInstanceCreateInfo inst_ci{};
    inst_ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    inst_ci.pApplicationInfo = &app_info;
    inst_ci.enabledLayerCount = static_cast<uint32_t>(inst_layers.size());
    inst_ci.ppEnabledLayerNames = inst_layers.data();
    inst_ci.enabledExtensionCount = static_cast<uint32_t>(inst_exts.size());
    inst_ci.ppEnabledExtensionNames = inst_exts.data();

    VkResult res = vkCreateInstance(&inst_ci, nullptr, &impl->instance);
    if (res != VK_SUCCESS) {
        return vk_error(res, "vkCreateInstance(1.3) failed");
    }
    volkLoadInstance(impl->instance);

    if (impl->validation_enabled && vkCreateDebugUtilsMessengerEXT != nullptr) {
        VkDebugUtilsMessengerCreateInfoEXT dbg{};
        dbg.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        dbg.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        dbg.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        dbg.pfnUserCallback = &debug_messenger_callback;
        dbg.pUserData = &impl->validation_errors;
        (void)vkCreateDebugUtilsMessengerEXT(
            impl->instance, &dbg, nullptr, &impl->debug_messenger);
    }

    if (!impl->headless) {
        if (!SDL_Vulkan_CreateSurface(impl->window, impl->instance, nullptr, &impl->surface)) {
            impl_ = std::move(impl);
            shutdown();
            return core::Error{core::ErrorCode::InternalError, "SDL_Vulkan_CreateSurface failed"};
        }
    }

    // Select Vulkan 1.3 physical device (preferring matching D3D11 adapter LUID for zero-copy)
    uint32_t dev_count = 0;
    vkEnumeratePhysicalDevices(impl->instance, &dev_count, nullptr);
    if (dev_count == 0) {
        impl_ = std::move(impl);
        shutdown();
        return core::Error{core::ErrorCode::Unsupported, "no Vulkan physical devices found"};
    }
    std::vector<VkPhysicalDevice> phys_devs(dev_count);
    vkEnumeratePhysicalDevices(impl->instance, &dev_count, phys_devs.data());

    int best_score = -1;
    for (VkPhysicalDevice pd : phys_devs) {
        VkPhysicalDeviceIDProperties id_props{};
        id_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
        VkPhysicalDeviceProperties2 props2{};
        props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        props2.pNext = &id_props;
        vkGetPhysicalDeviceProperties2(pd, &props2);

        if (props2.properties.apiVersion < VK_API_VERSION_1_3) {
            continue;
        }

        uint32_t q_count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &q_count, nullptr);
        std::vector<VkQueueFamilyProperties> q_props(q_count);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &q_count, q_props.data());

        uint32_t chosen_qf = UINT32_MAX;
        for (uint32_t i = 0; i < q_count; ++i) {
            const VkQueueFlags need = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
            if ((q_props[i].queueFlags & need) != need) {
                continue;
            }
            if (!impl->headless) {
                VkBool32 present_ok = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(pd, i, impl->surface, &present_ok);
                if (!present_ok) {
                    continue;
                }
            }
            chosen_qf = i;
            break;
        }
        if (chosen_qf == UINT32_MAX) {
            continue;
        }

        int score = 10;
        if (props2.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            score += 50;
        } else if (props2.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) {
            score += 30;
        }
        if (config.preferred_luid.valid && id_props.deviceLUIDValid &&
            std::memcmp(id_props.deviceLUID, config.preferred_luid.bytes.data(), 8) == 0) {
            score += 1000;
        }

        if (score > best_score) {
            best_score = score;
            impl->physical_device = pd;
            impl->queue_family = chosen_qf;
            impl->adapter_name = props2.properties.deviceName;
            impl->timestamp_period_ns = props2.properties.limits.timestampPeriod;
            impl->timestamps_supported =
                (q_props[chosen_qf].timestampValidBits > 0 && impl->timestamp_period_ns > 0.0f);
        }
    }

    if (impl->physical_device == VK_NULL_HANDLE) {
        impl_ = std::move(impl);
        shutdown();
        return core::Error{core::ErrorCode::Unsupported, "no Vulkan 1.3 capable GPU found"};
    }

    // Check supported device extensions
    uint32_t ext_count = 0;
    vkEnumerateDeviceExtensionProperties(impl->physical_device, nullptr, &ext_count, nullptr);
    std::vector<VkExtensionProperties> dev_exts_avail(ext_count);
    vkEnumerateDeviceExtensionProperties(
        impl->physical_device, nullptr, &ext_count, dev_exts_avail.data());

    auto has_dev_ext = [&](const char* name) {
        for (const auto& e : dev_exts_avail) {
            if (std::strcmp(e.extensionName, name) == 0) {
                return true;
            }
        }
        return false;
    };

    std::vector<const char*> enabled_dev_exts;
    if (!impl->headless) {
        if (!has_dev_ext(VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
            impl_ = std::move(impl);
            shutdown();
            return core::Error{core::ErrorCode::Unsupported, "VK_KHR_swapchain not supported"};
        }
        enabled_dev_exts.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    }

#if defined(_WIN32)
    if (has_dev_ext(VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME)) {
        enabled_dev_exts.push_back(VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME);
        impl->d3d11_interop_supported = true;
    }
#endif

    const float q_prio = 1.0f;
    VkDeviceQueueCreateInfo q_ci{};
    q_ci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    q_ci.queueFamilyIndex = impl->queue_family;
    q_ci.queueCount = 1;
    q_ci.pQueuePriorities = &q_prio;

    VkPhysicalDeviceVulkan13Features vk13_feats{};
    vk13_feats.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    vk13_feats.dynamicRendering = VK_TRUE;
    vk13_feats.synchronization2 = VK_TRUE;

    VkDeviceCreateInfo dev_ci{};
    dev_ci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dev_ci.pNext = &vk13_feats;
    dev_ci.queueCreateInfoCount = 1;
    dev_ci.pQueueCreateInfos = &q_ci;
    dev_ci.enabledExtensionCount = static_cast<uint32_t>(enabled_dev_exts.size());
    dev_ci.ppEnabledExtensionNames = enabled_dev_exts.data();

    res = vkCreateDevice(impl->physical_device, &dev_ci, nullptr, &impl->device);
    if (res != VK_SUCCESS) {
        impl_ = std::move(impl);
        shutdown();
        return vk_error(res, "vkCreateDevice(1.3) failed");
    }
    volkLoadDevice(impl->device);
    vkGetDeviceQueue(impl->device, impl->queue_family, 0, &impl->queue);

    // Command pool + per-frame command buffers & sync objects
    VkCommandPoolCreateInfo cp_ci{};
    cp_ci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cp_ci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cp_ci.queueFamilyIndex = impl->queue_family;
    res = vkCreateCommandPool(impl->device, &cp_ci, nullptr, &impl->cmd_pool);
    if (res != VK_SUCCESS) {
        impl_ = std::move(impl);
        shutdown();
        return vk_error(res, "vkCreateCommandPool failed");
    }

    if (impl->timestamps_supported) {
        VkQueryPoolCreateInfo qp_ci{};
        qp_ci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        qp_ci.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qp_ci.queryCount = kFramesInFlight * 4;
        if (vkCreateQueryPool(impl->device, &qp_ci, nullptr, &impl->timestamp_pool) != VK_SUCCESS) {
            impl->timestamps_supported = false;
        }
    }

    for (auto& f : impl->frames) {
        VkCommandBufferAllocateInfo cb_ai{};
        cb_ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cb_ai.commandPool = impl->cmd_pool;
        cb_ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cb_ai.commandBufferCount = 1;
        res = vkAllocateCommandBuffers(impl->device, &cb_ai, &f.cmd);
        if (res != VK_SUCCESS) {
            impl_ = std::move(impl);
            shutdown();
            return vk_error(res, "vkAllocateCommandBuffers failed");
        }

        VkSemaphoreCreateInfo sem_ci{};
        sem_ci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VkFenceCreateInfo fence_ci{};
        fence_ci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fence_ci.flags = VK_FENCE_CREATE_SIGNALED_BIT;

        if (vkCreateSemaphore(impl->device, &sem_ci, nullptr, &f.image_available) != VK_SUCCESS ||
            vkCreateSemaphore(impl->device, &sem_ci, nullptr, &f.render_finished) != VK_SUCCESS ||
            vkCreateFence(impl->device, &fence_ci, nullptr, &f.in_flight) != VK_SUCCESS) {
            impl_ = std::move(impl);
            shutdown();
            return core::Error{core::ErrorCode::InternalError, "failed to create Vulkan sync objects"};
        }
    }

    impl_ = std::move(impl);

    if (!impl_->headless) {
        auto sc_res = impl_->create_swapchain();
        if (sc_res.is_err()) {
            shutdown();
            return sc_res.error();
        }
    }

    auto pipe_res = impl_->create_pipelines();
    if (pipe_res.is_err()) {
        shutdown();
        return pipe_res.error();
    }

    impl_->initialized = true;
    core::Logger::info("gpu.vk", impl_->adapter_name);
    return core::Result<void>::ok();
}

void VulkanRenderer::shutdown() noexcept {
    if (!impl_) {
        return;
    }

    shutdown_imgui();

    if (impl_->device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(impl_->device);

#if defined(_WIN32)
        for (auto& slot : impl_->d3d11_slots) {
            slot.destroy(impl_->device);
        }
#endif
        for (auto& p : impl_->plane_images) {
            p.destroy(impl_->device);
        }
        impl_->dummy_plane.destroy(impl_->device);
        for (auto& r : impl_->rgba_outputs) {
            r.destroy(impl_->device);
        }
        for (auto& u : impl_->upscaled_outputs) {
            u.destroy(impl_->device);
        }
        impl_->subtitle_image.destroy(impl_->device);

        for (auto& f : impl_->frames) {
            f.staging.destroy(impl_->device);
            f.subtitle_staging.destroy(impl_->device);
            if (f.in_flight != VK_NULL_HANDLE) vkDestroyFence(impl_->device, f.in_flight, nullptr);
            if (f.image_available != VK_NULL_HANDLE) {
                vkDestroySemaphore(impl_->device, f.image_available, nullptr);
            }
            if (f.render_finished != VK_NULL_HANDLE) {
                vkDestroySemaphore(impl_->device, f.render_finished, nullptr);
            }
        }

        if (impl_->timestamp_pool != VK_NULL_HANDLE) {
            vkDestroyQueryPool(impl_->device, impl_->timestamp_pool, nullptr);
        }
        if (impl_->descriptor_pool != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(impl_->device, impl_->descriptor_pool, nullptr);
        }
        if (impl_->subtitle_pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(impl_->device, impl_->subtitle_pipeline, nullptr);
        }
        if (impl_->subtitle_pipe_layout != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(impl_->device, impl_->subtitle_pipe_layout, nullptr);
        }
        if (impl_->subtitle_set_layout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(impl_->device, impl_->subtitle_set_layout, nullptr);
        }
        if (impl_->present_pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(impl_->device, impl_->present_pipeline, nullptr);
        }
        if (impl_->present_pipe_layout != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(impl_->device, impl_->present_pipe_layout, nullptr);
        }
        if (impl_->present_set_layout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(impl_->device, impl_->present_set_layout, nullptr);
        }
        if (impl_->upscale_pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(impl_->device, impl_->upscale_pipeline, nullptr);
        }
        if (impl_->upscale_pipe_layout != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(impl_->device, impl_->upscale_pipe_layout, nullptr);
        }
        if (impl_->upscale_set_layout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(impl_->device, impl_->upscale_set_layout, nullptr);
        }
        if (impl_->compute_pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(impl_->device, impl_->compute_pipeline, nullptr);
        }
        if (impl_->compute_pipe_layout != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(impl_->device, impl_->compute_pipe_layout, nullptr);
        }
        if (impl_->compute_set_layout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(impl_->device, impl_->compute_set_layout, nullptr);
        }
        if (impl_->linear_sampler != VK_NULL_HANDLE) {
            vkDestroySampler(impl_->device, impl_->linear_sampler, nullptr);
        }
        if (impl_->cmd_pool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(impl_->device, impl_->cmd_pool, nullptr);
        }

        impl_->destroy_swapchain();
        vkDestroyDevice(impl_->device, nullptr);
    }

    if (impl_->instance != VK_NULL_HANDLE) {
        if (impl_->surface != VK_NULL_HANDLE) {
            vkDestroySurfaceKHR(impl_->instance, impl_->surface, nullptr);
        }
        if (impl_->debug_messenger != VK_NULL_HANDLE &&
            vkDestroyDebugUtilsMessengerEXT != nullptr) {
            vkDestroyDebugUtilsMessengerEXT(impl_->instance, impl_->debug_messenger, nullptr);
        }
        vkDestroyInstance(impl_->instance, nullptr);
    }

    impl_.reset();
}

core::Result<void> VulkanRenderer::init_imgui(SDL_Window* window) {
#if defined(KOYUKI_ENABLE_IMGUI)
    if (!impl_ || !impl_->initialized || impl_->headless || window == nullptr) {
        return core::Error{core::ErrorCode::NotInitialized, "VulkanRenderer not ready for ImGui"};
    }
    if (impl_->imgui_initialized) {
        return core::Result<void>::ok();
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr; // Nothing in this UI is moved around by hand.

    if (!ImGui_ImplSDL3_InitForVulkan(window)) {
        ImGui::DestroyContext();
        return core::Error{core::ErrorCode::InternalError, "ImGui_ImplSDL3_InitForVulkan failed"};
    }

    ImGui_ImplVulkan_InitInfo init_info{};
    init_info.ApiVersion = VK_API_VERSION_1_3;
    init_info.Instance = impl_->instance;
    init_info.PhysicalDevice = impl_->physical_device;
    init_info.Device = impl_->device;
    init_info.QueueFamily = impl_->queue_family;
    init_info.Queue = impl_->queue;
    init_info.DescriptorPoolSize = 64; // One per font atlas page and picture shown in the UI
    init_info.MinImageCount = 2;
    init_info.ImageCount =
        std::max<uint32_t>(2u, static_cast<uint32_t>(impl_->swapchain_images.size()));
    init_info.UseDynamicRendering = true;
    init_info.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineRenderingCreateInfoKHR& target =
        init_info.PipelineInfoMain.PipelineRenderingCreateInfo;
    target.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
    target.colorAttachmentCount = 1;
    target.pColorAttachmentFormats = &impl_->swapchain_format;

    if (!ImGui_ImplVulkan_Init(&init_info)) {
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        return core::Error{core::ErrorCode::InternalError, "ImGui_ImplVulkan_Init failed"};
    }

    impl_->imgui_initialized = true;
    return core::Result<void>::ok();
#else
    (void)window;
    return core::Error{core::ErrorCode::Unsupported, "ImGui not enabled in this build"};
#endif
}

void VulkanRenderer::shutdown_imgui() noexcept {
#if defined(KOYUKI_ENABLE_IMGUI)
    if (!impl_ || !impl_->imgui_initialized) {
        return;
    }
    if (impl_->device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(impl_->device);
    }
    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    impl_->imgui_initialized = false;
#endif
}

void VulkanRenderer::notify_resize(uint32_t /*width*/, uint32_t /*height*/) noexcept {
    if (impl_) {
        impl_->swapchain_dirty = true;
    }
}

void VulkanRenderer::clear_picture() noexcept {
    if (!impl_ || impl_->device == VK_NULL_HANDLE) {
        return;
    }
    vkDeviceWaitIdle(impl_->device);
#if defined(_WIN32)
    for (auto& slot : impl_->d3d11_slots) {
        slot.destroy(impl_->device);
    }
#endif
    impl_->has_frame = false;
    impl_->has_prev_frame = false;
    impl_->has_upscaled_curr = false;
    impl_->has_upscaled_prev = false;
    impl_->has_subtitle_content = false;
    impl_->uploaded_sub_generation = UINT64_MAX; // The next file counts from zero again.
}

void VulkanRenderer::set_video_view(const VideoView& view) noexcept {
    if (impl_) {
        impl_->view = view;
        impl_->view.zoom = std::clamp(view.zoom, 0.1, 10.0);
        impl_->view.aspect = view.aspect > 0.0 ? std::clamp(view.aspect, 0.1, 10.0) : 0.0;
    }
}

void VulkanRenderer::set_shader_mode(ShaderMode mode) noexcept {
    if (impl_) {
        impl_->shader_mode = mode;
        if (mode == ShaderMode::Off) {
            impl_->has_upscaled_curr = false;
            impl_->has_upscaled_prev = false;
            impl_->last_upscale_pass_ms = 0.0;
        }
    }
}

void VulkanRenderer::cycle_shader_mode() noexcept {
    if (!impl_) {
        return;
    }
    const auto next = static_cast<ShaderMode>((static_cast<uint8_t>(impl_->shader_mode) + 1u) % 3u);
    set_shader_mode(next);
}

ShaderMode VulkanRenderer::shader_mode() const noexcept {
    return impl_ ? impl_->shader_mode : ShaderMode::Off;
}

core::Result<void> VulkanRenderer::render_frame(const decode::VideoFrame* frame,
                                                const sub::SubtitleOverlay* subtitle,
                                                float temporal_blend_alpha,
                                                OverlayRecordCallback overlay_cb,
                                                void* overlay_user_data) {
    if (!impl_ || !impl_->initialized || impl_->headless) {
        return core::Error{core::ErrorCode::NotInitialized, "VulkanRenderer not initialized"};
    }

    if (impl_->swapchain_dirty || impl_->swapchain == VK_NULL_HANDLE) {
        auto sc_res = impl_->create_swapchain();
        if (sc_res.is_err()) {
            return sc_res.error();
        }
        if (impl_->swapchain_extent.width == 0 || impl_->swapchain_extent.height == 0) {
            return core::Result<void>::ok(); // Window minimized; skip present cleanly
        }
    }

    const uint32_t fi = impl_->frame_index;
    FrameSync& fs = impl_->frames[fi];

    vkWaitForFences(impl_->device, 1, &fs.in_flight, VK_TRUE, UINT64_MAX);

    // Read completed GPU timestamp queries from previous use of this frame slot.
    if (impl_->timestamps_supported && fs.query_count > 0) {
        uint64_t ts[4]{0, 0, 0, 0};
        const uint32_t q_count = fs.query_count;
        if (vkGetQueryPoolResults(impl_->device,
                                  impl_->timestamp_pool,
                                  fi * 4,
                                  q_count,
                                  q_count * sizeof(uint64_t),
                                  ts,
                                  sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            if (ts[1] >= ts[0]) {
                impl_->last_yuv_pass_ms =
                    (static_cast<double>(ts[1] - ts[0]) *
                     static_cast<double>(impl_->timestamp_period_ns)) /
                    1'000'000.0;
            }
            if (q_count == 4u && ts[3] >= ts[2]) {
                impl_->last_upscale_pass_ms =
                    (static_cast<double>(ts[3] - ts[2]) *
                     static_cast<double>(impl_->timestamp_period_ns)) /
                    1'000'000.0;
            } else if (impl_->shader_mode == ShaderMode::Off) {
                impl_->last_upscale_pass_ms = 0.0;
            }
        }
    }

    uint32_t img_index = 0;
    VkResult acq_res = vkAcquireNextImageKHR(
        impl_->device, impl_->swapchain, UINT64_MAX, fs.image_available, VK_NULL_HANDLE, &img_index);
    if (acq_res == VK_ERROR_OUT_OF_DATE_KHR) {
        impl_->swapchain_dirty = true;
        return core::Result<void>::ok();
    }
    if (acq_res != VK_SUCCESS && acq_res != VK_SUBOPTIMAL_KHR) {
        impl_->swapchain_dirty = true;
        return vk_error(acq_res, "vkAcquireNextImageKHR failed");
    }

    vkResetCommandBuffer(fs.cmd, 0);

    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(fs.cmd, &begin_info);

    // The acquired image has to be presented even if a pass cannot be recorded, so the first
    // error is reported at the end and the previous picture stays on screen.
    std::optional<core::Error> record_error{};

    if (frame != nullptr && frame->width > 0 && frame->height > 0) {
        auto comp_res = impl_->record_yuv_compute(fs.cmd, fs, fi, *frame);
        if (comp_res.is_err()) {
            record_error = comp_res.error();
        } else if (impl_->shader_mode != ShaderMode::Off) {
            // Pixels outside the window are not worth computing.
            const VkExtent2D full = impl_->video_rect().extent;
            const double limit =
                std::min({1.0,
                          static_cast<double>(impl_->swapchain_extent.width) / full.width,
                          static_cast<double>(impl_->swapchain_extent.height) / full.height});
            const VkExtent2D shown{static_cast<uint32_t>(full.width * limit + 0.5),
                                   static_cast<uint32_t>(full.height * limit + 0.5)};
            const bool upscale = impl_->shader_mode == ShaderMode::AnimeUpscale;
            const uint32_t up_w =
                upscale ? std::max(impl_->video_width, shown.width) : impl_->video_width;
            const uint32_t up_h =
                upscale ? std::max(impl_->video_height, shown.height) : impl_->video_height;
            auto up_res = impl_->record_upscale_compute(fs.cmd, fi, up_w, up_h, impl_->shader_mode);
            if (up_res.is_err()) {
                record_error = up_res.error();
            }
        }
    }

    if (subtitle != nullptr) {
        auto sub_res = impl_->record_subtitle_upload(fs.cmd, fs, *subtitle);
        if (sub_res.is_err()) {
            impl_->has_subtitle_content = false;
            if (!record_error) {
                record_error = sub_res.error();
            }
        }
    } else {
        impl_->has_subtitle_content = false;
    }

    // Transition swapchain image UNDEFINED -> COLOR_ATTACHMENT_OPTIMAL
    cmd_transition_image(fs.cmd,
                         impl_->swapchain_images[img_index],
                         VK_IMAGE_LAYOUT_UNDEFINED,
                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_ACCESS_2_NONE,
                         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

    VkRenderingAttachmentInfo color_att{};
    color_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color_att.imageView = impl_->swapchain_views[img_index];
    color_att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color_att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color_att.clearValue.color = {{0.039f, 0.039f, 0.047f, 1.0f}};

    VkRenderingInfo render_info{};
    render_info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    render_info.renderArea = {{0, 0}, impl_->swapchain_extent};
    render_info.layerCount = 1;
    render_info.colorAttachmentCount = 1;
    render_info.pColorAttachments = &color_att;

    vkCmdBeginRendering(fs.cmd, &render_info);

    VkViewport viewport{};
    viewport.width = static_cast<float>(impl_->swapchain_extent.width);
    viewport.height = static_cast<float>(impl_->swapchain_extent.height);
    viewport.maxDepth = 1.0f;
    vkCmdSetViewport(fs.cmd, 0, 1, &viewport);

    const VkRect2D scissor = impl_->video_area();
    vkCmdSetScissor(fs.cmd, 0, 1, &scissor);

    const bool use_upscaled =
        (impl_->shader_mode != ShaderMode::Off) && impl_->has_upscaled_curr &&
        (impl_->upscaled_outputs[impl_->curr_rgba_idx].view != VK_NULL_HANDLE);
    const AllocatedImage& curr_rgba = use_upscaled
                                          ? impl_->upscaled_outputs[impl_->curr_rgba_idx]
                                          : impl_->rgba_outputs[impl_->curr_rgba_idx];
    const bool prev_available = use_upscaled ? impl_->has_upscaled_prev : impl_->has_prev_frame;
    const AllocatedImage& prev_rgba =
        prev_available ? (use_upscaled ? impl_->upscaled_outputs[1u - impl_->curr_rgba_idx]
                                       : impl_->rgba_outputs[1u - impl_->curr_rgba_idx])
                       : curr_rgba;

    if (impl_->has_frame && curr_rgba.view != VK_NULL_HANDLE) {
        std::array<VkDescriptorImageInfo, 2> pres_imgs{};
        pres_imgs[0] = {
            impl_->linear_sampler, curr_rgba.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        pres_imgs[1] = {
            impl_->linear_sampler, prev_rgba.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};

        std::array<VkWriteDescriptorSet, 2> pres_writes{};
        for (uint32_t i = 0; i < 2; ++i) {
            pres_writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            pres_writes[i].dstSet = impl_->present_sets[fi];
            pres_writes[i].dstBinding = i;
            pres_writes[i].descriptorCount = 1;
            pres_writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            pres_writes[i].pImageInfo = &pres_imgs[i];
        }
        vkUpdateDescriptorSets(
            impl_->device, static_cast<uint32_t>(pres_writes.size()), pres_writes.data(), 0, nullptr);

        vkCmdBindPipeline(fs.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->present_pipeline);
        vkCmdBindDescriptorSets(fs.cmd,
                                VK_PIPELINE_BIND_POINT_GRAPHICS,
                                impl_->present_pipe_layout,
                                0,
                                1,
                                &impl_->present_sets[fi],
                                0,
                                nullptr);

        const VkRect2D rect = impl_->video_rect();
        PresentPushConstants ppc{};
        ppc.scale_x = static_cast<float>(rect.extent.width) / viewport.width;
        ppc.scale_y = static_cast<float>(rect.extent.height) / viewport.height;
        ppc.offset_x = static_cast<float>(rect.offset.x) / viewport.width;
        ppc.offset_y = static_cast<float>(rect.offset.y) / viewport.height;
        ppc.blend_alpha = prev_available ? std::clamp(temporal_blend_alpha, 0.0f, 1.0f) : 1.0f;

        vkCmdPushConstants(fs.cmd,
                           impl_->present_pipe_layout,
                           VK_SHADER_STAGE_FRAGMENT_BIT,
                           0,
                           sizeof(ppc),
                           &ppc);
        vkCmdDraw(fs.cmd, 3, 1, 0, 0);
    }

    // GPU-only ASS subtitle compositing at native display resolution (PRD §4.2.2).
    if (impl_->has_subtitle_content && impl_->subtitle_image.view != VK_NULL_HANDLE &&
        impl_->subtitle_pipeline != VK_NULL_HANDLE) {
        VkDescriptorImageInfo sub_img{impl_->linear_sampler,
                                      impl_->subtitle_image.view,
                                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet sub_write{};
        sub_write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        sub_write.dstSet = impl_->subtitle_sets[fi];
        sub_write.dstBinding = 0;
        sub_write.descriptorCount = 1;
        sub_write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        sub_write.pImageInfo = &sub_img;
        vkUpdateDescriptorSets(impl_->device, 1, &sub_write, 0, nullptr);

        vkCmdBindPipeline(fs.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->subtitle_pipeline);
        vkCmdBindDescriptorSets(fs.cmd,
                                VK_PIPELINE_BIND_POINT_GRAPHICS,
                                impl_->subtitle_pipe_layout,
                                0,
                                1,
                                &impl_->subtitle_sets[fi],
                                0,
                                nullptr);

        // Script coordinates are relative to the picture, not to the black bars around it.
        const VkRect2D rect = impl_->subtitle_rect();
        VkViewport sub_viewport{};
        sub_viewport.x = static_cast<float>(rect.offset.x);
        sub_viewport.y = static_cast<float>(rect.offset.y);
        sub_viewport.width = static_cast<float>(rect.extent.width);
        sub_viewport.height = static_cast<float>(rect.extent.height);
        sub_viewport.maxDepth = 1.0f;
        vkCmdSetViewport(fs.cmd, 0, 1, &sub_viewport);
        vkCmdDraw(fs.cmd, 3, 1, 0, 0);
        vkCmdSetViewport(fs.cmd, 0, 1, &viewport);
    }

    if (overlay_cb != nullptr) {
        overlay_cb(fs.cmd, overlay_user_data);
    }

    vkCmdEndRendering(fs.cmd);

    StagingBuffer capture{};
    const VkExtent2D capture_extent = impl_->swapchain_extent;
    if (impl_->capture_requested && impl_->swapchain_readable) {
        const VkDeviceSize bytes =
            static_cast<VkDeviceSize>(capture_extent.width) * capture_extent.height * 4U;
        if (auto buf_res = impl_->ensure_readback_buffer(capture, bytes);
            buf_res.is_err() && !record_error) {
            record_error = buf_res.error();
        }
    }
    impl_->capture_requested = false;
    const bool capturing = capture.mapped != nullptr;
    if (capturing) {
        cmd_transition_image(fs.cmd,
                             impl_->swapchain_images[img_index],
                             VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                             VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                             VK_PIPELINE_STAGE_2_COPY_BIT,
                             VK_ACCESS_2_TRANSFER_READ_BIT);
        Impl::cmd_copy_to_buffer(
            fs.cmd, impl_->swapchain_images[img_index], capture_extent, capture.buffer);
    }

    // Transition swapchain image COLOR_ATTACHMENT_OPTIMAL -> PRESENT_SRC_KHR
    cmd_transition_image(fs.cmd,
                         impl_->swapchain_images[img_index],
                         capturing ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
                                   : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                         VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                         capturing ? VK_PIPELINE_STAGE_2_COPY_BIT
                                   : VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                         capturing ? VK_ACCESS_2_NONE : VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
                         VK_ACCESS_2_NONE);

    VkSemaphore render_done_sem = impl_->swapchain_render_finished[img_index];
    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo submit{};
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &fs.image_available;
    submit.pWaitDstStageMask = &wait_stage;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &render_done_sem;

    if (auto submit_res = impl_->submit(fs, submit); submit_res.is_err()) {
        capture.destroy(impl_->device);
        return submit_res;
    }
    if (capturing) {
        vkWaitForFences(impl_->device, 1, &fs.in_flight, VK_TRUE, UINT64_MAX);
        const auto* src = static_cast<const uint8_t*>(capture.mapped);
        const size_t count = static_cast<size_t>(capture_extent.width) * capture_extent.height;
        const bool bgra = impl_->swapchain_format == VK_FORMAT_B8G8R8A8_UNORM ||
                          impl_->swapchain_format == VK_FORMAT_B8G8R8A8_SRGB;
        RgbaImage& image = impl_->window_capture;
        image.width = capture_extent.width;
        image.height = capture_extent.height;
        image.pixels.resize(count * 4U);
        for (size_t i = 0; i < count; ++i) {
            image.pixels[i * 4U] = src[i * 4U + (bgra ? 2U : 0U)];
            image.pixels[i * 4U + 1U] = src[i * 4U + 1U];
            image.pixels[i * 4U + 2U] = src[i * 4U + (bgra ? 0U : 2U)];
            image.pixels[i * 4U + 3U] = 255;
        }
        capture.destroy(impl_->device);
    }

    VkPresentInfoKHR pres{};
    pres.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pres.waitSemaphoreCount = 1;
    pres.pWaitSemaphores = &render_done_sem;
    pres.swapchainCount = 1;
    pres.pSwapchains = &impl_->swapchain;
    pres.pImageIndices = &img_index;

    VkResult pres_res = vkQueuePresentKHR(impl_->queue, &pres);
    impl_->frame_index = (impl_->frame_index + 1u) % kFramesInFlight;
    if (pres_res != VK_SUCCESS) {
        impl_->swapchain_dirty = true;
        if (pres_res != VK_ERROR_OUT_OF_DATE_KHR && pres_res != VK_SUBOPTIMAL_KHR) {
            return vk_error(pres_res, "vkQueuePresentKHR failed");
        }
    }
    if (record_error) {
        return *record_error;
    }
    return core::Result<void>::ok();
}

core::Result<void> VulkanRenderer::run_headless_convert(const decode::VideoFrame& frame) {
    if (!impl_ || !impl_->initialized) {
        return core::Error{core::ErrorCode::NotInitialized, "VulkanRenderer not initialized"};
    }

    FrameSync& fs = impl_->frames[0];
    vkWaitForFences(impl_->device, 1, &fs.in_flight, VK_TRUE, UINT64_MAX);
    vkResetCommandBuffer(fs.cmd, 0);

    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(fs.cmd, &begin_info);

    auto comp_res = impl_->record_yuv_compute(fs.cmd, fs, 0, frame);
    if (comp_res.is_err()) {
        vkEndCommandBuffer(fs.cmd);
        return comp_res.error();
    }

    if (auto submit_res = impl_->submit(fs, VkSubmitInfo{}); submit_res.is_err()) {
        return submit_res;
    }
    vkWaitForFences(impl_->device, 1, &fs.in_flight, VK_TRUE, UINT64_MAX);

    if (impl_->timestamps_supported) {
        uint64_t ts[2]{0, 0};
        if (vkGetQueryPoolResults(impl_->device,
                                  impl_->timestamp_pool,
                                  0,
                                  2,
                                  sizeof(ts),
                                  ts,
                                  sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT) == VK_SUCCESS &&
            ts[1] >= ts[0]) {
            impl_->last_yuv_pass_ms =
                (static_cast<double>(ts[1] - ts[0]) * static_cast<double>(impl_->timestamp_period_ns)) /
                1'000'000.0;
        }
    }

    return core::Result<void>::ok();
}

core::Result<void> VulkanRenderer::run_headless_upscale(const decode::VideoFrame& frame,
                                                        uint32_t out_w,
                                                        uint32_t out_h,
                                                        ShaderMode mode) {
    if (!impl_ || !impl_->initialized) {
        return core::Error{core::ErrorCode::NotInitialized, "VulkanRenderer not initialized"};
    }

    impl_->shader_mode = mode;
    FrameSync& fs = impl_->frames[0];
    vkWaitForFences(impl_->device, 1, &fs.in_flight, VK_TRUE, UINT64_MAX);
    vkResetCommandBuffer(fs.cmd, 0);

    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(fs.cmd, &begin_info);

    auto comp_res = impl_->record_yuv_compute(fs.cmd, fs, 0, frame);
    if (comp_res.is_err()) {
        vkEndCommandBuffer(fs.cmd);
        return comp_res.error();
    }

    auto up_res = impl_->record_upscale_compute(fs.cmd, 0, out_w, out_h, mode);
    if (up_res.is_err()) {
        vkEndCommandBuffer(fs.cmd);
        return up_res.error();
    }

    if (auto submit_res = impl_->submit(fs, VkSubmitInfo{}); submit_res.is_err()) {
        return submit_res;
    }
    vkWaitForFences(impl_->device, 1, &fs.in_flight, VK_TRUE, UINT64_MAX);

    if (impl_->timestamps_supported) {
        uint64_t ts[4]{0, 0, 0, 0};
        if (vkGetQueryPoolResults(impl_->device,
                                  impl_->timestamp_pool,
                                  0,
                                  4,
                                  sizeof(ts),
                                  ts,
                                  sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            if (ts[1] >= ts[0]) {
                impl_->last_yuv_pass_ms =
                    (static_cast<double>(ts[1] - ts[0]) *
                     static_cast<double>(impl_->timestamp_period_ns)) /
                    1'000'000.0;
            }
            if (ts[3] >= ts[2]) {
                impl_->last_upscale_pass_ms =
                    (static_cast<double>(ts[3] - ts[2]) *
                     static_cast<double>(impl_->timestamp_period_ns)) /
                    1'000'000.0;
            }
        }
    }

    return core::Result<void>::ok();
}

core::Result<RgbaImage> VulkanRenderer::read_picture() {
    if (!impl_ || !impl_->initialized || !impl_->has_frame) {
        return core::Error{core::ErrorCode::NotInitialized, "there is no picture to read"};
    }

    AllocatedImage& source = impl_->rgba_outputs[impl_->curr_rgba_idx];
    const VkExtent2D extent{source.width, source.height};
    const size_t count = static_cast<size_t>(extent.width) * extent.height;
    StagingBuffer readback{};
    if (auto res = impl_->ensure_readback_buffer(readback, count * 4U * sizeof(uint16_t));
        res.is_err()) {
        return res.error();
    }

    vkDeviceWaitIdle(impl_->device);
    FrameSync& fs = impl_->frames[impl_->frame_index];
    vkResetCommandBuffer(fs.cmd, 0);
    fs.query_count = 0;
    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(fs.cmd, &begin_info);
    cmd_transition_image(fs.cmd,
                         source.image,
                         source.layout,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                         VK_ACCESS_2_MEMORY_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_COPY_BIT,
                         VK_ACCESS_2_TRANSFER_READ_BIT);
    Impl::cmd_copy_to_buffer(fs.cmd, source.image, extent, readback.buffer);
    cmd_transition_image(fs.cmd,
                         source.image,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         source.layout,
                         VK_PIPELINE_STAGE_2_COPY_BIT,
                         VK_ACCESS_2_NONE,
                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                         VK_ACCESS_2_MEMORY_READ_BIT);
    if (auto res = impl_->submit(fs, VkSubmitInfo{}); res.is_err()) {
        readback.destroy(impl_->device);
        return res.error();
    }
    vkWaitForFences(impl_->device, 1, &fs.in_flight, VK_TRUE, UINT64_MAX);

    RgbaImage image{};
    image.width = extent.width;
    image.height = extent.height;
    image.pixels.resize(count * 4U);
    const auto* src = static_cast<const uint16_t*>(readback.mapped);
    for (size_t i = 0; i < count * 4U; ++i) {
        image.pixels[i] = (i % 4U) == 3U ? uint8_t{255} : half_to_unorm8(src[i]);
    }
    readback.destroy(impl_->device);
    return image;
}

void VulkanRenderer::request_window_capture() noexcept {
    if (impl_) {
        impl_->capture_requested = true;
    }
}

RgbaImage VulkanRenderer::take_window_capture() noexcept {
    return impl_ ? std::exchange(impl_->window_capture, RgbaImage{}) : RgbaImage{};
}

bool VulkanRenderer::is_initialized() const noexcept {
    return impl_ && impl_->initialized;
}

bool VulkanRenderer::d3d11_interop_supported() const noexcept {
    return impl_ && impl_->d3d11_interop_supported;
}

uint32_t VulkanRenderer::video_area_width() const noexcept {
    return impl_ ? impl_->subtitle_rect().extent.width : 0;
}

uint32_t VulkanRenderer::video_area_height() const noexcept {
    return impl_ ? impl_->subtitle_rect().extent.height : 0;
}

uint32_t VulkanRenderer::swapchain_width() const noexcept {
    return impl_ ? impl_->swapchain_extent.width : 0;
}

uint32_t VulkanRenderer::swapchain_height() const noexcept {
    return impl_ ? impl_->swapchain_extent.height : 0;
}

GpuTelemetry VulkanRenderer::telemetry() const {
    GpuTelemetry t{};
    if (!impl_) {
        return t;
    }
    t.adapter_name = impl_->adapter_name;
    t.yuv_pass_ms = impl_->last_yuv_pass_ms;
    t.upscale_pass_ms = impl_->last_upscale_pass_ms;
    t.shader_mode = impl_->shader_mode;
    t.validation_errors = impl_->validation_errors.load(std::memory_order_acquire);
    t.validation_enabled = impl_->validation_enabled;
    t.d3d11_interop_supported = impl_->d3d11_interop_supported;
    return t;
}

} // namespace koyuki::gpu
