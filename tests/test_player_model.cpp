// Settings, keys, file order and playlist: everything the player decides without a window.
#include "app/file_types.hpp"
#include "app/history.hpp"
#include "app/key_map.hpp"
#include "app/media_files.hpp"
#include "app/playlist.hpp"
#include "app/settings.hpp"
#include "app/text_file.hpp"
#include "app/utf8_path.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace koyuki::app;

namespace {

// A new, empty folder that is removed again.
struct TemporaryFolder {
    std::filesystem::path path;

    explicit TemporaryFolder(const char* name)
        : path(std::filesystem::temp_directory_path() / name) {
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }
    ~TemporaryFolder() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
    TemporaryFolder(const TemporaryFolder&) = delete;
    TemporaryFolder& operator=(const TemporaryFolder&) = delete;

    std::string add(const char* utf8_name) const {
        const std::filesystem::path file = path / path_from_utf8(utf8_name);
        std::ofstream(file) << "x";
        return path_to_utf8(file);
    }
};

} // namespace

TEST_CASE("Every command has its own id and default key", "[player][keys]") {
    std::set<std::string_view> ids;
    std::set<std::string_view> keys;
    const KeyMap map;
    for (size_t i = 0; i < kKeyCommandCount; ++i) {
        const auto command = static_cast<Command>(i);
        const CommandInfo& info = command_info(command);
        INFO(info.id);
        REQUIRE(ids.insert(info.id).second);
        if (!info.default_key.empty()) {
            REQUIRE(keys.insert(info.default_key).second);
            const auto chord = chord_from_text(info.default_key);
            REQUIRE(chord.has_value());
            REQUIRE(map.find(*chord) == command);
            REQUIRE(map.text(command) == info.default_key);
        }
    }
}

TEST_CASE("Keys can be moved between commands", "[player][keys]") {
    KeyMap map;
    const auto space = chord_from_text("Space");
    REQUIRE(space.has_value());
    map.set(Command::Stop, *space);
    REQUIRE(map.find(*space) == Command::Stop);
    REQUIRE(map.text(Command::PlayPause).empty());
    map.set(Command::Stop, {});
    REQUIRE_FALSE(map.find(*space).has_value());

    const auto chord = chord_from_text("Ctrl+Alt+Shift+F5");
    REQUIRE(chord.has_value());
    REQUIRE((chord->ctrl && chord->alt && chord->shift && chord->key == SDLK_F5));
    REQUIRE(chord_to_text(*chord) == "Ctrl+Alt+Shift+F5");
    REQUIRE_FALSE(chord_from_text("Ctrl+Nonsense").has_value());
    REQUIRE_FALSE(chord_from_text("").has_value());
}

TEST_CASE("Settings survive being written and read", "[player][settings]") {
    Settings settings{};
    settings.volume = 0.35;
    settings.muted = true;
    settings.upscaler = koyuki::gpu::ShaderMode::AnimeUpscale;
    settings.repeat = RepeatMode::All;
    settings.window_width = 1234;
    settings.keys.set(Command::Stop, *chord_from_text("Ctrl+S"));
    settings.keys.set(Command::Quit, {});

    const Settings read = settings_from_text(settings_to_text(settings));
    REQUIRE(read.volume == 0.35);
    REQUIRE(read.muted);
    REQUIRE(read.upscaler == koyuki::gpu::ShaderMode::AnimeUpscale);
    REQUIRE(read.repeat == RepeatMode::All);
    REQUIRE(read.window_width == 1234);
    REQUIRE(read.keys.text(Command::Stop) == "Ctrl+S");
    REQUIRE(read.keys.text(Command::Quit).empty());
    REQUIRE(read.keys.text(Command::PlayPause) == "Space");
}

TEST_CASE("Damaged settings fall back to the defaults", "[player][settings]") {
    const Settings read = settings_from_text("volume=nan\r\nmuted=7\nupscaler=-1\nrepeat=\n"
                                             "=\nwindow_width=99999999999\nno line\n"
                                             "night_mode=1\r\nkey.quit=Nonsense\nkey.none=A\n"
                                             "smooth_motion=1x\n\xff\xfe\n");
    REQUIRE(read.volume == 1.0);
    REQUIRE_FALSE(read.muted);
    REQUIRE(read.upscaler == koyuki::gpu::ShaderMode::Off);
    REQUIRE(read.repeat == RepeatMode::Off);
    REQUIRE(read.window_width == 0);
    REQUIRE(read.night_mode);
    REQUIRE_FALSE(read.smooth_motion);
    REQUIRE(read.keys.text(Command::Quit) == "Q");
}

TEST_CASE("Text files are replaced as a whole", "[player][settings]") {
    const TemporaryFolder folder("koyuki_text_file");
    const auto path = folder.path / path_from_utf8("設定.txt");
    REQUIRE_FALSE(read_text_file(path, 100).has_value());
    REQUIRE(write_text_file(path, "one"));
    REQUIRE(write_text_file(path, "two\n"));
    REQUIRE(read_text_file(path, 100) == "two\n");
    REQUIRE_FALSE(read_text_file(path, 3).has_value());
    REQUIRE_FALSE(write_text_file(folder.path / "missing" / "file.txt", "x"));
}

TEST_CASE("Files are listed the way people count", "[player][files]") {
    REQUIRE(natural_less("ep 2.mkv", "ep 10.mkv"));
    REQUIRE_FALSE(natural_less("ep 10.mkv", "ep 2.mkv"));
    REQUIRE(natural_less("Show 009.mkv", "show 10.mkv"));
    REQUIRE(natural_less("a.mkv", "B.mkv"));
    REQUIRE(natural_less("ep 1.mkv", "ep 1b.mkv"));
    REQUIRE_FALSE(natural_less("same", "same"));
    REQUIRE(natural_less("1", "01") != natural_less("01", "1"));

    using koyuki::app::distinct_part;
    REQUIRE(distinct_part("[A] Show BD - 07.mkv", "[A] Show BD - 06.mkv", "[A] Show BD - 08.mkv") == 14);
    REQUIRE(distinct_part("Show - 12 END.mkv", "Show - 11.mkv", "Show NCED.mkv") == 7);
    REQUIRE(distinct_part("Show 1.mkv", "", "Show 10.mkv") == 5);
    REQUIRE(distinct_part("Show NCED BD.mkv", "Show - 12.mkv", "Show NCOP BD.mkv") == 5);
    REQUIRE(distinct_part("\xE9\x9B\xAA\xE3\x81\xAE.mkv", "\xE9\x9B\xAA\xE3\x81\xAF.mkv", "") == 3);
    REQUIRE(distinct_part("Film.mkv", "", "") == 0);
    REQUIRE(distinct_part("Other.mkv", "Film.mkv", "Show.mkv") == 0);
    REQUIRE(distinct_part("", "Film.mkv", "Film.mkv") == 0);

    REQUIRE(is_same_series("Show - 09.mkv", "Show - 10.mkv"));
    REQUIRE(is_same_series("ep1.mkv", "ep10.mkv"));
    REQUIRE(is_same_series("雪の日 第1話.mkv", "雪の日 第2話.mkv"));
    REQUIRE_FALSE(is_same_series("Film A.mkv", "Film B.mkv"));
    REQUIRE_FALSE(is_same_series("same.mkv", "same.mkv"));

    REQUIRE(is_media_file("C:\\a.b\\Clip.MKV"));
    REQUIRE_FALSE(is_media_file("C:\\a.mkv\\file"));
    REQUIRE_FALSE(is_media_file("notes.txt"));
    REQUIRE(is_subtitle_file("x.Srt"));
}

TEST_CASE("A single file brings its folder along", "[player][files]") {
    const TemporaryFolder folder("koyuki_folder_list");
    (void)folder.add("雪の日 10.mkv");
    const std::string second = folder.add("雪の日 2.mkv");
    (void)folder.add("雪の日 1.mkv");
    (void)folder.add("cover.jpg");
    std::filesystem::create_directory(folder.path / "folder.mkv");

    const auto files = media_files_beside(second);
    REQUIRE(files.size() == 3);
    REQUIRE(files[1] == second);
    REQUIRE(utf8_filename(files[2]) == "雪の日 10.mkv");

    // A file with an unknown extension can still be played.
    const std::string odd = folder.add("odd.bin");
    const auto with_odd = media_files_beside(odd);
    REQUIRE(std::count(with_odd.begin(), with_odd.end(), odd) == 1);

    REQUIRE(expand_folders({path_to_utf8(folder.path)}).size() == 3);
    REQUIRE(expand_folders({odd}).size() == 1);
    REQUIRE(expand_folders({odd, second}).size() == 1);
    REQUIRE(media_files_beside(path_to_utf8(folder.path / "gone" / "x.mkv")).size() == 1);
}

TEST_CASE("The playlist knows what comes next", "[player][playlist]") {
    Playlist list;
    REQUIRE_FALSE(list.next(RepeatMode::All).has_value());
    REQUIRE_FALSE(list.after_end(RepeatMode::One).has_value());

    list.assign({"Show 1.mkv", "Show 2.mkv", "Trailer.mkv"}, 0, false);
    REQUIRE(list.next(RepeatMode::Off) == 1U);
    REQUIRE_FALSE(list.previous(RepeatMode::Off).has_value());
    REQUIRE(list.previous(RepeatMode::All) == 2U);
    REQUIRE(list.after_end(RepeatMode::Off) == 1U);
    REQUIRE(list.after_end(RepeatMode::One) == 0U);
    list.set_current(1);
    // The rest of the folder has nothing to do with this series, so playback stops here.
    REQUIRE(list.next(RepeatMode::Off) == 2U);
    REQUIRE_FALSE(list.after_end(RepeatMode::Off).has_value());

    list.assign({"b.mkv", "a.mkv"}, 0, true);
    REQUIRE(list.after_end(RepeatMode::Off) == 1U);
    list.set_current(1);
    REQUIRE_FALSE(list.after_end(RepeatMode::Off).has_value());
    REQUIRE(list.after_end(RepeatMode::All) == 0U);

    list.append({"c.mkv", "d.mkv"});
    list.remove(0);
    REQUIRE(list.current() == 0U);
    REQUIRE(list.items().size() == 3);
    list.remove(0);
    REQUIRE_FALSE(list.current().has_value());
    REQUIRE(list.next(RepeatMode::Off) == 0U);
}

TEST_CASE("Shuffle plays every file once", "[player][playlist]") {
    std::vector<std::string> files;
    for (int i = 0; i < 20; ++i) {
        files.push_back(std::to_string(i) + ".mkv");
    }
    Playlist list;
    list.assign(files, 7, true);
    list.set_shuffle(true);
    std::set<size_t> seen{7};
    while (const auto next = list.next(RepeatMode::Off)) {
        REQUIRE(seen.insert(*next).second);
        list.set_current(*next);
    }
    REQUIRE(seen.size() == files.size());
    list.remove(3);
    list.set_shuffle(false);
    list.set_current(3);
    REQUIRE(list.next(RepeatMode::Off) == 4U);
}

TEST_CASE("Subtitles are found next to their video", "[player][files]") {
    const TemporaryFolder folder("koyuki_subtitles_beside");
    const std::string video = folder.add("雪 01.mkv");
    (void)folder.add("雪 01.srt");
    (void)folder.add("雪 01.en.ass");
    (void)folder.add("雪 011.srt");
    (void)folder.add("雪 02.srt");
    (void)folder.add("雪 01.txt");
    const auto found = subtitles_beside(video);
    REQUIRE(found.size() == 2);
    REQUIRE(std::all_of(found.begin(), found.end(), [](const std::string& path) {
        return utf8_filename(path).starts_with("雪 01.");
    }));
    REQUIRE(subtitles_beside(path_to_utf8(folder.path / "gone" / "x.mkv")).empty());
}

TEST_CASE("Files continue where they were left, but not at their ends", "[player][history]") {
    constexpr int64_t kSec = 1'000'000'000LL;
    constexpr int64_t kEpisode = 24 * 60 * kSec;
    REQUIRE(resume_position_ns(29 * kSec, kEpisode) == 0);
    REQUIRE(resume_position_ns(600 * kSec, kEpisode) == 600 * kSec);
    REQUIRE(resume_position_ns(kEpisode - 60 * kSec, kEpisode) == 0);
    REQUIRE(resume_position_ns(600 * kSec, 0) == 0);

#if defined(_WIN32)
    const std::string long_path = "C:\\雪\\a.mkv";
#else
    const std::string long_path = "/雪/a.mkv";
#endif
    History history;
    history.remember(long_path, 100 * kSec, kEpisode);
    history.remember("b.mkv", 200 * kSec, kEpisode);
    history.remember(long_path, 300 * kSec, kEpisode);
    history.remember("two\nlines.mkv", 300 * kSec, kEpisode);
    REQUIRE(history.entries().size() == 2);
    REQUIRE(history.entries()[0].name == "a.mkv");

    const History read = History::from_text(history.to_text());
    REQUIRE(read.entries().size() == 2);
    REQUIRE(read.position_ns(long_path) == 300 * kSec);
    REQUIRE(read.position_ns("b.mkv") == 200 * kSec);
    REQUIRE(read.position_ns("unknown") == 0);

    const History damaged =
        History::from_text("no tab\n\t\n-5\tx\n12x\ty\n99999999999999999999\tz\n5\t\n7\tok.mkv\r\n");
    REQUIRE(damaged.entries().size() == 1);
    REQUIRE(damaged.position_ns("ok.mkv") == 7'000'000);

    for (int i = 0; i < 300; ++i) {
        history.remember(std::to_string(i), 0, kEpisode);
    }
    REQUIRE(history.entries().size() == History::kMaxEntries);
    REQUIRE(history.entries()[0].path == "299");
}

#if defined(_WIN32)
TEST_CASE("Open with is registered and removed without a trace", "[player][registry]") {
    // Not the place Windows looks at, so nothing changes for the user.
    const std::wstring root = L"Software\\KoyukiPlayTest";
    const auto value = [&root](const wchar_t* key, const wchar_t* name) {
        std::wstring text(1024, L'\0');
        auto size = static_cast<DWORD>(text.size() * sizeof(wchar_t));
        const LSTATUS status = RegGetValueW(HKEY_CURRENT_USER,
                                            (root + key).c_str(),
                                            name,
                                            RRF_RT_REG_SZ,
                                            nullptr,
                                            text.data(),
                                            &size);
        text.resize(status == ERROR_SUCCESS ? size / sizeof(wchar_t) - 1 : 0);
        return std::pair(status == ERROR_SUCCESS, text);
    };
    (void)RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str());
    // Another program that is already listed for the same type
    const wchar_t* shared = L"\\Classes\\.mkv\\OpenWithProgids";
    (void)RegSetKeyValueW(
        HKEY_CURRENT_USER, (root + shared).c_str(), L"Other.Player", REG_SZ, L"", sizeof(wchar_t));

    const std::filesystem::path executable = current_executable();
    REQUIRE(std::filesystem::exists(executable));
    REQUIRE(register_file_types(executable, root).is_ok());
    const std::wstring command = L"\"" + executable.wstring() + L"\" \"%1\"";
    REQUIRE(value(L"\\Classes\\KoyukiPlay.Media\\shell\\open\\command", nullptr).second == command);
    REQUIRE(value(shared, L"KoyukiPlay.Media").first);
    REQUIRE(value(L"\\Classes\\.flac\\OpenWithProgids", L"KoyukiPlay.Media").first);
    REQUIRE(value(L"\\RegisteredApplications", L"KoyukiPlay").second ==
            root + L"\\KoyukiPlay\\Capabilities");

    REQUIRE(unregister_file_types(root).is_ok());
    REQUIRE_FALSE(value(L"\\Classes\\KoyukiPlay.Media\\shell\\open\\command", nullptr).first);
    REQUIRE_FALSE(value(shared, L"KoyukiPlay.Media").first);
    REQUIRE(value(shared, L"Other.Player").first);
    REQUIRE_FALSE(value(L"\\RegisteredApplications", L"KoyukiPlay").first);
    REQUIRE_FALSE(value(L"\\KoyukiPlay\\Capabilities", L"ApplicationName").first);
    HKEY own = nullptr;
    REQUIRE(RegOpenKeyExW(HKEY_CURRENT_USER, (root + L"\\KoyukiPlay").c_str(), 0, KEY_READ, &own) ==
            ERROR_FILE_NOT_FOUND);

    (void)RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str());
    (void)RegDeleteKeyW(HKEY_CURRENT_USER, root.c_str());
}
#endif
