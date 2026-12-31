#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace koyuki::app {

// Everything the user can ask for. Keys, buttons and menus all end up here.
enum class Command : uint8_t {
    // These need no value and can be given a key. Same order as the table in commands.cpp.
    OpenFile,
    PlayPause,
    Stop,
    PreviousFile,
    NextFile,
    Restart,
    SeekBackward,
    SeekForward,
    SeekBackwardShort,
    SeekForwardShort,
    SeekBackwardLong,
    SeekForwardLong,
    PreviousChapter,
    NextChapter,
    StepBackward,
    StepForward,
    RepeatSection,
    SpeedDown,
    SpeedUp,
    SpeedReset,
    VolumeUp,
    VolumeDown,
    ToggleMute,
    NextAudioTrack,
    ToggleNightMode,
    ToggleVoiceClarity,
    ToggleEqualizer,
    AudioDelayUp,
    AudioDelayDown,
    ToggleFullscreen,
    ToggleFloating,
    ToggleOnTop,
    NextUpscaler,
    ToggleInterpolation,
    FitWindow,
    NextAspect,
    ZoomIn,
    ZoomOut,
    ZoomReset,
    TakeScreenshot,
    NextSubtitleTrack,
    OpenSubtitle,
    SubtitleDelayUp,
    SubtitleDelayDown,
    TogglePlaylist,
    ToggleRepeat,
    ToggleShuffle,
    ToggleStatistics,
    ToggleAlwaysShowControls,
    ShowSound,
    ShowSettings,
    ShowKeys,
    ShowAbout,
    Quit,

    // These carry a value.
    SeekTo,           // number: media time in ns
    Scrub,            // number: media time in ns, while the seek bar is dragged
    EndScrub,
    SetSpeed,         // number
    ChangeVolume,     // number: difference
    SetVolume,        // number
    SetAudioTrack,    // number: track index
    SetSubtitleTrack, // number: track index, -1 for off
    SetUpscaler,      // number: gpu::ShaderMode
    SetAspect,        // number: index in ui::kAspects
    ShowPreview,      // number: time since the start in ns, for the picture above the seek bar
    PickScreenshotFolder,
    SetAudioDelay,    // number: ns
    SetSubtitleDelay, // number: ns
    SetRepeat,        // number: RepeatMode
    ToggleRemainingTime,
    AddFiles,         // Picks files for the end of the playlist
    PlayItem,         // number: index in the playlist
    RemoveItem,       // number: index in the playlist
    OpenPath,         // text: path
    ClearHistory,
    RegisterFileTypes,
    UnregisterFileTypes,
    BeginMovingWindow, // Until the mouse button is released
    ApplySettings,    // The settings were edited in place
};

inline constexpr size_t kKeyCommandCount = static_cast<size_t>(Command::Quit) + 1;

struct CommandInfo {
    std::string_view id;          // In the settings file
    const char* label;            // In menus and the key list
    std::string_view default_key; // Empty for none
    bool repeats;                 // Holding the key down runs it again and again
};

[[nodiscard]] const CommandInfo& command_info(Command command) noexcept;

struct Action {
    Command command{};
    double number{0.0};
    std::string text{};
};

using ActionList = std::vector<Action>;

} // namespace koyuki::app
