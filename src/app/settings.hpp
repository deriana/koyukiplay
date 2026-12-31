#pragma once

#include "app/key_map.hpp"
#include "app/playback_engine.hpp"
#include "app/playlist.hpp"
#include "gpu/vulkan_renderer.hpp"

#include <array>
#include <string>
#include <string_view>

namespace koyuki::app {

// What the player remembers between runs.
struct Settings {
    double volume{1.0};
    bool muted{false};
    bool night_mode{false};
    bool voice_clarity{false};
    bool equalizer{false};
    std::array<float, dsp::ParametricEqNode::kBandCount> equalizer_gains_db{};

    gpu::ShaderMode upscaler{gpu::ShaderMode::Off};
    bool smooth_motion{false};
    bool hardware_decoding{true};

    bool always_show_controls{false};
    bool show_remaining_time{false};
    bool seek_preview{true}; // Small pictures above the seek bar
    std::string screenshot_folder{}; // Empty for the folder KoyukiPlay among the pictures
    bool screenshot_subtitles{true};
    RepeatMode repeat{RepeatMode::Off};
    bool shuffle{false};
    bool play_next_file{true};
    bool resume_playback{true};
    bool remember_files{true};
    bool load_subtitles{true}; // Files next to the video with the same name

    // Size of the window while not maximized or fullscreen; 0 until it has been closed once.
    int window_width{0};
    int window_height{0};
    bool window_maximized{false};
    bool always_on_top{false};
    bool floating_on_top{true}; // The same for the floating window
    int floating_width{0};      // 0 until it has been used once

    KeyMap keys{};
};

[[nodiscard]] std::string settings_to_text(const Settings& settings);
// Lines that are damaged, unknown or out of range leave the default in place.
[[nodiscard]] Settings settings_from_text(std::string_view text);

} // namespace koyuki::app
