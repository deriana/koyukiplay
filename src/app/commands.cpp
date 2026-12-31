#include "app/commands.hpp"

#include <array>

namespace koyuki::app {

namespace {

// Same order as Command.
constexpr std::array<CommandInfo, kKeyCommandCount> kCommands = {{
    {"open_file", "Open file...", "Ctrl+O", false},
    {"play_pause", "Play / pause", "Space", false},
    {"stop", "Stop", "", false},
    {"previous_file", "Previous file", "Ctrl+Shift+Left", false},
    {"next_file", "Next file", "Ctrl+Shift+Right", false},
    {"restart", "Start over", "Home", false},
    {"seek_backward", "Back 10 seconds", "Left", true},
    {"seek_forward", "Forward 10 seconds", "Right", true},
    {"seek_backward_short", "Back 3 seconds", "Shift+Left", true},
    {"seek_forward_short", "Forward 3 seconds", "Shift+Right", true},
    {"seek_backward_long", "Back 1 minute", "Ctrl+Left", true},
    {"seek_forward_long", "Forward 1 minute", "Ctrl+Right", true},
    {"previous_chapter", "Previous chapter", "PageDown", true},
    {"next_chapter", "Next chapter", "PageUp", true},
    {"step_backward", "Previous picture", ",", true},
    {"step_forward", "Next picture", ".", true},
    {"repeat_section", "Repeat a section (A-B)", "B", false},
    {"speed_down", "Slower", "[", true},
    {"speed_up", "Faster", "]", true},
    {"speed_reset", "Normal speed", "\\", false},
    {"volume_up", "Volume up", "Up", true},
    {"volume_down", "Volume down", "Down", true},
    {"mute", "Mute", "M", false},
    {"next_audio_track", "Next audio track", "A", false},
    {"night_mode", "Night mode", "N", false},
    {"voice_clarity", "Clearer voices", "C", false},
    {"equalizer", "Equalizer", "", false},
    {"audio_delay_up", "Sound later", "K", true},
    {"audio_delay_down", "Sound earlier", "J", true},
    {"fullscreen", "Fullscreen", "F", false},
    {"floating", "Floating window", "P", false},
    {"always_on_top", "Always on top", "Ctrl+T", false},
    {"next_upscaler", "Next upscaler", "V", false},
    {"smooth_motion", "Smooth motion", "T", false},
    {"fit_window", "Fit window to video", "Ctrl+1", false},
    {"next_aspect", "Next aspect ratio", "R", false},
    {"zoom_in", "Zoom in", "Ctrl+=", true},
    {"zoom_out", "Zoom out", "Ctrl+-", true},
    {"zoom_reset", "Normal zoom", "Ctrl+0", false},
    {"screenshot", "Take screenshot", "Shift+S", false},
    {"next_subtitle_track", "Next subtitle", "S", false},
    {"open_subtitle", "Load subtitle file...", "Ctrl+Shift+O", false},
    {"subtitle_delay_up", "Subtitles later", "H", true},
    {"subtitle_delay_down", "Subtitles earlier", "G", true},
    {"playlist", "Playlist", "L", false},
    {"repeat", "Repeat", "Ctrl+R", false},
    {"shuffle", "Shuffle", "Ctrl+S", false},
    {"statistics", "Statistics", "I", false},
    {"always_show_controls", "Always show controls", "Ctrl+H", false},
    {"sound", "Sound and equalizer...", "E", false},
    {"settings", "Settings...", "Ctrl+P", false},
    {"show_keys", "Keyboard shortcuts", "F1", false},
    {"about", "About KoyukiPlay", "", false},
    {"quit", "Quit", "Q", false},
}};
static_assert(!kCommands.back().id.empty(), "every command needs a table entry");

} // namespace

const CommandInfo& command_info(Command command) noexcept {
    return kCommands[static_cast<size_t>(command)];
}

} // namespace koyuki::app
