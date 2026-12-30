#pragma once

#include <cstdint>
#include <cstdio>

namespace koyuki::app {

// A media time as text, such as 04:07 or 1:23:45, without touching the heap.
class TimeText {
public:
    explicit TimeText(int64_t ns) noexcept {
        const bool negative = ns < 0;
        const long long total = (negative ? -ns : ns) / 1'000'000'000LL;
        const long long hours = total / 3600;
        const long long minutes = (total % 3600) / 60;
        const long long seconds = total % 60;
        const char* sign = negative && total > 0 ? "-" : "";
        if (hours > 0) {
            std::snprintf(text_, sizeof(text_), "%s%lld:%02lld:%02lld", sign, hours, minutes, seconds);
        } else {
            std::snprintf(text_, sizeof(text_), "%s%02lld:%02lld", sign, minutes, seconds);
        }
    }
    [[nodiscard]] const char* c_str() const noexcept { return text_; }

private:
    char text_[40]{};
};

} // namespace koyuki::app
