#include "app/media_files.hpp"

#include "app/utf8_path.hpp"

#include <algorithm>
#include <filesystem>
#include <system_error>

namespace koyuki::app {

namespace {

[[nodiscard]] constexpr char lower(char c) noexcept {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}
[[nodiscard]] constexpr bool is_digit(char c) noexcept {
    return c >= '0' && c <= '9';
}

[[nodiscard]] bool has_extension(std::string_view path, std::string_view list) {
    const size_t dot = path.find_last_of("./\\");
    if (dot == std::string_view::npos || path[dot] != '.') {
        return false;
    }
    std::string extension(path.substr(dot + 1));
    std::transform(extension.begin(), extension.end(), extension.begin(), lower);
    while (!list.empty()) {
        const size_t end = std::min(list.find(';'), list.size());
        if (list.substr(0, end) == extension) {
            return true;
        }
        list.remove_prefix(std::min(end + 1, list.size()));
    }
    return false;
}

template <typename Wanted>
[[nodiscard]] std::vector<std::string> files_in(const std::filesystem::path& folder,
                                                Wanted&& wanted) {
    std::vector<std::string> files;
    std::error_code error;
    std::filesystem::directory_iterator it(
        folder, std::filesystem::directory_options::skip_permission_denied, error);
    for (; !error && it != std::filesystem::directory_iterator(); it.increment(error)) {
        std::string path = path_to_utf8(it->path());
        std::error_code ignored;
        if (wanted(path) && it->is_regular_file(ignored)) {
            files.push_back(std::move(path));
        }
    }
    std::sort(files.begin(), files.end(), natural_less);
    return files;
}

[[nodiscard]] std::filesystem::path folder_of(const std::filesystem::path& file) {
    return file.has_parent_path() ? file.parent_path() : ".";
}

} // namespace

bool is_media_file(std::string_view utf8_path) {
    return has_extension(utf8_path, kVideoExtensions) || has_extension(utf8_path, kAudioExtensions);
}

bool is_subtitle_file(std::string_view utf8_path) {
    return has_extension(utf8_path, kSubtitleExtensions);
}

bool natural_less(std::string_view a, std::string_view b) noexcept {
    const std::string_view whole_a = a;
    const std::string_view whole_b = b;
    while (!a.empty() && !b.empty()) {
        if (is_digit(a[0]) && is_digit(b[0])) {
            const auto take_number = [](std::string_view& text) {
                while (text.size() > 1 && text[0] == '0' && is_digit(text[1])) {
                    text.remove_prefix(1);
                }
                size_t length = 0;
                while (length < text.size() && is_digit(text[length])) {
                    ++length;
                }
                const std::string_view number = text.substr(0, length);
                text.remove_prefix(length);
                return number;
            };
            const std::string_view number_a = take_number(a);
            const std::string_view number_b = take_number(b);
            if (number_a.size() != number_b.size()) {
                return number_a.size() < number_b.size();
            }
            if (number_a != number_b) {
                return number_a < number_b;
            }
            continue;
        }
        const auto char_a = static_cast<unsigned char>(lower(a[0]));
        const auto char_b = static_cast<unsigned char>(lower(b[0]));
        if (char_a != char_b) {
            return char_a < char_b;
        }
        a.remove_prefix(1);
        b.remove_prefix(1);
    }
    if (a.empty() != b.empty()) {
        return a.empty();
    }
    return whole_a < whole_b; // Names such as "01" and "1" still need a fixed order.
}

size_t distinct_part(std::string_view name,
                     std::string_view previous,
                     std::string_view next) noexcept {
    const auto common = [name](std::string_view other) {
        const auto end = std::mismatch(name.begin(), name.end(), other.begin(), other.end());
        return static_cast<size_t>(end.first - name.begin());
    };
    const auto digit = [name](size_t i) { return i < name.size() && name[i] >= '0' && name[i] <= '9'; };
    size_t start = std::max(common(previous), common(next));
    if (digit(start) || (start > 0 && digit(start - 1))) {
        while (start > 0 && digit(start - 1)) {
            --start;
        }
        return start;
    }
    // The whole word, or in scripts without spaces the character
    const size_t word = name.substr(0, start).find_last_of(" _-.[(");
    if (word != std::string_view::npos) {
        return word + 1;
    }
    while (start > 0 && start < name.size() &&
           (static_cast<unsigned char>(name[start]) & 0xC0U) == 0x80U) {
        --start;
    }
    return start;
}

bool is_same_series(std::string_view a, std::string_view b) noexcept {
    size_t at = 0;
    while (at < a.size() && at < b.size() && lower(a[at]) == lower(b[at])) {
        ++at;
    }
    if (at == a.size() || at == b.size()) {
        return false;
    }
    const bool inside_number = at > 0 && is_digit(a[at - 1]);
    return (is_digit(a[at]) && is_digit(b[at])) ||
           (inside_number && (is_digit(a[at]) || is_digit(b[at])));
}

std::vector<std::string> media_files_beside(const std::string& utf8_path) {
    const std::filesystem::path path = path_from_utf8(utf8_path);
    std::vector<std::string> files = files_in(folder_of(path), is_media_file);

    const std::filesystem::path name = path.filename();
    const auto self = std::find_if(files.begin(), files.end(), [&name](const std::string& file) {
        return path_from_utf8(file).filename() == name;
    });
    if (self != files.end()) {
        *self = utf8_path;
    } else {
        files.insert(std::upper_bound(files.begin(), files.end(), utf8_path, natural_less),
                     utf8_path);
    }
    return files;
}

std::vector<std::string> subtitles_beside(const std::string& utf8_path) {
    const std::filesystem::path path = path_from_utf8(utf8_path);
    const std::string stem = path_to_utf8(path.stem()) + ".";
    return files_in(folder_of(path), [&stem](const std::string& candidate) {
        if (!is_subtitle_file(candidate)) {
            return false;
        }
        const std::string name = utf8_filename(candidate);
        return name.size() > stem.size() &&
               std::equal(stem.begin(), stem.end(), name.begin(), [](char a, char b) {
                   return lower(a) == lower(b);
               });
    });
}

std::vector<std::string> expand_folders(const std::vector<std::string>& utf8_paths) {
    std::vector<std::string> files;
    for (const std::string& path : utf8_paths) {
        std::error_code ignored;
        if (std::filesystem::is_directory(path_from_utf8(path), ignored)) {
            std::vector<std::string> inside = files_in(path_from_utf8(path), is_media_file);
            files.insert(files.end(),
                         std::make_move_iterator(inside.begin()),
                         std::make_move_iterator(inside.end()));
        } else if (utf8_paths.size() == 1 || is_media_file(path)) {
            files.push_back(path);
        }
    }
    return files;
}

} // namespace koyuki::app
