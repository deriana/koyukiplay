#include "app/playlist.hpp"

#include "app/media_files.hpp"
#include "app/utf8_path.hpp"

#include <algorithm>
#include <numeric>

namespace koyuki::app {

void Playlist::assign(const std::vector<std::string>& utf8_paths,
                      size_t current,
                      bool chosen_by_user) {
    items_.clear();
    current_.reset();
    append(utf8_paths);
    chosen_by_user_ = chosen_by_user;
    if (current < items_.size()) {
        current_ = current;
    }
    rebuild_order();
}

void Playlist::append(const std::vector<std::string>& utf8_paths) {
    items_.reserve(items_.size() + utf8_paths.size());
    for (const std::string& path : utf8_paths) {
        items_.push_back({path, utf8_filename(path), false});
    }
    chosen_by_user_ = true;
    rebuild_order();
}

void Playlist::remove(size_t index) {
    if (index >= items_.size()) {
        return;
    }
    items_.erase(items_.begin() + static_cast<std::ptrdiff_t>(index));
    std::erase(order_, index);
    for (size_t& entry : order_) {
        entry -= entry > index ? 1 : 0;
    }
    if (current_ == index) {
        current_.reset();
    } else if (current_ && *current_ > index) {
        --*current_;
    }
}

void Playlist::clear() {
    items_.clear();
    order_.clear();
    current_.reset();
}

void Playlist::set_current(size_t index) noexcept {
    if (index < items_.size()) {
        current_ = index;
    }
}

void Playlist::set_shuffle(bool shuffle) {
    if (shuffle != shuffle_) {
        shuffle_ = shuffle;
        rebuild_order();
    }
}

void Playlist::rebuild_order() {
    order_.resize(items_.size());
    std::iota(order_.begin(), order_.end(), size_t{0});
    if (shuffle_) {
        std::shuffle(order_.begin(), order_.end(), random_);
        // The rest of the list is still ahead of the file that is playing.
        if (current_) {
            std::iter_swap(order_.begin(), std::find(order_.begin(), order_.end(), *current_));
        }
    }
}

std::optional<size_t> Playlist::step(int direction, RepeatMode repeat) const noexcept {
    const size_t count = order_.size();
    if (count == 0) {
        return std::nullopt;
    }
    if (!current_) {
        return order_.front();
    }
    const auto at = static_cast<size_t>(
        std::find(order_.begin(), order_.end(), *current_) - order_.begin());
    if (direction > 0 ? at + 1 < count : at > 0) {
        return order_[direction > 0 ? at + 1 : at - 1];
    }
    if (repeat == RepeatMode::All && count > 1) {
        return direction > 0 ? order_.front() : order_.back();
    }
    return std::nullopt;
}

std::optional<size_t> Playlist::next(RepeatMode repeat) const noexcept {
    return step(1, repeat);
}

std::optional<size_t> Playlist::previous(RepeatMode repeat) const noexcept {
    return step(-1, repeat);
}

std::optional<size_t> Playlist::after_end(RepeatMode repeat) const noexcept {
    if (!current_) {
        return std::nullopt;
    }
    if (repeat == RepeatMode::One) {
        return current_;
    }
    const std::optional<size_t> following = step(1, repeat);
    if (!following) {
        return repeat == RepeatMode::All ? current_ : std::nullopt;
    }
    const bool wanted = chosen_by_user_ || shuffle_ || repeat == RepeatMode::All ||
                        is_same_series(items_[*current_].name, items_[*following].name);
    return wanted ? following : std::nullopt;
}

} // namespace koyuki::app
