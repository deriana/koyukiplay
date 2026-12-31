#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace koyuki::app {

// Extensions without the dot, separated by semicolons.
inline constexpr const char* kVideoExtensions =
    "mkv;mp4;webm;avi;mov;m4v;ts;m2ts;mts;mpg;mpeg;vob;wmv;asf;flv;ogv;ogm;3gp;3g2;rm;rmvb;mxf;divx";
inline constexpr const char* kAudioExtensions =
    "mp3;flac;m4a;aac;ogg;oga;opus;wav;wma;ape;wv;tta;ac3;eac3;dts;mka;aiff;aif;alac";
inline constexpr const char* kSubtitleExtensions = "srt;ass;ssa;vtt";

// By extension only; nothing is opened.
[[nodiscard]] bool is_media_file(std::string_view utf8_path);
[[nodiscard]] bool is_subtitle_file(std::string_view utf8_path);

// Order of file names for people: "ep 2" comes before "ep 10", capital letters do not matter.
[[nodiscard]] bool natural_less(std::string_view a, std::string_view b) noexcept;

// True when two names differ only from a number onwards, as in "Show 09.mkv" and "Show 10.mkv".
[[nodiscard]] bool is_same_series(std::string_view a, std::string_view b) noexcept;

// Where the part of `name` starts that tells it from the names before and after it in a list, such
// as the number of an episode. 0 when they have nothing in common.
[[nodiscard]] size_t distinct_part(std::string_view name,
                                   std::string_view previous,
                                   std::string_view next) noexcept;

// The media files next to `utf8_path` and the file itself, sorted by name.
[[nodiscard]] std::vector<std::string> media_files_beside(const std::string& utf8_path);

// Subtitle files in the same folder that carry the name of the video, with or without a language
// behind it: "Show 01.srt", "Show 01.en.ass".
[[nodiscard]] std::vector<std::string> subtitles_beside(const std::string& utf8_path);

// Replaces every folder with the media files in it and drops files that are neither media nor the
// only entry.
[[nodiscard]] std::vector<std::string> expand_folders(const std::vector<std::string>& utf8_paths);

} // namespace koyuki::app
