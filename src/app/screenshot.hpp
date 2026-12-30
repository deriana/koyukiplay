#pragma once

#include "gpu/vulkan_renderer.hpp"
#include "subtitles/ass_renderer.hpp"

#include <cstdint>
#include <filesystem>
#include <string_view>

namespace koyuki::app {

// Width of the picture once its pixels are square.
[[nodiscard]] uint32_t display_width(uint32_t width, float sample_aspect) noexcept;

// Stretches the picture sideways to `width`.
void resize_width(gpu::RgbaImage& image, uint32_t width);

// Draws subtitles of the same size on top.
void draw_overlay(gpu::RgbaImage& image, const sub::SubtitleOverlay& overlay) noexcept;

// A name that is not taken yet: "<folder>/<video name> 00-12-34.567.png".
[[nodiscard]] std::filesystem::path screenshot_path(const std::filesystem::path& folder,
                                                    std::string_view utf8_video_name,
                                                    int64_t time_ns);

} // namespace koyuki::app
