#include "subtitles/text_subtitle.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <utility>

namespace koyuki::sub {

namespace {

[[nodiscard]] constexpr char to_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

[[nodiscard]] constexpr bool is_digit(char c) noexcept {
    return c >= '0' && c <= '9';
}

[[nodiscard]] constexpr bool is_hex(char c) noexcept {
    const char l = to_lower(c);
    return is_digit(c) || (l >= 'a' && l <= 'f');
}

[[nodiscard]] std::string lowercase(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(), to_lower);
    return out;
}

// Returns "RRGGBB" for `#RRGGBB`, `RRGGBB`, or a basic HTML color name.
[[nodiscard]] std::string parse_html_color(std::string_view value) {
    std::string v = lowercase(value);
    if (!v.empty() && v.front() == '#') {
        v.erase(v.begin());
    }
    if (v.size() == 6 && std::all_of(v.begin(), v.end(), is_hex)) {
        return v;
    }

    constexpr std::array<std::pair<std::string_view, std::string_view>, 10> kNamed{{
        {"white", "ffffff"},
        {"black", "000000"},
        {"red", "ff0000"},
        {"lime", "00ff00"},
        {"green", "008000"},
        {"blue", "0000ff"},
        {"yellow", "ffff00"},
        {"cyan", "00ffff"},
        {"magenta", "ff00ff"},
        {"gray", "808080"},
    }};
    for (const auto& [name, rgb] : kNamed) {
        if (v == name) {
            return std::string(rgb);
        }
    }
    return {};
}

[[nodiscard]] std::string font_open_override(std::string_view lower_tag) {
    const size_t key = lower_tag.find("color=");
    if (key == std::string_view::npos) {
        return {};
    }
    std::string_view value = lower_tag.substr(key + 6);
    if (!value.empty() && (value.front() == '"' || value.front() == '\'')) {
        const char quote = value.front();
        value.remove_prefix(1);
        value = value.substr(0, value.find(quote));
    } else {
        value = value.substr(0, value.find_first_of(" \t/"));
    }

    const std::string rgb = parse_html_color(value);
    if (rgb.empty()) {
        return {};
    }
    // ASS colors are stored as BBGGRR.
    return "{\\c&H" + rgb.substr(4, 2) + rgb.substr(2, 2) + rgb.substr(0, 2) + "&}";
}

// Maps the text between '<' and '>' to its ASS replacement (possibly empty). Returns nullopt when
// it is not subtitle markup, so ordinary text such as "a < b > c" stays visible.
[[nodiscard]] std::optional<std::string> convert_tag(std::string_view body) {
    const std::string tag = lowercase(body);
    const bool closing = !tag.empty() && tag.front() == '/';
    const std::string_view inner = std::string_view(tag).substr(closing ? 1 : 0);
    const std::string_view name = inner.substr(0, inner.find_first_of(" \t./"));

    if (name == "b" || name == "i" || name == "u" || name == "s") {
        return std::string("{\\") + std::string(name) + (closing ? "0}" : "1}");
    }
    if (name == "font") {
        return closing ? std::string("{\\c}") : font_open_override(inner);
    }
    // WebVTT voice, class, language, and ruby spans carry no styling we render.
    if (name == "c" || name == "v" || name == "lang" || name == "ruby" || name == "rt") {
        return std::string{};
    }
    // WebVTT karaoke timestamp, e.g. <00:01:02.500>.
    if (inner.find(':') != std::string_view::npos &&
        std::all_of(inner.begin(), inner.end(), [](char c) {
            return is_digit(c) || c == ':' || c == '.';
        })) {
        return std::string{};
    }
    return std::nullopt;
}

} // namespace

std::span<const uint8_t> mov_text_payload(std::span<const uint8_t> sample) noexcept {
    if (sample.size() < 2) {
        return {};
    }
    const size_t declared =
        (static_cast<size_t>(sample[0]) << 8U) | static_cast<size_t>(sample[1]);
    return sample.subspan(2, std::min(declared, sample.size() - 2));
}

std::string plain_text_to_ass(std::string_view text) {
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ' ||
                             text.back() == '\0')) {
        text.remove_suffix(1);
    }

    constexpr std::array<std::pair<std::string_view, std::string_view>, 4> kEntities{{
        {"&amp;", "&"},
        {"&lt;", "<"},
        {"&gt;", ">"},
        {"&nbsp;", "\\h"},
    }};

    std::string out;
    out.reserve(text.size() + 32);

    for (size_t i = 0; i < text.size();) {
        const char ch = text[i];
        const std::string_view rest = text.substr(i);

        if (ch == '\r' || ch == '\0') {
            ++i;
            continue;
        }
        if (ch == '\n') {
            out += "\\N";
            ++i;
            continue;
        }
        if (ch == '<') {
            if (const size_t end = rest.find('>'); end != std::string_view::npos) {
                if (auto replacement = convert_tag(rest.substr(1, end - 1))) {
                    out += *replacement;
                    i += end + 1;
                    continue;
                }
            }
        }
        if (ch == '&') {
            const auto entity =
                std::find_if(kEntities.begin(), kEntities.end(), [rest](const auto& e) {
                    return rest.starts_with(e.first);
                });
            if (entity != kEntities.end()) {
                out += entity->second;
                i += entity->first.size();
                continue;
            }
        }
        if (ch == '{') {
            // SRT files commonly embed real overrides such as {\an8}; keep those blocks verbatim.
            const size_t end = rest.find('}');
            if (rest.size() > 1 && rest[1] == '\\' && end != std::string_view::npos) {
                out += rest.substr(0, end + 1);
                i += end + 1;
                continue;
            }
            out += "\\{";
            ++i;
            continue;
        }
        out.push_back(ch);
        ++i;
    }
    return out;
}

} // namespace koyuki::sub
