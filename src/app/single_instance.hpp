#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace koyuki::app {

// Lets a second start of the player pass its files to the window that is already open. Works on
// Windows and Linux; elsewhere nobody is ever found and every start opens a window.
class SingleInstance {
public:
    enum class HandOver {
        Taken,   // The running player opens the files
        Nobody,  // No player is running
        NoAnswer // One is running, but it hangs
    };

    // Players with different names do not know of each other.
    explicit SingleInstance(std::string_view name = default_name());
    ~SingleInstance() noexcept;

    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;

    // One name for each user and desktop, so files never open on somebody else's screen.
    [[nodiscard]] static std::string default_name();

    // An empty list only brings the running player to the front.
    [[nodiscard]] HandOver hand_over(const std::vector<std::string>& utf8_paths,
                                     int timeout_ms = 5000) const;
    // Makes this the running player. Returns false when there is one already.
    bool listen();
    // What another start has handed over. Costs at most one system call when there
    // is nothing.
    [[nodiscard]] std::optional<std::vector<std::string>> take_request();

private:
    std::string name_;
#if defined(_WIN32)
    struct Pipe;
    std::unique_ptr<Pipe> pipe_;
#else
    int socket_{-1};
#endif
};

} // namespace koyuki::app
