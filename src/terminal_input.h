#pragma once

#include "input_queue.h"
#include "keyboard.h"
#include "terminal_types.h"

// All encoder state is accessed under the VT lock.
class TerminalInput {
public:
    ~TerminalInput();
    bool initialize();
    bool focused() const { return focused_; }
    bool setFocus(bool focused) { return std::exchange(focused_, focused) != focused; }
    bool reportsFocus() const { return focusReporting_; }
    bool setReporting(bool enabled) {
        return !std::exchange(focusReporting_, enabled) && enabled && focused_;
    }

    struct KeyBytes {
        InputQueue::Priority priority = InputQueue::Priority::Normal;
        std::string_view single;
        std::string repeated;
    };
    PasteResult key(GhosttyTerminal vt, GhosttyKey key, GhosttyMods mods, GhosttyKeyAction action,
                    std::string_view text, uint32_t baseCodepoint, unsigned repeat, GhosttyKeyEventWin32 win32,
                    KeyBytes& output);
    std::optional<std::string_view> mouse(GhosttyTerminal vt, TerminalSize grid, GhosttyMouseAction action,
                                          GhosttyMouseButton button, GhosttyMods mods, float x, float y, bool held);
    PasteResult paste(GhosttyTerminal vt, const GhosttyPaste& paste, std::string& encoded);
    bool capturePaste(std::string_view chunk);

private:
    SessionKeyboard keyboard_;
    GhosttyMouseEncoder mouseEncoder_{};
    GhosttyMouseEvent mouseEvent_{};
    uint8_t mouseBytes_[128]{};
    bool focused_ = false, focusReporting_ = false;
    std::string* pasteBuffer_ = nullptr;
    bool pasteOverflow_ = false;
};
