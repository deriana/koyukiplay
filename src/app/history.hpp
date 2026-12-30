#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace koyuki::app {

// The files played last and where each of them was left, newest first.
class History {
public:
    struct Entry {
        std::string path{};
        std::string name{};
        int64_t position_ns{0}; // Since the start of the file; 0 to start at the beginning
    };
    static constexpr size_t kMaxEntries = 200;

    // Moves the file to the top.
    void remember(const std::string& utf8_path, int64_t position_ns, int64_t duration_ns);
    void remove(std::string_view utf8_path);
    void clear() noexcept { entries_.clear(); }

    [[nodiscard]] const std::vector<Entry>& entries() const noexcept { return entries_; }
    // Where to continue; 0 for unknown files.
    [[nodiscard]] int64_t position_ns(std::string_view utf8_path) const noexcept;

    [[nodiscard]] std::string to_text() const;
    [[nodiscard]] static History from_text(std::string_view text);

private:
    std::vector<Entry> entries_{};
};

// Where to continue a file left at `position_ns`: nowhere close to its start or its end.
[[nodiscard]] int64_t resume_position_ns(int64_t position_ns, int64_t duration_ns) noexcept;

} // namespace koyuki::app
