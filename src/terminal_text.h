#pragma once

#include "terminal_types.h"
#include <ghostty/vt.h>
#include <optional>
#include <string>

// These handles are bound to the live VT. Detach pins before replacing it.
enum class CopyShape { None, Character, Line, Rectangle };

class TerminalSelection {
public:
    bool initialize();
    void release(GhosttyTerminal vt);
    void detach(GhosttyTerminal vt);
    void select(GhosttyTerminal vt, TerminalSize size, int x, int y, bool begin, bool word,
                int scrollDirection, bool line, bool rectangle);
    void selectAll(GhosttyTerminal vt);
    bool keyboard(GhosttyTerminal vt, TerminalSize size, POINT cell, CopyShape shape, bool start);
    bool lastOutput(GhosttyTerminal vt, bool select);
    bool track(GhosttyTerminal vt, TerminalSize size, POINT cell);
    bool command(GhosttyTerminal vt, GhosttySelection& selection);
    void end(GhosttyTerminal vt);
    void clear(GhosttyTerminal vt);
    void clearMatch(GhosttyTerminal vt);
    void applyMatch(GhosttyTerminal vt, const GhosttySelection& match);

private:
    GhosttySelectionGesture selectionGesture_{};
    GhosttyTrackedGridRef commandCell_{}, keyboardAnchor_{};
    GhosttySelectionGestureEvent selectionPress_{}, selectionDrag_{}, selectionScroll_{};
    bool searchSelection_ = false;
};

class TerminalSearch {
public:
    void clear();
    void invalidate() { searchNeedsFeed_ = true; }
    bool start(GhosttyTerminal vt, TerminalSelection& selection, std::string query, bool backward);
    std::optional<std::wstring> advance(GhosttyTerminal vt, TerminalMutex& mutex, TerminalSelection& selection);

private:
    GhosttySearch search_{};
    std::string needle_;
    bool searchNeedsFeed_ = false, searchBackward_ = false;
};
