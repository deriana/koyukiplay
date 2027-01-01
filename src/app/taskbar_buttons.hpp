#pragma once

#include "app/commands.hpp"

#include <memory>
#include <vector>

struct SDL_Window;

namespace koyuki::app {

// The buttons below the small picture of the window that Windows shows when the mouse rests on the
// taskbar: previous file, play or pause, next file. Does nothing on other systems.
class TaskbarButtons {
public:
    struct State {
        bool playing{false};
        bool can_play{false};
        bool can_go_back{false};
        bool can_go_on{false};

        bool operator==(const State&) const = default;
    };
    // Windows names a clicked button by this number plus its place from the left.
    static constexpr unsigned kFirstButtonId = 0x4B01;

    TaskbarButtons() noexcept;
    ~TaskbarButtons() noexcept;
    TaskbarButtons(const TaskbarButtons&) = delete;
    TaskbarButtons& operator=(const TaskbarButtons&) = delete;

    // Call before the window is shown for the first time, and destroy this before the window.
    void attach(SDL_Window* window);
    // Costs nothing while the state stays the same.
    void update(const State& state) noexcept;
    // What was clicked since the last call.
    [[nodiscard]] std::vector<Command> take_clicks() noexcept;
    // The taskbar has accepted the buttons.
    [[nodiscard]] bool visible() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace koyuki::app
