#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace koyuki::app {

// The contents of a file, or nothing if it is missing, unreadable or larger than `max_bytes`.
[[nodiscard]] std::optional<std::string> read_text_file(const std::filesystem::path& path,
                                                        size_t max_bytes);

// Replaces the file in one step, so a crash or a full disk leaves the old version intact.
[[nodiscard]] bool write_text_file(const std::filesystem::path& path, std::string_view text);

} // namespace koyuki::app
