#include "app/history.hpp"

#include "app/utf8_path.hpp"

#include <algorithm>
#include <charconv>

namespace koyuki::app {

namespace {

constexpr int64_t kNsPerSec = 1'000'000'000LL;

} // namespace

int64_t resume_position_ns(int64_t position_ns, int64_t duration_ns) noexcept {
    constexpr int64_t kStart = 30 * kNsPerSec;
    if (duration_ns <= 0 || position_ns < kStart) {
        return 0;
    }
    // The credits: a twentieth of the file, but at least 15 seconds and at most 3 minutes.
    const int64_t credits = std::clamp(duration_ns / 20, 15 * kNsPerSec, 180 * kNsPerSec);
    return position_ns < duration_ns - credits ? position_ns : 0;
}

void History::remember(const std::string& utf8_path, int64_t position_ns, int64_t duration_ns) {
    // These two separate the fields and lines of the file.
    if (utf8_path.empty() || utf8_path.find_first_of("\t\n\r") != std::string::npos) {
        return;
    }
    Entry entry{utf8_path, utf8_filename(utf8_path), resume_position_ns(position_ns, duration_ns)};
    remove(entry.path);
    entries_.insert(entries_.begin(), std::move(entry));
    if (entries_.size() > kMaxEntries) {
        entries_.resize(kMaxEntries);
    }
}

void History::remove(std::string_view utf8_path) {
    std::erase_if(entries_, [utf8_path](const Entry& entry) { return entry.path == utf8_path; });
}

int64_t History::position_ns(std::string_view utf8_path) const noexcept {
    const auto found = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& entry) {
        return entry.path == utf8_path;
    });
    return found == entries_.end() ? 0 : found->position_ns;
}

std::string History::to_text() const {
    std::string text;
    for (const Entry& entry : entries_) {
        text += std::to_string(entry.position_ns / 1'000'000) + '\t' + entry.path + '\n';
    }
    return text;
}

History History::from_text(std::string_view text) {
    History history;
    while (!text.empty() && history.entries_.size() < kMaxEntries) {
        const size_t line_end = std::min(text.find('\n'), text.size());
        std::string_view line = text.substr(0, line_end);
        text.remove_prefix(std::min(line_end + 1, text.size()));
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        const size_t tab = line.find('\t');
        if (tab == std::string_view::npos || tab + 1 == line.size()) {
            continue;
        }
        int64_t milliseconds = 0;
        const auto result = std::from_chars(line.data(), line.data() + tab, milliseconds);
        constexpr int64_t kLongest = 1000LL * 3600 * 1000;
        if (result.ec != std::errc{} || result.ptr != line.data() + tab || milliseconds < 0 ||
            milliseconds > kLongest) {
            continue;
        }
        const std::string path(line.substr(tab + 1));
        history.entries_.push_back({path, utf8_filename(path), milliseconds * 1'000'000});
    }
    return history;
}

} // namespace koyuki::app
