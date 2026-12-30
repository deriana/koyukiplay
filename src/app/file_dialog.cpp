#include "app/file_dialog.hpp"

#include "app/media_files.hpp"
#include "core/logger.hpp"

#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_events.h>

#include <array>
#include <mutex>
#include <utility>

namespace koyuki::app {

struct FileDialog::Mailbox {
    std::mutex mutex{};
    bool open{false};
    Result result{};
};

FileDialog::FileDialog() : mailbox_(std::make_shared<Mailbox>()) {}

void FileDialog::open(Kind kind, SDL_Window* parent, const std::string& start_folder) {
    {
        const std::scoped_lock lock(mailbox_->mutex);
        if (mailbox_->open) {
            return;
        }
        mailbox_->open = true;
        mailbox_->result = {kind, {}};
    }

    static const std::string all_media =
        std::string(kVideoExtensions).append(";").append(kAudioExtensions);
    static const std::array<SDL_DialogFileFilter, 4> media_filters = {{
        {"Video and audio", all_media.c_str()},
        {"Video", kVideoExtensions},
        {"Audio", kAudioExtensions},
        {"All files", "*"},
    }};
    static const std::array<SDL_DialogFileFilter, 2> subtitle_filters = {{
        {"Subtitles", kSubtitleExtensions},
        {"All files", "*"},
    }};

    const auto answer = [](void* user_data, const char* const* files, int /*filter*/) {
        const std::unique_ptr<std::shared_ptr<Mailbox>> owner(
            static_cast<std::shared_ptr<Mailbox>*>(user_data));
        if (files == nullptr) {
            core::Logger::warn("app", SDL_GetError());
        }
        {
            Mailbox& mailbox = **owner;
            const std::scoped_lock lock(mailbox.mutex);
            mailbox.open = false;
            for (; files != nullptr && *files != nullptr; ++files) {
                mailbox.result.utf8_paths.emplace_back(*files);
            }
        }
        // The main loop may be asleep, waiting for input.
        SDL_Event wake{};
        wake.type = SDL_EVENT_USER;
        SDL_PushEvent(&wake);
    };
    if (kind == Kind::Folder) {
        SDL_ShowOpenFolderDialog(
            answer,
            new std::shared_ptr<Mailbox>(mailbox_),
            parent,
            start_folder.empty() ? nullptr : start_folder.c_str(),
            false);
        return;
    }
    const bool media = kind != Kind::Subtitle;
    SDL_ShowOpenFileDialog(answer,
                           new std::shared_ptr<Mailbox>(mailbox_),
                           parent,
                           media ? media_filters.data() : subtitle_filters.data(),
                           static_cast<int>(media ? media_filters.size() : subtitle_filters.size()),
                           start_folder.empty() ? nullptr : start_folder.c_str(),
                           media);
}

FileDialog::Result FileDialog::take_result() {
    const std::scoped_lock lock(mailbox_->mutex);
    if (mailbox_->open) {
        return {};
    }
    return std::exchange(mailbox_->result, {});
}

} // namespace koyuki::app
