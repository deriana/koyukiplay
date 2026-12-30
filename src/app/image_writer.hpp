#pragma once

#include "core/result.hpp"

#include <cstdint>
#include <span>
#include <string_view>

namespace koyuki::app {

// Writes tightly packed 8-bit RGBA pixels as an opaque PNG file.
[[nodiscard]] core::Result<void> write_png(std::string_view utf8_path,
                                           std::span<const uint8_t> rgba,
                                           uint32_t width,
                                           uint32_t height);

} // namespace koyuki::app
