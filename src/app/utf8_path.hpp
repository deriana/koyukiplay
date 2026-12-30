#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace koyuki::app {

// std::filesystem reads a plain std::string in the ANSI code page on Windows; these keep UTF-8.
[[nodiscard]] inline std::filesystem::path path_from_utf8(std::string_view utf8) {
    return std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size());
}

[[nodiscard]] inline std::string path_to_utf8(const std::filesystem::path& path) {
    const std::u8string text = path.u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

[[nodiscard]] inline std::string utf8_filename(std::string_view utf8_path) {
    return path_to_utf8(path_from_utf8(utf8_path).filename());
}

} // namespace koyuki::app
