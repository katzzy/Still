#include "keyboard.h"

SessionKeyboard::~SessionKeyboard() {
    if (event_) ghostty_key_event_free(event_);
    if (encoder_) ghostty_key_encoder_free(encoder_);
}

bool SessionKeyboard::initialize() {
    return ghostty_key_encoder_new(nullptr, &encoder_) == GHOSTTY_SUCCESS &&
           ghostty_key_event_new(nullptr, &event_) == GHOSTTY_SUCCESS;
}

std::optional<std::string_view> SessionKeyboard::encode(GhosttyTerminal terminal, GhosttyKey key, GhosttyMods mods,
        GhosttyKeyAction action, std::string_view text, uint32_t baseCodepoint, GhosttyKeyEventWin32 win32) {
    GhosttyTerminalModeConfig mode{GHOSTTY_MODE_WIN32_INPUT, false};
    if (ghostty_terminal_get(terminal, GHOSTTY_TERMINAL_DATA_MODE, &mode) != GHOSTTY_SUCCESS ||
        ghostty_key_encoder_set_from_terminal(encoder_, terminal) != GHOSTTY_SUCCESS ||
        ghostty_key_encoder_set(encoder_, GHOSTTY_KEY_ENCODER_OPT_WIN32_INPUT, &mode.value) != GHOSTTY_SUCCESS ||
        ghostty_key_event_set_win32(event_, win32) != GHOSTTY_SUCCESS) return std::nullopt;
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
