#include "app/screenshot.hpp"

#include "app/utf8_path.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <system_error>
#include <utility>

namespace koyuki::app {

uint32_t display_width(uint32_t width, float sample_aspect) noexcept {
    if (!(sample_aspect > 0.1f && sample_aspect < 10.0f)) {
        return width;
    }
    return std::max(1u,
                    static_cast<uint32_t>(static_cast<double>(width) * sample_aspect + 0.5));
}

void resize_width(gpu::RgbaImage& image, uint32_t width) {
    if (width == image.width || width == 0 || image.width == 0) {
        return;
    }
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * image.height * 4U);
    const double step = static_cast<double>(image.width) / width;
    for (uint32_t x = 0; x < width; ++x) {
        const double at = std::clamp((x + 0.5) * step - 0.5, 0.0, image.width - 1.0);
        const auto left = static_cast<uint32_t>(at);
        const uint32_t right = std::min(left + 1, image.width - 1);
        const auto weight = static_cast<uint32_t>((at - left) * 256.0);
        for (uint32_t y = 0; y < image.height; ++y) {
            const uint8_t* row = image.pixels.data() + static_cast<size_t>(y) * image.width * 4U;
            uint8_t* out = pixels.data() + (static_cast<size_t>(y) * width + x) * 4U;
            for (size_t c = 0; c < 4; ++c) {
                out[c] = static_cast<uint8_t>(
                    (row[left * 4U + c] * (256U - weight) + row[right * 4U + c] * weight + 128U) >> 8U);
            }
        }
    }
    image.width = width;
    image.pixels = std::move(pixels);
}

void draw_overlay(gpu::RgbaImage& image, const sub::SubtitleOverlay& overlay) noexcept {
    if (!overlay.has_content || overlay.width != image.width || overlay.height != image.height) {
        return;
    }
    const sub::DirtyRect& part = overlay.dirty;
    for (uint32_t y = part.y; y < std::min(part.y + part.height, image.height); ++y) {
        for (uint32_t x = part.x; x < std::min(part.x + part.width, image.width); ++x) {
            const size_t at = (static_cast<size_t>(y) * image.width + x) * 4U;
            const uint32_t rest = 255U - overlay.rgba[at + 3];
            for (size_t c = 0; c < 3; ++c) {
                image.pixels[at + c] = static_cast<uint8_t>(std::min(
                    255U, overlay.rgba[at + c] + (image.pixels[at + c] * rest + 127U) / 255U));
            }
        }
    }
}

std::filesystem::path screenshot_path(const std::filesystem::path& folder,
                                      std::string_view utf8_video_name,
                                      int64_t time_ns) {
    const int64_t ms = std::max<int64_t>(time_ns, 0) / 1'000'000;
    char time[48];
    (void)std::snprintf(time,
                        sizeof(time),
                        " %02d-%02d-%02d.%03d",
                        static_cast<int>(ms / 3'600'000),
                        static_cast<int>(ms / 60'000 % 60),
                        static_cast<int>(ms / 1000 % 60),
                        static_cast<int>(ms % 1000));
    const std::string base = path_to_utf8(path_from_utf8(utf8_video_name).stem()) + time;
    std::filesystem::path path = folder / path_from_utf8(base + ".png");
    std::error_code ignored;
    for (int i = 2; i < 1000 && std::filesystem::exists(path, ignored); ++i) {
        path = folder / path_from_utf8(base + " (" + std::to_string(i) + ").png");
    }
    return path;
}

} // namespace koyuki::app
