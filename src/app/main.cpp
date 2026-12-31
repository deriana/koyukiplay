#include "app/file_types.hpp"
#include "app/player_app.hpp"
#include "app/single_instance.hpp"
#include "app/utf8_path.hpp"

#include <SDL3/SDL.h>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <shellapi.h>
#endif

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {

constexpr const char* kUsage = "Usage: koyukiplay [--sw] [file or folder]...\n"
                               "  --sw    Decode on the CPU instead of the graphics card,\n"
                               "          in a window of its own\n"
                               "  --new-window\n"
                               "          Open another window instead of using the one that is open\n"
                               "  --register, --unregister\n"
                               "          Add to or remove from \"Open with\" on Windows, and exit\n";

// Command line arguments in UTF-8. On Windows argv has already been converted to the ANSI code
// page, which turns every character outside it into '?'.
[[nodiscard]] std::vector<std::string> utf8_arguments(int argc, char** argv) {
    std::vector<std::string> args;
#if defined(_WIN32)
    int wide_argc = 0;
    if (wchar_t** wide_argv = CommandLineToArgvW(GetCommandLineW(), &wide_argc);
        wide_argv != nullptr) {
        for (int i = 1; i < wide_argc; ++i) {
            const int size =
                WideCharToMultiByte(CP_UTF8, 0, wide_argv[i], -1, nullptr, 0, nullptr, nullptr);
            std::string arg(static_cast<size_t>(std::max(size, 1)), '\0');
            (void)WideCharToMultiByte(
                CP_UTF8, 0, wide_argv[i], -1, arg.data(), size, nullptr, nullptr);
            arg.pop_back(); // The terminator is part of `size`.
            args.push_back(std::move(arg));
        }
        LocalFree(static_cast<HLOCAL>(wide_argv));
        return args;
    }
#endif
    for (int i = 1; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }
    return args;
}

// A windowed program gets no console of its own. When started from a terminal, write there;
// output that is already redirected to a file or pipe is left alone.
void connect_terminal_output() {
#if defined(_WIN32)
    const auto redirected = [](DWORD id) {
        const HANDLE handle = GetStdHandle(id);
        return handle != nullptr && handle != INVALID_HANDLE_VALUE;
    };
    const bool out = redirected(STD_OUTPUT_HANDLE);
    const bool err = redirected(STD_ERROR_HANDLE);
    if ((out && err) || AttachConsole(ATTACH_PARENT_PROCESS) == 0) {
        return;
    }
    std::FILE* stream = nullptr;
    if (!out) {
        (void)freopen_s(&stream, "CONOUT$", "w", stdout);
    }
    if (!err) {
        (void)freopen_s(&stream, "CONOUT$", "w", stderr);
    }
#endif
}

// Where the settings are kept, for example %APPDATA%\KoyukiPlay.
[[nodiscard]] std::filesystem::path default_config_dir() {
    char* folder = SDL_GetPrefPath(nullptr, "KoyukiPlay");
    if (folder == nullptr) {
        return {};
    }
    std::filesystem::path path = koyuki::app::path_from_utf8(folder);
    SDL_free(folder);
    return path;
}

} // namespace

int main(int argc, char** argv) {
    connect_terminal_output();

    koyuki::app::PlayerAppConfig config{};
    std::vector<std::string> media_paths;
    bool new_window = false;
    for (const std::string& arg : utf8_arguments(argc, argv)) {
        if (arg == "--sw") {
            config.force_software_decode = true;
            new_window = true; // The open one keeps decoding the way it does.
        } else if (arg == "--new-window") {
            new_window = true;
        } else if (arg == "--help" || arg == "-h") {
            std::fputs(kUsage, stdout);
            return 0;
        } else if (arg == "--register") {
            return koyuki::app::register_file_types(koyuki::app::current_executable()).is_ok() ? 0
                                                                                               : 1;
        } else if (arg == "--unregister") {
            return koyuki::app::unregister_file_types().is_ok() ? 0 : 1;
        } else {
            media_paths.push_back(arg);
        }
    }

    // Before the app, so that it lets go of the name only once the history has been saved.
    koyuki::app::SingleInstance instance;
    using HandOver = koyuki::app::SingleInstance::HandOver;
    HandOver result = HandOver::Nobody;
    // When two start at once, the one that comes second finds the other in the next round.
    for (int tries = 0; tries < 3; ++tries) {
        if (!new_window) {
            result = instance.hand_over(media_paths);
        }
        if (result == HandOver::Taken) {
            return 0;
        }
        if (instance.listen() || new_window || result == HandOver::NoAnswer) {
            break;
        }
    }
    config.instance = &instance;

    config.config_dir = default_config_dir();
    koyuki::app::PlayerApp app;
    if (auto res = app.initialize(std::move(config)); res.is_err()) {
        const std::string message(res.error().message);
        std::fprintf(stderr, "koyukiplay: %s\n", message.c_str());
        (void)SDL_ShowSimpleMessageBox(
            SDL_MESSAGEBOX_ERROR, "KoyukiPlay", message.c_str(), nullptr);
        return 1;
    }
    if (!media_paths.empty()) {
        app.open_files(media_paths);
    }
    app.run();
    return 0;
}
