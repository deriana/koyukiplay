#pragma once

#include <SDL3/SDL_video.h>

#include <memory>
#include <string>
#include <vector>

namespace koyuki::app {

// The file picker of the operating system. It runs on its own while the video plays on.
class FileDialog {
public:
    enum class Kind { Media, MoreMedia, Subtitle, Folder };

    struct Result {
        Kind kind{Kind::Media};
        std::vector<std::string> utf8_paths{}; // Empty when nothing has been picked
    };

    FileDialog();

    // Does nothing while a dialog is still open.
    void open(Kind kind, SDL_Window* parent, const std::string& start_folder);
    // The files picked since the last call.
    [[nodiscard]] Result take_result();

private:
    struct Mailbox;
    // Shared with the dialog, which may answer from another thread and after this is gone.
    std::shared_ptr<Mailbox> mailbox_;
};

} // namespace koyuki::app
