#pragma once

#include <ghostty/vt.h>
#include <array>
#include <optional>
#include <string_view>
#include <vector>

class SessionKeyboard {
public:
    SessionKeyboard() = default;
    ~SessionKeyboard();
    SessionKeyboard(const SessionKeyboard&) = delete;
    SessionKeyboard& operator=(const SessionKeyboard&) = delete;

    bool initialize();
    std::optional<std::string_view> encode(GhosttyTerminal terminal, GhosttyKey key, GhosttyMods mods,
        GhosttyKeyAction action, std::string_view text, uint32_t baseCodepoint, GhosttyKeyEventWin32 win32);

private:
    GhosttyKeyEncoder encoder_{};
    GhosttyKeyEvent event_{};
    std::array<char, 128> buffer_{};
    std::vector<uint8_t> extra_;
};
