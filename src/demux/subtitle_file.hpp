#pragma once

#include "core/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace koyuki::demux {

struct SubtitleEvent {
    int64_t start_ns{0};
    int64_t duration_ns{0};
    std::string payload{}; // An ASS event without its times, or plain text
};

// All lines of a subtitle file next to the video, in UTF-8.
struct SubtitleFile {
    bool is_ass{false};
    std::string header{}; // The part of an ASS file before its events
    std::string codec{};
    std::vector<SubtitleEvent> events{};
};

// Reads .srt, .ass, .ssa or .vtt. UTF-16 files are recognized by their byte order mark; text that
// is not valid UTF-8 is taken as Windows-1252.
[[nodiscard]] core::Result<SubtitleFile> read_subtitle_file(std::string_view utf8_path);

[[nodiscard]] bool is_valid_utf8(std::string_view text) noexcept;
[[nodiscard]] std::string windows_1252_to_utf8(std::string_view text);

} // namespace koyuki::demux
