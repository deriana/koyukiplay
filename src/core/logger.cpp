#include "core/logger.hpp"

#include <atomic>
#include <cstdio>
#include <mutex>

namespace koyuki::core {

namespace {

std::atomic<LogLevel> g_min_level{LogLevel::Info};
std::atomic<LogSink> g_custom_sink{nullptr};
std::mutex g_stderr_mutex;

[[nodiscard]] const char* level_name(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::Trace:
            return "TRACE";
        case LogLevel::Debug:
            return "DEBUG";
        case LogLevel::Info:
            return "INFO";
        case LogLevel::Warn:
            return "WARN";
        case LogLevel::Error:
            return "ERROR";
        case LogLevel::Off:
            return "OFF";
    }
    return "UNKNOWN";
}

} // namespace

void Logger::set_level(LogLevel level) noexcept {
    g_min_level.store(level, std::memory_order_release);
}

LogLevel Logger::level() noexcept {
    return g_min_level.load(std::memory_order_acquire);
}

void Logger::set_sink(LogSink sink) noexcept {
    g_custom_sink.store(sink, std::memory_order_release);
}

void Logger::log(LogLevel level, std::string_view tag, std::string_view message) noexcept {
    const LogLevel min_level = g_min_level.load(std::memory_order_acquire);
    if (level == LogLevel::Off || level < min_level) {
        return;
    }

    if (const LogSink sink = g_custom_sink.load(std::memory_order_acquire); sink != nullptr) {
        sink(level, tag, message);
        return;
    }

    std::scoped_lock lock(g_stderr_mutex);
    std::fprintf(stderr,
                 "[%s] [%.*s] %.*s\n",
                 level_name(level),
                 static_cast<int>(tag.size()),
                 tag.data(),
                 static_cast<int>(message.size()),
                 message.data());
}

} // namespace koyuki::core
