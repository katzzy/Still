#include "terminal_text.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace {
GhosttyPoint viewportPoint(int x, int y) {
    GhosttyPoint point{};
    point.tag = GHOSTTY_POINT_TAG_VIEWPORT;
    point.value.coordinate = {static_cast<uint16_t>(x), static_cast<uint32_t>(y)};
    return point;
}
}

bool TerminalSelection::initialize() {
    return
        ghostty_selection_gesture_new(nullptr, &selectionGesture_) == GHOSTTY_SUCCESS &&
        ghostty_selection_gesture_event_new(nullptr, &selectionPress_, GHOSTTY_SELECTION_GESTURE_EVENT_TYPE_PRESS)
            == GHOSTTY_SUCCESS &&
        ghostty_selection_gesture_event_new(nullptr, &selectionDrag_, GHOSTTY_SELECTION_GESTURE_EVENT_TYPE_DRAG)
            == GHOSTTY_SUCCESS &&
        ghostty_selection_gesture_event_new(nullptr, &selectionScroll_, GHOSTTY_SELECTION_GESTURE_EVENT_TYPE_AUTOSCROLL_TICK)
            == GHOSTTY_SUCCESS;
}

void TerminalSelection::release(GhosttyTerminal vt) {
    if (keyboardAnchor_) ghostty_tracked_grid_ref_free(std::exchange(keyboardAnchor_, nullptr));
    ghostty_selection_gesture_event_free(selectionScroll_);
    ghostty_selection_gesture_event_free(selectionDrag_);
    ghostty_selection_gesture_event_free(selectionPress_);
    if (selectionGesture_) ghostty_selection_gesture_free(selectionGesture_, vt);
    if (commandCell_) ghostty_tracked_grid_ref_free(commandCell_);
}

void TerminalSelection::detach(GhosttyTerminal vt) {
    if (keyboardAnchor_) ghostty_tracked_grid_ref_free(std::exchange(keyboardAnchor_, nullptr));
    if (commandCell_) ghostty_tracked_grid_ref_free(std::exchange(commandCell_, nullptr));
    end(vt);
    searchSelection_ = false;
}

void TerminalSelection::end(GhosttyTerminal vt) {
    ghostty_selection_gesture_reset(selectionGesture_, vt);
}

void TerminalSelection::clear(GhosttyTerminal vt) {
    if (keyboardAnchor_) ghostty_tracked_grid_ref_free(std::exchange(keyboardAnchor_, nullptr));
    end(vt);
    ghostty_terminal_set(vt, GHOSTTY_TERMINAL_OPT_SELECTION, nullptr);
    searchSelection_ = false;
}

void TerminalSelection::clearMatch(GhosttyTerminal vt) {
    if (std::exchange(searchSelection_, false))
        ghostty_terminal_set(vt, GHOSTTY_TERMINAL_OPT_SELECTION, nullptr);
}

void TerminalSelection::applyMatch(GhosttyTerminal vt, const GhosttySelection& match) {
    searchSelection_ = ghostty_terminal_set(vt, GHOSTTY_TERMINAL_OPT_SELECTION, &match) == GHOSTTY_SUCCESS;
}

void TerminalSelection::select(GhosttyTerminal vt, TerminalSize size, int x, int y, bool begin, bool word,
                               int scrollDirection, bool line, bool rectangle) {
    const GhosttySelectionGestureGeometry geometry{size.columns, size.width, 0,
                                                    size.rows * size.height};
    const int gridWidth = static_cast<int>(geometry.columns * geometry.cell_width);
    const int gridHeight = static_cast<int>(geometry.screen_height);
    x = std::clamp(x, 0, gridWidth - 1);
    y = std::clamp(y, 0, gridHeight - 1);
    const auto point = viewportPoint(x / static_cast<int>(size.width), y / static_cast<int>(size.height));
    const GhosttySurfacePosition position{static_cast<double>(x),
        static_cast<double>(scrollDirection < 0 ? -1 : scrollDirection > 0 ? gridHeight : y)};
    if (begin) {
        ghostty_selection_gesture_reset(selectionGesture_, vt);
        ghostty_terminal_set(vt, GHOSTTY_TERMINAL_OPT_SELECTION, nullptr);
        searchSelection_ = false;
    }
    GhosttyGridRef ref{};
    if (ghostty_terminal_grid_ref(vt, point, &ref) != GHOSTTY_SUCCESS) return;
    const auto event = begin ? selectionPress_ : selectionDrag_;
    if (ghostty_selection_gesture_event_set(event, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_REF, &ref) != GHOSTTY_SUCCESS ||
        ghostty_selection_gesture_event_set(event, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_POSITION, &position)
            != GHOSTTY_SUCCESS) return;
    if (begin) {
        // Win32 has already classified the click. Use an untimed press with its selected granularity.
        auto behavior = GHOSTTY_SELECTION_GESTURE_BEHAVIOR_CELL;
        if (line) behavior = GHOSTTY_SELECTION_GESTURE_BEHAVIOR_LINE;
        else if (word) behavior = GHOSTTY_SELECTION_GESTURE_BEHAVIOR_WORD;
        const GhosttySelectionGestureBehaviors behaviors{behavior, behavior, behavior};
        if (ghostty_selection_gesture_event_set(event, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_BEHAVIORS, &behaviors)
            != GHOSTTY_SUCCESS) return;
    } else {
        if (ghostty_selection_gesture_event_set(event, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_GEOMETRY, &geometry)
                != GHOSTTY_SUCCESS ||
            ghostty_selection_gesture_event_set(event, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_RECTANGLE, &rectangle)
                != GHOSTTY_SUCCESS) return;
    }

    GhosttySelection selection{};
    auto result = ghostty_selection_gesture_event(selectionGesture_, vt, event, &selection);
    if (!begin && scrollDirection && (result == GHOSTTY_SUCCESS || result == GHOSTTY_NO_VALUE)) {
        if (ghostty_selection_gesture_event_set(selectionScroll_, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_RECTANGLE,
                                                &rectangle) != GHOSTTY_SUCCESS ||
            ghostty_selection_gesture_event_set(selectionScroll_, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_VIEWPORT,
                                                &point.value.coordinate) != GHOSTTY_SUCCESS ||
            ghostty_selection_gesture_event_set(selectionScroll_, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_GEOMETRY, &geometry)
                != GHOSTTY_SUCCESS ||
            ghostty_selection_gesture_event_set(selectionScroll_, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_POSITION, &position)
                != GHOSTTY_SUCCESS) return;
        result = ghostty_selection_gesture_event(selectionGesture_, vt, selectionScroll_, &selection);
    }
    if (result == GHOSTTY_SUCCESS) {
        ghostty_terminal_set(vt, GHOSTTY_TERMINAL_OPT_SELECTION, &selection);
        searchSelection_ = false;
    } else if (!begin && !scrollDirection && result == GHOSTTY_NO_VALUE &&
               ghostty_selection_gesture_get(selectionGesture_, vt, GHOSTTY_SELECTION_GESTURE_DATA_ANCHOR, &ref)
                   == GHOSTTY_SUCCESS) {
        ghostty_terminal_set(vt, GHOSTTY_TERMINAL_OPT_SELECTION, nullptr);
        searchSelection_ = false;
    }
}

void TerminalSelection::selectAll(GhosttyTerminal vt) {
    GhosttySelection selection{};
    if (ghostty_terminal_select_all(vt, &selection) == GHOSTTY_SUCCESS &&
        ghostty_terminal_set(vt, GHOSTTY_TERMINAL_OPT_SELECTION, &selection) == GHOSTTY_SUCCESS)
        searchSelection_ = false;
}

bool TerminalSelection::keyboard(GhosttyTerminal vt, TerminalSize size, POINT cell, CopyShape shape, bool start) {
    if (start || shape == CopyShape::None) clear(vt);
    if (shape == CopyShape::None) return true;
    if (cell.x < 0 || cell.y < 0 || cell.x >= size.columns || cell.y >= size.rows) return false;
    const auto point = viewportPoint(cell.x, cell.y);
    if (start && ghostty_terminal_grid_ref_track(vt, point, &keyboardAnchor_) != GHOSTTY_SUCCESS) return false;
    GhosttySelection range{};
    GhosttyPoint a{GHOSTTY_POINT_TAG_SCREEN, {}}, b = a;
    if (!keyboardAnchor_ || ghostty_tracked_grid_ref_snapshot(keyboardAnchor_, &range.start) != GHOSTTY_SUCCESS ||
        ghostty_terminal_grid_ref(vt, point, &range.end) != GHOSTTY_SUCCESS ||
        ghostty_terminal_point_from_grid_ref(vt, &range.start, a.tag, &a.value.coordinate) != GHOSTTY_SUCCESS ||
        ghostty_terminal_point_from_grid_ref(vt, &range.end, b.tag, &b.value.coordinate) != GHOSTTY_SUCCESS) {
        clear(vt);
        return false;
    }
    auto& first = a.value.coordinate;
    auto& last = b.value.coordinate;
    if (first.y > last.y || (first.y == last.y && first.x > last.x)) std::swap(first, last);
    if (shape == CopyShape::Line) {
        first.x = 0;
        last.x = size.columns - 1;
    } else if (shape == CopyShape::Rectangle) {
        range.rectangle = true;
        if (first.x > last.x) std::swap(first.x, last.x);
    }
    return ghostty_terminal_grid_ref(vt, a, &range.start) == GHOSTTY_SUCCESS &&
           ghostty_terminal_grid_ref(vt, b, &range.end) == GHOSTTY_SUCCESS &&
           ghostty_terminal_set(vt, GHOSTTY_TERMINAL_OPT_SELECTION, &range) == GHOSTTY_SUCCESS;
}

bool TerminalSelection::lastOutput(GhosttyTerminal vt, bool select) {
    if (commandCell_) ghostty_tracked_grid_ref_free(std::exchange(commandCell_, nullptr));
    size_t history{};
    uint16_t cursor{};
    if (ghostty_terminal_get(vt, GHOSTTY_TERMINAL_DATA_SCROLLBACK_ROWS, &history) != GHOSTTY_SUCCESS ||
        ghostty_terminal_get(vt, GHOSTTY_TERMINAL_DATA_CURSOR_Y, &cursor) != GHOSTTY_SUCCESS) return false;
    // Only consider output preceding a shell-marked prompt, even when scrolled up.
    bool prompt = false;
    GhosttyPoint point{GHOSTTY_POINT_TAG_SCREEN, {}};
    for (size_t y = history + cursor + 1, checked = 0; y && checked < 8192; ++checked) {
        point.value.coordinate.y = static_cast<uint32_t>(--y);
        GhosttyGridRef ref{};
        GhosttyCell cell{};
        GhosttyCellSemanticContent kind{};
        if (ghostty_terminal_grid_ref(vt, point, &ref) != GHOSTTY_SUCCESS ||
            ghostty_grid_ref_cell(&ref, &cell) != GHOSTTY_SUCCESS ||
            ghostty_cell_get(cell, GHOSTTY_CELL_DATA_SEMANTIC_CONTENT, &kind) != GHOSTTY_SUCCESS) return false;
        if (kind == GHOSTTY_CELL_SEMANTIC_PROMPT || kind == GHOSTTY_CELL_SEMANTIC_INPUT) {
            prompt = true;
            continue;
        }
        if (!prompt) continue;
        GhosttySelection output{};
        if (ghostty_terminal_select_output(vt, &ref, &output) != GHOSTTY_SUCCESS ||
            ghostty_terminal_grid_ref_track(vt, point, &commandCell_) != GHOSTTY_SUCCESS) return false;
        if (!select) return true;
        clear(vt);
        return ghostty_terminal_set(vt, GHOSTTY_TERMINAL_OPT_SELECTION, &output) == GHOSTTY_SUCCESS;
    }
    return false;
}

bool TerminalSelection::track(GhosttyTerminal vt, TerminalSize size, POINT cell) {
    if (commandCell_) ghostty_tracked_grid_ref_free(std::exchange(commandCell_, nullptr));
    if (cell.x < 0 || cell.y < 0 || cell.x >= size.columns || cell.y >= size.rows) return false;
    if (ghostty_terminal_grid_ref_track(vt, viewportPoint(cell.x, cell.y), &commandCell_) != GHOSTTY_SUCCESS)
        return false;
    GhosttySelection selection{};
    return command(vt, selection);
}

bool TerminalSelection::command(GhosttyTerminal vt, GhosttySelection& selection) {
    GhosttyGridRef ref{};
    return commandCell_ && ghostty_tracked_grid_ref_snapshot(commandCell_, &ref) == GHOSTTY_SUCCESS &&
        ghostty_terminal_select_output(vt, &ref, &selection) == GHOSTTY_SUCCESS;
}

void TerminalSearch::clear() {
    if (search_) ghostty_search_free(std::exchange(search_, nullptr));
    needle_.clear();
    searchNeedsFeed_ = false;
}

bool TerminalSearch::start(GhosttyTerminal vt, TerminalSelection& selection, std::string query, bool backward) {
    if (!search_ && ghostty_search_new(nullptr, &search_, vt) != GHOSTTY_SUCCESS)
        return false;
    if (query != needle_) {
        selection.clearMatch(vt);
        GhosttyString value{reinterpret_cast<const uint8_t*>(query.data()), query.size()};
        if (ghostty_search_set(search_, GHOSTTY_SEARCH_OPT_NEEDLE, &value) != GHOSTTY_SUCCESS)
            return false;
        needle_ = std::move(query);
    }
    searchBackward_ = backward;
    searchNeedsFeed_ = true;
    return true;
}

std::optional<std::wstring> TerminalSearch::advance(GhosttyTerminal vt, TerminalMutex& mutex,
                                                     TerminalSelection& selection) {
    if (!search_ || needle_.empty()) return std::wstring{};
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::milliseconds(2);
    for (int slice = 0; slice < 8; ++slice) {
        if (std::exchange(searchNeedsFeed_, false)) {
            std::lock_guard lock(mutex);
            if (ghostty_search_feed(search_) != GHOSTTY_SUCCESS) return L"Search unavailable";
        }
        GhosttySearchStatus status{};
        {
            // The pinned implementation may access terminal-tracked history pins.
            std::lock_guard lock(mutex);
            if (ghostty_search_tick(search_, &status) != GHOSTTY_SUCCESS) return L"Search unavailable";
        }
        if (status == GHOSTTY_SEARCH_STATUS_COMPLETE) {
            std::lock_guard lock(mutex);
            const auto result = searchBackward_ ? ghostty_search_select_prev(search_) : ghostty_search_select_next(search_);
            if (result != GHOSTTY_SUCCESS) {
                selection.clearMatch(vt);
                return result == GHOSTTY_NO_VALUE ? L"No matches" : L"Search unavailable";
            }
            GhosttySelection match{};
            if (ghostty_search_get(search_, GHOSTTY_SEARCH_DATA_SELECTED_MATCH, &match) != GHOSTTY_SUCCESS)
                return L"No matches";
            size_t index = 0, total = 0;
            ghostty_search_get(search_, GHOSTTY_SEARCH_DATA_SELECTED_INDEX, &index);
            ghostty_search_get(search_, GHOSTTY_SEARCH_DATA_TOTAL_MATCHES, &total);
            selection.applyMatch(vt, match);
            return std::to_wstring(index + 1) + L" / " + std::to_wstring(total);
        }
        searchNeedsFeed_ = status == GHOSTTY_SEARCH_STATUS_FEED_REQUIRED;
        if (Clock::now() >= deadline) break;
    }
    return std::nullopt;
}
