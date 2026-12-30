#pragma once

#include "app/commands.hpp"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_keycode.h>

#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace koyuki::app {

// One key together with the modifiers held down.
struct KeyChord {
    SDL_Keycode key{SDLK_UNKNOWN};
    bool ctrl{false};
    bool shift{false};
    bool alt{false};

    bool operator==(const KeyChord&) const = default;
};

[[nodiscard]] KeyChord chord_from_event(const SDL_KeyboardEvent& event) noexcept;
[[nodiscard]] bool is_modifier_key(SDL_Keycode key) noexcept;

// Text such as "Ctrl+Shift+Left". The text of no key is empty.
[[nodiscard]] std::string chord_to_text(const KeyChord& chord);
[[nodiscard]] std::optional<KeyChord> chord_from_text(std::string_view text);

// Which key runs which command. A key runs at most one command.
class KeyMap {
public:
    KeyMap();

    [[nodiscard]] std::optional<Command> find(const KeyChord& chord) const noexcept;
    // Takes the key away from the command that had it. An empty chord removes the key.
    void set(Command command, const KeyChord& chord);
    void reset();

    [[nodiscard]] const KeyChord& chord(Command command) const noexcept {
        return chords_[static_cast<size_t>(command)];
    }
    // For display; empty when the command has no key.
    [[nodiscard]] const std::string& text(Command command) const noexcept {
        return texts_[static_cast<size_t>(command)];
    }

private:
    std::array<KeyChord, kKeyCommandCount> chords_{};
    std::array<std::string, kKeyCommandCount> texts_{};
};

} // namespace koyuki::app
