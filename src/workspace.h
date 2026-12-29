#pragma once

#include "terminal.h"
#include <vector>

namespace still {

struct Pane {
    std::shared_ptr<Terminal> terminal;
    std::unique_ptr<Pane> first, second;
    RECT area{}, divider{};
    bool stacked = false;
    double ratio = 0.5;
    bool notificationPending = false;
    struct Grid {
        int columns, rows, cellWidth, cellHeight;
        bool operator==(const Grid&) const = default;
    } grid{};
    bool needsSnapshot = true;
    std::optional<POINT> snapshotHover;
};

struct Tab {
    std::unique_ptr<Pane> root;
    Pane* focus = nullptr;
    UINT_PTR id = 0;
    TerminalProgress progress;
    mutable std::wstring label;
    mutable bool labelDirty = true;
};

inline Pane* findSessionPane(Pane& pane, UINT_PTR id) {
    if (pane.terminal) return pane.terminal->id() == id ? &pane : nullptr;
    if (auto* first = findSessionPane(*pane.first, id)) return first;
    return findSessionPane(*pane.second, id);
}

inline Terminal* findSession(Pane& pane, UINT_PTR id) {
    const auto* found = findSessionPane(pane, id);
    return found ? found->terminal.get() : nullptr;
}

inline bool hasPendingNotification(const Pane& pane) {
    if (pane.terminal) return pane.notificationPending;
    return hasPendingNotification(*pane.first) || hasPendingNotification(*pane.second);
}

template <typename Visit>
void visitLeaves(Pane& pane, const Visit& visit) {
    if (pane.terminal) visit(pane);
    else {
        visitLeaves(*pane.first, visit);
        visitLeaves(*pane.second, visit);
    }
}

// All topology mutations run on the UI thread, after cancelling gestures.
class Workspace {
public:
    Workspace() { tabs_.reserve(SessionLimit); }
    const std::vector<Tab>& tabs() const { return tabs_; }
    size_t active() const { return active_; }
    Pane* focus() const { return tabs_.empty() ? nullptr : tabs_[active_].focus; }
    void add(std::unique_ptr<Pane> root);
    void select(size_t index);
    void moveTab(size_t from, size_t to);
    std::unique_ptr<Pane> removeTab(size_t index);
    void split(std::unique_ptr<Pane> first, std::unique_ptr<Pane> second, bool stacked);
    std::unique_ptr<Pane> removeFocusedPane();
    void focusPane(Pane* pane);
    void setProgress(size_t index, TerminalProgress value) { tabs_[index].progress = value; }

private:
    std::vector<Tab> tabs_;
    size_t active_ = 0;
};

class SessionReaper {
public:
    SessionReaper() { retired_.reserve(SessionLimit); }
    bool retire(std::unique_ptr<Pane> item);
    bool reap();
    bool delayed() const { return delayed_; }
    const auto& pending() const { return retired_; }

private:
    std::vector<std::shared_ptr<Terminal>> retired_;
    bool delayed_ = false;
};

}
