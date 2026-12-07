#include "keyboard.h"

#include <cstdio>

namespace {
constexpr GhosttyMods ChordModifiers = GHOSTTY_MODS_CTRL | GHOSTTY_MODS_SHIFT | GHOSTTY_MODS_ALT | GHOSTTY_MODS_SUPER;

bool modifiedEnter(GhosttyKey key, GhosttyMods chord) {
    return (key == GHOSTTY_KEY_ENTER || key == GHOSTTY_KEY_NUMPAD_ENTER) &&
           (chord == GHOSTTY_MODS_SHIFT || chord == GHOSTTY_MODS_CTRL);
}

std::string_view nativeKey(std::array<char, 128>& buffer, GhosttyKey key, GhosttyMods mods, GhosttyKeyAction action,
                           unsigned repeat) {
    const auto chord = static_cast<GhosttyMods>(mods & ChordModifiers);
    unsigned vk = 0, scan = 0, character = 0;
    unsigned state = (mods & GHOSTTY_MODS_NUM_LOCK ? NUMLOCK_ON : 0) |
                     (mods & GHOSTTY_MODS_CAPS_LOCK ? CAPSLOCK_ON : 0);
    if (modifiedEnter(key, chord)) {
        vk = VK_RETURN;
        scan = 28;
        character = '\r';
        state |= chord == GHOSTTY_MODS_SHIFT ? SHIFT_PRESSED : LEFT_CTRL_PRESSED;
        if (key == GHOSTTY_KEY_NUMPAD_ENTER) state |= ENHANCED_KEY;
    } else if (key == GHOSTTY_KEY_TAB && chord == GHOSTTY_MODS_SHIFT) {
        vk = VK_TAB;
        scan = 15;
        character = '\t';
        state |= SHIFT_PRESSED;
    } else if (key == GHOSTTY_KEY_ESCAPE && !chord) {
        vk = VK_ESCAPE;
        scan = 1;
        character = 27;
    } else if (key == GHOSTTY_KEY_V && chord == (GHOSTTY_MODS_CTRL | GHOSTTY_MODS_ALT)) {
        vk = 'V';
        scan = 47;
        character = 22;
        state |= LEFT_CTRL_PRESSED | LEFT_ALT_PRESSED;
    }
    if (!vk) return {};
    // Microsoft's Win32 input mode, validated against the packaged OpenConsole by the raw-input smoke test.
    const auto length = std::snprintf(buffer.data(), buffer.size(), "\x1b[%u;%u;%u;%u;%u;%u_",
                                     vk, scan, character, unsigned(action != GHOSTTY_KEY_ACTION_RELEASE),
                                     state, repeat);
    return length > 0 && static_cast<size_t>(length) < buffer.size()
        ? std::string_view(buffer.data(), length) : std::string_view{};
}
}

SessionKeyboard::~SessionKeyboard() {
    if (event_) ghostty_key_event_free(event_);
    if (encoder_) ghostty_key_encoder_free(encoder_);
}

bool SessionKeyboard::initialize() {
    return ghostty_key_encoder_new(nullptr, &encoder_) == GHOSTTY_SUCCESS &&
           ghostty_key_event_new(nullptr, &event_) == GHOSTTY_SUCCESS;
}

std::optional<std::string_view> SessionKeyboard::encode(GhosttyTerminal terminal, KeyboardMode mode, bool shiftEnterAsCtrlJ,
    GhosttyKey key, GhosttyMods mods, GhosttyKeyAction action, std::string_view text, uint32_t baseCodepoint,
    unsigned repeat, bool& native) {
    native = false;
    const auto chord = static_cast<GhosttyMods>(mods & ChordModifiers);
    const bool release = action == GHOSTTY_KEY_ACTION_RELEASE;
    if (shiftEnterAsCtrlJ && key == GHOSTTY_KEY_ENTER) {
        if (action == GHOSTTY_KEY_ACTION_PRESS) newlineKeyDown_ = chord == GHOSTTY_MODS_SHIFT;
        if (release && std::exchange(newlineKeyDown_, false)) return std::string_view{};
        if (newlineKeyDown_) return std::string_view("\n");
    }

    GhosttyKittyKeyFlags kitty{};
    const auto queried = ghostty_terminal_get(terminal, GHOSTTY_TERMINAL_DATA_KITTY_KEYBOARD_FLAGS, &kitty);
    if (queried != GHOSTTY_SUCCESS || !kitty) {
        if (mode == KeyboardMode::Native && queried == GHOSTTY_SUCCESS) {
            const auto encoded = nativeKey(buffer_, key, mods, action, repeat);
            if (!encoded.empty()) {
                native = true;
                return encoded;
            }
        } else {
            // Plain VT cannot preserve modified Enter. Sending CR instead could submit the user's input.
            if (modifiedEnter(key, chord)) return std::string_view{};
            if (key == GHOSTTY_KEY_ESCAPE && !chord) return release ? std::string_view{} : std::string_view("\x1b");
            if (key == GHOSTTY_KEY_TAB && chord == GHOSTTY_MODS_SHIFT)
                return release ? std::string_view{} : std::string_view("\x1b[Z");
        }
    }

    ghostty_key_encoder_set_from_terminal(encoder_, terminal);
    ghostty_key_event_set_key(event_, key);
    ghostty_key_event_set_mods(event_, mods);
    ghostty_key_event_set_action(event_, action);
    ghostty_key_event_set_utf8(event_, {reinterpret_cast<const uint8_t*>(text.data()), text.size()});
    if (!baseCodepoint && key >= GHOSTTY_KEY_A && key <= GHOSTTY_KEY_Z) baseCodepoint = 'a' + key - GHOSTTY_KEY_A;
    ghostty_key_event_set_unshifted_codepoint(event_, baseCodepoint);
    size_t written = 0;
    auto* bytes = reinterpret_cast<uint8_t*>(buffer_.data());
    auto result = ghostty_key_encoder_encode(encoder_, event_, bytes, buffer_.size(), &written);
    if (result == GHOSTTY_OUT_OF_SPACE) {
        extra_.resize(written);
        bytes = extra_.data();
        result = ghostty_key_encoder_encode(encoder_, event_, bytes, extra_.size(), &written);
    }
    if (result != GHOSTTY_SUCCESS) return std::nullopt;
    return std::string_view(reinterpret_cast<const char*>(bytes), written);
}
