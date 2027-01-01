// A second start of the player hands its files to the first.
#include "app/single_instance.hpp"

#include <catch2/catch_test_macros.hpp>

#include "app/utf8_path.hpp"

#if defined(_WIN32) || defined(__linux__)

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <future>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using koyuki::app::SingleInstance;
using HandOver = SingleInstance::HandOver;
using Paths = std::vector<std::string>;

namespace {

// Tests run in parallel, and a real player may be open.
std::string unique_name(const char* test) {
#if defined(_WIN32)
    const auto process = GetCurrentProcessId();
#else
    const auto process = ::getpid();
#endif
    return std::string("koyuki-test-") + test + "-" + std::to_string(process);
}

std::optional<Paths> wait_for_request(SingleInstance& instance) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        if (auto paths = instance.take_request()) {
            return paths;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return std::nullopt;
}

// Sends bytes that the player would not send, and hangs up.
void send_raw(const std::string& name, std::string_view bytes) {
#if defined(_WIN32)
    const HANDLE pipe = CreateFileA(("\\\\.\\pipe\\" + name).c_str(),
                                    GENERIC_READ | GENERIC_WRITE,
                                    0,
                                    nullptr,
                                    OPEN_EXISTING,
                                    0,
                                    nullptr);
    REQUIRE(pipe != INVALID_HANDLE_VALUE);
    DWORD count = 0;
    if (!bytes.empty()) {
        REQUIRE(WriteFile(
            pipe, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr));
    }
    CloseHandle(pipe);
#else
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::copy(name.begin(), name.end(), address.sun_path + 1);
    const auto size = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + name.size());
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    REQUIRE(::connect(fd, reinterpret_cast<const sockaddr*>(&address), size) == 0);
    REQUIRE(::send(fd, bytes.data(), bytes.size(), 0) == static_cast<ssize_t>(bytes.size()));
    ::close(fd);
#endif
}

std::string in_this_folder(const char* utf8_name) {
    return koyuki::app::path_to_utf8(std::filesystem::current_path() /
                                     koyuki::app::path_from_utf8(utf8_name));
}

} // namespace

TEST_CASE("Files reach the running player with their full paths", "[player][instance]") {
    const std::string name = unique_name("paths");
    SingleInstance first(name);
    REQUIRE(first.listen());
    REQUIRE_FALSE(first.take_request());

    Paths many;
    for (int i = 0; i < 5000; ++i) {
        many.push_back(in_this_folder("[Group] \xE9\xAD\x94\xE6\xB3\x95 - ") +
                       std::to_string(i) + ".mkv");
    }
    const std::vector<std::pair<Paths, Paths>> cases = {
        {{}, {}},
        {{in_this_folder("a b.mkv"), "line\nbreak.mkv"},
         {in_this_folder("a b.mkv"), in_this_folder("line\nbreak.mkv")}},
        {many, many},
    };
    for (const auto& [sent, expected] : cases) {
        auto answer = std::async(std::launch::async,
                                 [&] { return SingleInstance(name).hand_over(sent); });
        const auto received = wait_for_request(first);
        REQUIRE(answer.get() == HandOver::Taken);
        REQUIRE(received);
        REQUIRE(*received == expected);
    }
}

TEST_CASE("Only one player runs at a time and the next can follow", "[player][instance]") {
    const std::string name = unique_name("one");
    SingleInstance second(name);
    REQUIRE(second.hand_over({"/a.mkv"}) == HandOver::Nobody);
    {
        SingleInstance first(name);
        REQUIRE(first.listen());
        REQUIRE_FALSE(second.listen());
    }
    REQUIRE(second.hand_over({"/a.mkv"}) == HandOver::Nobody);
    REQUIRE(second.listen());
}

TEST_CASE("A player that hangs or quits does not swallow the files", "[player][instance]") {
    const std::string name = unique_name("hang");
    std::optional<SingleInstance> first(std::in_place, name);
    REQUIRE(first->listen());
    REQUIRE(SingleInstance(name).hand_over({"/a.mkv"}, 100) == HandOver::NoAnswer);
    // Whoever gave up has opened the file itself.
    REQUIRE_FALSE(first->take_request());

    auto answer = std::async(std::launch::async,
                             [&] { return SingleInstance(name).hand_over({"/a.mkv"}); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    first.reset();
    REQUIRE(answer.get() == HandOver::Nobody);
}

TEST_CASE("Broken requests are ignored", "[player][instance]") {
    using namespace std::string_view_literals;
    const std::string name = unique_name("broken");
    SingleInstance first(name);
    REQUIRE(first.listen());
    for (const std::string_view bytes :
         {""sv, "\0"sv, "something else\0"sv, "koyukiplay 1"sv, "koyukiplay 1\0/cut/off"sv}) {
        send_raw(name, bytes);
        REQUIRE_FALSE(first.take_request());
    }
}

#else

TEST_CASE("Every start opens its own window", "[player][instance]") {
    koyuki::app::SingleInstance instance;
    REQUIRE_FALSE(instance.listen());
    REQUIRE(instance.hand_over({"a.mkv"}) == koyuki::app::SingleInstance::HandOver::Nobody);
}

#endif
