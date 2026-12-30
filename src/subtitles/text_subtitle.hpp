#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace koyuki::sub {

// Strips the 3GPP Timed Text (MP4 `mov_text` / tx3g) framing: a big-endian uint16 text length
// followed by the UTF-8 text and optional style boxes. Returns an empty span for blank samples.
[[nodiscard]] std::span<const uint8_t> mov_text_payload(std::span<const uint8_t> sample) noexcept;

// Converts SRT / WebVTT / plain UTF-8 text to ASS dialogue text: basic HTML-style tags become
// override tags, `{\an8}`-style overrides pass through, and literal ASS metacharacters are escaped.
[[nodiscard]] std::string plain_text_to_ass(std::string_view text);

} // namespace koyuki::sub
