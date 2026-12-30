#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <vector>

namespace koyuki::app {

enum class RepeatMode : uint8_t {
    Off,
    All,
    One,
};

// The files to play and the order to play them in.
class Playlist {
public:
    struct Item {
        std::string path{};
        std::string name{};
        bool failed{false}; // Could not be played; skipped when advancing automatically
    };

    // Replaces the list. `chosen_by_user` is false for the other files of a folder, which then
    // play on by themselves only while they belong to the same series.
    void assign(const std::vector<std::string>& utf8_paths, size_t current, bool chosen_by_user);
    void append(const std::vector<std::string>& utf8_paths);
    void remove(size_t index);
    void clear();

    [[nodiscard]] const std::vector<Item>& items() const noexcept { return items_; }
    [[nodiscard]] std::optional<size_t> current() const noexcept { return current_; }
    void set_current(size_t index) noexcept;
    void set_failed(size_t index, bool failed) noexcept { items_[index].failed = failed; }

    void set_shuffle(bool shuffle);

    // The file for the Next and Previous buttons.
    [[nodiscard]] std::optional<size_t> next(RepeatMode repeat) const noexcept;
    [[nodiscard]] std::optional<size_t> previous(RepeatMode repeat) const noexcept;
    // The file to play after the current one has ended, which may be the same one again.
    [[nodiscard]] std::optional<size_t> after_end(RepeatMode repeat) const noexcept;

private:
    void rebuild_order();
    [[nodiscard]] std::optional<size_t> step(int direction, RepeatMode repeat) const noexcept;

    std::vector<Item> items_{};
    std::vector<size_t> order_{}; // Indices into items_ in playing order
    std::optional<size_t> current_{};
    bool chosen_by_user_{false};
    bool shuffle_{false};
    std::mt19937 random_{std::random_device{}()};
};

} // namespace koyuki::app
