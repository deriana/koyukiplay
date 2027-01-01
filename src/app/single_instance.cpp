#include "app/single_instance.hpp"

#if defined(__linux__)
#include "app/utf8_path.hpp"

#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <system_error>
#include <utility>
#endif

namespace koyuki::app {

#if defined(__linux__)

namespace {

// A request is this line and then each path, all ending in a zero byte. The answer is one byte.
constexpr std::string_view kGreeting{"koyukiplay 1\0", 13};
constexpr size_t kMaxRequestBytes = 4 * 1024 * 1024;
constexpr char kTaken = 1;
// The other side sends everything at once, so this only cuts off one that got stuck.
constexpr int kReadTimeoutMs = 200;

class Socket {
public:
    explicit Socket(int fd) noexcept : fd_(fd) {}
    ~Socket() noexcept {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;

    [[nodiscard]] int get() const noexcept { return fd_; }
    [[nodiscard]] int release() noexcept { return std::exchange(fd_, -1); }

private:
    int fd_;
};

struct Address {
    sockaddr_un data{};
    socklen_t size{0};

    // The zero byte in front keeps the name out of the file system, so it is free again as soon
    // as the player ends, even after a crash.
    explicit Address(std::string_view name) noexcept {
        data.sun_family = AF_UNIX;
        name = name.substr(0, sizeof(data.sun_path) - 1);
        std::copy(name.begin(), name.end(), data.sun_path + 1);
        size = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + name.size());
    }
    [[nodiscard]] const sockaddr* get() const noexcept {
        return reinterpret_cast<const sockaddr*>(&data);
    }
};

// Any user may use such a name, so both sides check whom they talk to.
[[nodiscard]] bool is_same_user(int fd) noexcept {
    ucred peer{};
    socklen_t size = sizeof(peer);
    return ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) == 0 && peer.uid == ::getuid();
}

void set_timeout(int fd, int timeout_ms) noexcept {
    timeval time{};
    time.tv_sec = timeout_ms / 1000;
    time.tv_usec = (timeout_ms % 1000) * 1000;
    (void)::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &time, sizeof(time));
    (void)::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &time, sizeof(time));
}

[[nodiscard]] ssize_t receive(int fd, char* data, size_t size) noexcept {
    ssize_t count = 0;
    do {
        count = ::recv(fd, data, size, 0);
    } while (count < 0 && errno == EINTR);
    return count;
}

[[nodiscard]] bool send_all(int fd, std::string_view data) noexcept {
    while (!data.empty()) {
        const ssize_t count = ::send(fd, data.data(), data.size(), MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return false;
        }
        data.remove_prefix(static_cast<size_t>(count));
    }
    return true;
}

[[nodiscard]] bool timed_out() noexcept {
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS;
}

} // namespace

std::string SingleInstance::default_name() {
    const char* desktop = std::getenv("WAYLAND_DISPLAY");
    if (desktop == nullptr || *desktop == '\0') {
        desktop = std::getenv("DISPLAY");
    }
    return "koyukiplay-" + std::to_string(::getuid()) + "-" + (desktop != nullptr ? desktop : "");
}

SingleInstance::SingleInstance(std::string_view name) : name_(name) {}

SingleInstance::~SingleInstance() noexcept {
    if (socket_ >= 0) {
        ::close(socket_);
    }
}

SingleInstance::HandOver SingleInstance::hand_over(const std::vector<std::string>& utf8_paths,
                                                   int timeout_ms) const {
    // Before connecting, because the running player does not wait long for the request.
    std::string request(kGreeting);
    for (const std::string& path : utf8_paths) {
        // The running player may have been started in another folder.
        std::error_code failed;
        const std::filesystem::path full = std::filesystem::absolute(path_from_utf8(path), failed);
        request += failed ? path : path_to_utf8(full);
        request += '\0';
    }

    const Socket socket(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
    if (socket.get() < 0) {
        return HandOver::Nobody;
    }
    set_timeout(socket.get(), timeout_ms);
    const Address address(name_);
    if (::connect(socket.get(), address.get(), address.size) != 0) {
        return timed_out() ? HandOver::NoAnswer : HandOver::Nobody;
    }
    if (!is_same_user(socket.get())) {
        return HandOver::Nobody;
    }
    if (!send_all(socket.get(), request)) {
        return timed_out() ? HandOver::NoAnswer : HandOver::Nobody;
    }
    (void)::shutdown(socket.get(), SHUT_WR);

    char answer = 0;
    const ssize_t count = receive(socket.get(), &answer, 1);
    if (count == 1 && answer == kTaken) {
        return HandOver::Taken;
    }
    // A player that quits in the meantime hangs up without an answer.
    return count < 0 && timed_out() ? HandOver::NoAnswer : HandOver::Nobody;
}

bool SingleInstance::listen() {
    if (socket_ >= 0) {
        return true;
    }
    Socket socket(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
    const Address address(name_);
    if (socket.get() < 0 || ::bind(socket.get(), address.get(), address.size) != 0 ||
        ::listen(socket.get(), 16) != 0) {
        return false;
    }
    socket_ = socket.release();
    return true;
}

std::optional<std::vector<std::string>> SingleInstance::take_request() {
    if (socket_ < 0) {
        return std::nullopt;
    }
    const Socket peer(::accept4(socket_, nullptr, nullptr, SOCK_CLOEXEC));
    if (peer.get() < 0 || !is_same_user(peer.get())) {
        return std::nullopt;
    }
    set_timeout(peer.get(), kReadTimeoutMs);

    std::string request;
    std::array<char, 4096> buffer{};
    for (;;) {
        const ssize_t count = receive(peer.get(), buffer.data(), buffer.size());
        if (count == 0) {
            break;
        }
        if (count < 0 || request.size() > kMaxRequestBytes) {
            return std::nullopt;
        }
        request.append(buffer.data(), static_cast<size_t>(count));
    }
    // Without the zero at the end, the other side died in the middle of a path.
    if (!request.starts_with(kGreeting) || request.back() != '\0') {
        return std::nullopt;
    }
    std::vector<std::string> paths;
    for (size_t at = kGreeting.size(); at < request.size();) {
        const size_t end = request.find('\0', at);
        paths.push_back(request.substr(at, end - at));
        at = end + 1;
    }
    if (!send_all(peer.get(), {&kTaken, 1})) {
        return std::nullopt; // The other side gave up waiting and opens the files itself.
    }
    return paths;
}

#elif !defined(_WIN32) // See single_instance_windows.cpp

std::string SingleInstance::default_name() {
    return {};
}

SingleInstance::SingleInstance(std::string_view name) : name_(name) {}

SingleInstance::~SingleInstance() noexcept = default;

SingleInstance::HandOver SingleInstance::hand_over(const std::vector<std::string>& /*utf8_paths*/,
                                                   int /*timeout_ms*/) const {
    return HandOver::Nobody;
}

bool SingleInstance::listen() {
    return socket_ >= 0;
}

std::optional<std::vector<std::string>> SingleInstance::take_request() {
    return std::nullopt;
}

#endif

} // namespace koyuki::app
