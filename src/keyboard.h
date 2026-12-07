#pragma once

#include "config.h"
#include <ghostty/vt.h>
#include <array>

class SessionKeyboard {
public:
    SessionKeyboard() = default;
    ~SessionKeyboard();
    SessionKeyboard(const SessionKeyboard&) = delete;
    SessionKeyboard& operator=(const SessionKeyboard&) = delete;

    bool initialize();
    std::optional<std::string_view> encode(GhosttyTerminal terminal, KeyboardMode mode, bool shiftEnterAsCtrlJ,
        GhosttyKey key, GhosttyMods mods, GhosttyKeyAction action, std::string_view text, uint32_t baseCodepoint,
        unsigned repeat, bool& native);

private:
    GhosttyKeyEncoder encoder_{};
    GhosttyKeyEvent event_{};
    bool newlineKeyDown_ = false;
    std::array<char, 128> buffer_{};
    std::vector<uint8_t> extra_;
};
