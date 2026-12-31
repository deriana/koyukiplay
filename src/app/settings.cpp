#include "app/settings.hpp"

#include <charconv>
#include <cmath>
#include <type_traits>
#include <unordered_map>

namespace koyuki::app {

namespace {

constexpr std::string_view kKeyPrefix = "key.";

// Calls `f(name, value, lowest, highest)` for every setting except the keys.
template <typename S, typename F> void for_each_setting(S& s, F&& f) {
    f("volume", s.volume, 0.0, PlaybackEngine::kMaxVolume);
    f("muted", s.muted, false, true);
    f("night_mode", s.night_mode, false, true);
    f("voice_clarity", s.voice_clarity, false, true);
    f("equalizer", s.equalizer, false, true);
    static constexpr std::array<std::string_view, dsp::ParametricEqNode::kBandCount> kBands = {
        "eq_31", "eq_62", "eq_125", "eq_250", "eq_500", "eq_1k", "eq_2k", "eq_4k", "eq_8k", "eq_16k"};
    for (size_t i = 0; i < kBands.size(); ++i) {
        f(kBands[i], s.equalizer_gains_db[i], -12.0f, 12.0f);
    }
    f("upscaler", s.upscaler, gpu::ShaderMode::Off, gpu::ShaderMode::AnimeUpscale);
    f("smooth_motion", s.smooth_motion, false, true);
    f("hardware_decoding", s.hardware_decoding, false, true);
    f("always_show_controls", s.always_show_controls, false, true);
    f("show_remaining_time", s.show_remaining_time, false, true);
    f("seek_preview", s.seek_preview, false, true);
    f("screenshot_folder", s.screenshot_folder, std::string{}, std::string{});
    f("screenshot_subtitles", s.screenshot_subtitles, false, true);
    f("repeat", s.repeat, RepeatMode::Off, RepeatMode::One);
    f("shuffle", s.shuffle, false, true);
    f("play_next_file", s.play_next_file, false, true);
    f("resume_playback", s.resume_playback, false, true);
    f("remember_files", s.remember_files, false, true);
    f("load_subtitles", s.load_subtitles, false, true);
    f("window_width", s.window_width, 0, 16384);
    f("window_height", s.window_height, 0, 16384);
    f("window_maximized", s.window_maximized, false, true);
    f("always_on_top", s.always_on_top, false, true);
    f("floating_on_top", s.floating_on_top, false, true);
    f("floating_width", s.floating_width, 0, 16384);
}

template <typename T> void append_value(std::string& out, const T& value) {
    if constexpr (std::is_same_v<T, std::string>) {
        out += value;
    } else if constexpr (std::is_same_v<T, bool>) {
        out += value ? '1' : '0';
    } else if constexpr (std::is_enum_v<T>) {
        out += std::to_string(static_cast<int>(value));
    } else {
        char buffer[64];
        const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
        out.append(buffer, result.ptr);
    }
}

template <typename T> void read_value(std::string_view text, T& value, T lowest, T highest) {
    if constexpr (std::is_same_v<T, std::string>) {
        value = text;
    } else if constexpr (std::is_same_v<T, bool> || std::is_enum_v<T>) {
        int number = static_cast<int>(value);
        read_value(text, number, static_cast<int>(lowest), static_cast<int>(highest));
        value = static_cast<T>(number);
    } else {
        T number{};
        const char* end = text.data() + text.size();
        const auto result = std::from_chars(text.data(), end, number);
        // The comparison is false for NaN.
        if (result.ec == std::errc{} && result.ptr == end && number >= lowest &&
            number <= highest) {
            value = number;
        }
    }
}

void append_line(std::string& out, std::string_view name, std::string_view value) {
    out.append(name).append("=").append(value).append("\n");
}

} // namespace

std::string settings_to_text(const Settings& settings) {
    std::string out;
    for_each_setting(settings,
                     [&out](std::string_view name, const auto& value, const auto&, const auto&) {
                         std::string text;
                         append_value(text, value);
                         append_line(out, name, text);
                     });
    for (size_t i = 0; i < kKeyCommandCount; ++i) {
        const auto command = static_cast<Command>(i);
        const CommandInfo& info = command_info(command);
        const std::string& key = settings.keys.text(command);
        // Only changes are stored, so better defaults of a later version take effect.
        if (settings.keys.chord(command) !=
            chord_from_text(info.default_key).value_or(KeyChord{})) {
            append_line(out, std::string(kKeyPrefix).append(info.id), key);
        }
    }
    return out;
}

Settings settings_from_text(std::string_view text) {
    std::unordered_map<std::string_view, std::string_view> values;
    while (!text.empty()) {
        const size_t line_end = text.find('\n');
        std::string_view line = text.substr(0, line_end);
        text.remove_prefix(line_end == std::string_view::npos ? text.size() : line_end + 1);
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        if (const size_t equals = line.find('='); equals != std::string_view::npos) {
            values.insert_or_assign(line.substr(0, equals), line.substr(equals + 1));
        }
    }

    Settings settings{};
    for_each_setting(settings, [&values](std::string_view name, auto& value, auto lowest, auto highest) {
        if (const auto found = values.find(name); found != values.end()) {
            read_value(found->second, value, lowest, highest);
        }
    });
    for (size_t i = 0; i < kKeyCommandCount; ++i) {
        const auto command = static_cast<Command>(i);
        const std::string name = std::string(kKeyPrefix).append(command_info(command).id);
        if (const auto found = values.find(name); found != values.end()) {
            const auto chord = chord_from_text(found->second);
            if (chord || found->second.empty()) {
                settings.keys.set(command, chord.value_or(KeyChord{}));
            }
        }
    }
    return settings;
}

} // namespace koyuki::app
