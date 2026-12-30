#include "app/key_map.hpp"

#include <SDL3/SDL_keyboard.h>

namespace koyuki::app {

KeyChord chord_from_event(const SDL_KeyboardEvent& event) noexcept {
    KeyChord chord{};
    chord.key = event.key;
    chord.ctrl = (event.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
    chord.shift = (event.mod & SDL_KMOD_SHIFT) != 0;
    chord.alt = (event.mod & SDL_KMOD_ALT) != 0;
    return chord;
}

bool is_modifier_key(SDL_Keycode key) noexcept {
    switch (key) {
        case SDLK_LCTRL:
        case SDLK_RCTRL:
        case SDLK_LSHIFT:
        case SDLK_RSHIFT:
        case SDLK_LALT:
        case SDLK_RALT:
        case SDLK_LGUI:
        case SDLK_RGUI:
        case SDLK_MODE:
        case SDLK_CAPSLOCK:
        case SDLK_NUMLOCKCLEAR:
            return true;
        default:
            return false;
    }
}

std::string chord_to_text(const KeyChord& chord) {
    if (chord.key == SDLK_UNKNOWN) {
        return {};
    }
    std::string text;
    if (chord.ctrl) {
        text += "Ctrl+";
    }
    if (chord.alt) {
        text += "Alt+";
    }
    if (chord.shift) {
        text += "Shift+";
    }
    return text + SDL_GetKeyName(chord.key);
}

std::optional<KeyChord> chord_from_text(std::string_view text) {
    KeyChord chord{};
    for (bool found = true; found;) {
        found = false;
        for (const auto& [prefix, flag] : {std::pair{std::string_view("Ctrl+"), &chord.ctrl},
                                           std::pair{std::string_view("Alt+"), &chord.alt},
                                           std::pair{std::string_view("Shift+"), &chord.shift}}) {
            if (text.starts_with(prefix)) {
                text.remove_prefix(prefix.size());
                *flag = true;
                found = true;
            }
        }
    }
    chord.key = SDL_GetKeyFromName(std::string(text).c_str());
    if (chord.key == SDLK_UNKNOWN) {
        return std::nullopt;
    }
    return chord;
}

KeyMap::KeyMap() {
    reset();
}

std::optional<Command> KeyMap::find(const KeyChord& chord) const noexcept {
    if (chord.key == SDLK_UNKNOWN) {
        return std::nullopt;
    }
    for (size_t i = 0; i < chords_.size(); ++i) {
        if (chords_[i] == chord) {
            return static_cast<Command>(i);
        }
    }
    return std::nullopt;
}

void KeyMap::set(Command command, const KeyChord& chord) {
    if (const auto previous = find(chord)) {
        chords_[static_cast<size_t>(*previous)] = {};
        texts_[static_cast<size_t>(*previous)].clear();
    }
    chords_[static_cast<size_t>(command)] = chord;
    texts_[static_cast<size_t>(command)] = chord_to_text(chord);
}

void KeyMap::reset() {
    chords_ = {};
    texts_ = {};
    for (size_t i = 0; i < kKeyCommandCount; ++i) {
        const auto command = static_cast<Command>(i);
        if (const auto chord = chord_from_text(command_info(command).default_key)) {
            set(command, *chord);
        }
    }
}

} // namespace koyuki::app
