#pragma once

#include <cstdint>
#include <string_view>

namespace koyuki::core {

enum class LogLevel : uint8_t {
    Trace = 0,
    Debug = 1,
    Info = 2,
    Warn = 3,
    Error = 4,
    Off = 5,
};

using LogSink = void (*)(LogLevel level, std::string_view tag, std::string_view message) noexcept;

// Cold-path logger only. Never call from the OS audio callback thread or per-frame render loop.
class Logger {
public:
    static void set_level(LogLevel level) noexcept;
    [[nodiscard]] static LogLevel level() noexcept;

    // Pass nullptr to restore the default stderr sink.
    static void set_sink(LogSink sink) noexcept;

    static void log(LogLevel level, std::string_view tag, std::string_view message) noexcept;

    static void trace(std::string_view tag, std::string_view message) noexcept {
        log(LogLevel::Trace, tag, message);
    }
    static void debug(std::string_view tag, std::string_view message) noexcept {
        log(LogLevel::Debug, tag, message);
    }
    static void info(std::string_view tag, std::string_view message) noexcept {
        log(LogLevel::Info, tag, message);
    }
    static void warn(std::string_view tag, std::string_view message) noexcept {
        log(LogLevel::Warn, tag, message);
    }
    static void error(std::string_view tag, std::string_view message) noexcept {
        log(LogLevel::Error, tag, message);
    }
};

} // namespace koyuki::core
