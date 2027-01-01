#include "app/single_instance.hpp"

#if defined(_WIN32)
#include "app/utf8_path.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <sddl.h>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <system_error>
#include <utility>

namespace koyuki::app {

namespace {

// A request is one message: this line and then each path, all ending in a zero byte. The answer is
// one byte.
constexpr std::string_view kGreeting{"koyukiplay 1\0", 13};
constexpr size_t kMaxRequestBytes = 4 * 1024 * 1024;
constexpr DWORD kPipeBytes = 64 * 1024;
constexpr char kTaken = 1;
// The other side sends everything at once, so this only cuts off one that got stuck.
constexpr DWORD kReadTimeoutMs = 200;

class Handle {
public:
    explicit Handle(HANDLE handle = nullptr) noexcept
        : handle_(handle == INVALID_HANDLE_VALUE ? nullptr : handle) {}
    ~Handle() noexcept {
        if (handle_ != nullptr) {
            CloseHandle(handle_);
        }
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    Handle& operator=(Handle&& other) noexcept {
        std::swap(handle_, other.handle_);
        return *this;
    }

    [[nodiscard]] HANDLE get() const noexcept { return handle_; }
    [[nodiscard]] explicit operator bool() const noexcept { return handle_ != nullptr; }

private:
    HANDLE handle_;
};

struct Transfer {
    DWORD error{ERROR_SUCCESS}; // WAIT_TIMEOUT when the other side did not get to it in time
    size_t bytes{0};
};

// Runs one overlapped read or write and gives up after `timeout_ms`.
template <typename Start>
[[nodiscard]] Transfer transfer(HANDLE pipe, DWORD timeout_ms, Start&& start) noexcept {
    const Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event) {
        return {GetLastError(), 0};
    }
    OVERLAPPED overlapped{};
    overlapped.hEvent = event.get();
    DWORD error = start(&overlapped) ? ERROR_SUCCESS : GetLastError();
    if (error == ERROR_IO_PENDING) {
        DWORD bytes = 0;
        error = GetOverlappedResultEx(pipe, &overlapped, &bytes, timeout_ms, FALSE)
                    ? ERROR_SUCCESS
                    : GetLastError();
        if (error == WAIT_TIMEOUT) {
            (void)CancelIoEx(pipe, &overlapped);
            // Windows may still be writing to the buffer until this returns.
            (void)GetOverlappedResult(pipe, &overlapped, &bytes, TRUE);
        }
    }
    return {error, static_cast<size_t>(overlapped.InternalHigh)};
}

[[nodiscard]] Transfer read(HANDLE pipe, char* data, size_t size, DWORD timeout_ms) noexcept {
    return transfer(pipe, timeout_ms, [&](OVERLAPPED* overlapped) {
        return ReadFile(pipe, data, static_cast<DWORD>(size), nullptr, overlapped) != 0;
    });
}

[[nodiscard]] Transfer write(HANDLE pipe, std::string_view data, DWORD timeout_ms) noexcept {
    return transfer(pipe, timeout_ms, [&](OVERLAPPED* overlapped) {
        return WriteFile(
                   pipe, data.data(), static_cast<DWORD>(data.size()), nullptr, overlapped) != 0;
    });
}

// The user a process runs as, as text. Empty when it cannot be found out.
[[nodiscard]] std::string user_of(HANDLE process) {
    HANDLE opened = nullptr;
    if (OpenProcessToken(process, TOKEN_QUERY, &opened) == 0) {
        return {};
    }
    const Handle token(opened);
    alignas(TOKEN_USER) std::byte buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    DWORD size = 0;
    LPSTR text = nullptr;
    if (GetTokenInformation(token.get(), TokenUser, buffer, sizeof(buffer), &size) == 0 ||
        ConvertSidToStringSidA(reinterpret_cast<const TOKEN_USER*>(buffer)->User.Sid, &text) == 0) {
        return {};
    }
    std::string user(text);
    LocalFree(text);
    return user;
}

[[nodiscard]] std::wstring pipe_path(const std::string& name) {
    return L"\\\\.\\pipe\\" + path_from_utf8(name).wstring();
}

} // namespace

struct SingleInstance::Pipe {
    Handle handle;
    Handle event;
    OVERLAPPED connecting{};
    bool waiting{false}; // Windows writes to `connecting` until somebody has connected.

    ~Pipe() noexcept {
        if (waiting) {
            DWORD ignored = 0;
            (void)CancelIoEx(handle.get(), &connecting);
            (void)GetOverlappedResult(handle.get(), &connecting, &ignored, TRUE);
        }
    }

    void wait_for_next() noexcept {
        (void)DisconnectNamedPipe(handle.get());
        connecting = {};
        connecting.hEvent = event.get();
        waiting = ConnectNamedPipe(handle.get(), &connecting) == 0 &&
                  GetLastError() == ERROR_IO_PENDING;
    }

    [[nodiscard]] bool somebody_connected() noexcept {
        if (waiting && HasOverlappedIoCompleted(&connecting)) {
            waiting = false;
        }
        return !waiting;
    }

    [[nodiscard]] std::optional<std::vector<std::string>> answer() {
        std::string request;
        for (;;) {
            const size_t at = request.size();
            request.resize(at + kPipeBytes);
            const Transfer part =
                read(handle.get(), request.data() + at, kPipeBytes, kReadTimeoutMs);
            request.resize(at + part.bytes);
            if (part.error == ERROR_SUCCESS) {
                break;
            }
            if (part.error != ERROR_MORE_DATA || request.size() > kMaxRequestBytes) {
                return std::nullopt;
            }
        }
        if (!request.starts_with(kGreeting) || request.back() != '\0') {
            return std::nullopt;
        }
        std::vector<std::string> paths;
        for (size_t at = kGreeting.size(); at < request.size();) {
            const size_t end = request.find('\0', at);
            paths.push_back(request.substr(at, end - at));
            at = end + 1;
        }
        if (write(handle.get(), {&kTaken, 1}, kReadTimeoutMs).error != ERROR_SUCCESS) {
            return std::nullopt; // The other side gave up waiting and opens the files itself.
        }
        // Disconnecting throws away what has not been read yet, so let the other side hang up.
        char nothing = 0;
        (void)read(handle.get(), &nothing, 1, kReadTimeoutMs);
        return paths;
    }
};

std::string SingleInstance::default_name() {
    DWORD session = 0;
    (void)ProcessIdToSessionId(GetCurrentProcessId(), &session);
    return "koyukiplay-" + std::to_string(session) + "-" + user_of(GetCurrentProcess());
}

SingleInstance::SingleInstance(std::string_view name) : name_(name) {}

SingleInstance::~SingleInstance() noexcept = default;

SingleInstance::HandOver SingleInstance::hand_over(const std::vector<std::string>& utf8_paths,
                                                   int timeout_ms) const {
    // Before connecting, because the running player does not wait long for the request.
    std::string request(kGreeting);
    for (const std::string& file : utf8_paths) {
        // The running player may have been started in another folder.
        std::error_code failed;
        const std::filesystem::path full = std::filesystem::absolute(path_from_utf8(file), failed);
        request += failed ? file : path_to_utf8(full);
        request += '\0';
    }

    const std::wstring path = pipe_path(name_);
    const auto timeout = static_cast<DWORD>(std::max(timeout_ms, 1));
    const ULONGLONG give_up_at = GetTickCount64() + timeout;
    Handle pipe;
    while (!pipe) {
        // Whoever owns the pipe may see who this is, but not act as this user.
        pipe = Handle(CreateFileW(path.c_str(),
                                  GENERIC_READ | GENERIC_WRITE,
                                  0,
                                  nullptr,
                                  OPEN_EXISTING,
                                  FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT |
                                      SECURITY_IDENTIFICATION,
                                  nullptr));
        if (pipe) {
            break;
        }
        if (GetLastError() != ERROR_PIPE_BUSY) {
            return HandOver::Nobody;
        }
        // Another start is handing over its files right now.
        const ULONGLONG now = GetTickCount64();
        if (now >= give_up_at) {
            return HandOver::NoAnswer;
        }
        (void)WaitNamedPipeW(path.c_str(), static_cast<DWORD>(give_up_at - now));
    }

    // Any user may create a pipe with this name.
    ULONG owner_id = 0;
    if (GetNamedPipeServerProcessId(pipe.get(), &owner_id) == 0) {
        return HandOver::Nobody;
    }
    const Handle owner(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, owner_id));
    if (!owner) {
        return HandOver::Nobody;
    }
    if (const std::string user = user_of(owner.get());
        user.empty() || user != user_of(GetCurrentProcess())) {
        return HandOver::Nobody;
    }

    // Only the program that the user has just started may bring a window to the front.
    (void)AllowSetForegroundWindow(owner_id);

    if (const Transfer sent = write(pipe.get(), request, timeout); sent.error != ERROR_SUCCESS) {
        return sent.error == WAIT_TIMEOUT ? HandOver::NoAnswer : HandOver::Nobody;
    }
    char answer = 0;
    const Transfer received = read(pipe.get(), &answer, 1, timeout);
    if (received.error == ERROR_SUCCESS && received.bytes == 1 && answer == kTaken) {
        return HandOver::Taken;
    }
    // A player that quits in the meantime hangs up without an answer.
    return received.error == WAIT_TIMEOUT ? HandOver::NoAnswer : HandOver::Nobody;
}

bool SingleInstance::listen() {
    if (pipe_) {
        return true;
    }
    auto pipe = std::make_unique<Pipe>();
    // Without security attributes, only this user and administrators may write to it.
    pipe->handle = Handle(CreateNamedPipeW(
        pipe_path(name_).c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS,
        1,
        kPipeBytes,
        kPipeBytes,
        0,
        nullptr));
    pipe->event = Handle(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!pipe->handle || !pipe->event) {
        return false;
    }
    pipe->wait_for_next();
    pipe_ = std::move(pipe);
    return true;
}

std::optional<std::vector<std::string>> SingleInstance::take_request() {
    if (!pipe_ || !pipe_->somebody_connected()) {
        return std::nullopt;
    }
    auto paths = pipe_->answer();
    pipe_->wait_for_next();
    return paths;
}

} // namespace koyuki::app

#endif
