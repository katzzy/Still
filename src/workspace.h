#pragma once

#include "terminal_events.h"
#include "session_manager.h"
#include <memory>
#include <utility>
#include <vector>

class Terminal;

namespace still {

struct Pane {
    SessionBinding terminal;
    std::unique_ptr<Pane> first, second;
    RECT area{}, divider{};
    bool stacked = false;
    double ratio = 0.5;
    ULONGLONG lastFocused = 0;
    bool notificationPending = false;
    struct Grid {
        int columns, rows, cellWidth, cellHeight;
        bool operator==(const Grid&) const = default;
    } grid{};
    bool needsSnapshot = true;
    std::optional<POINT> snapshotHover;
};

struct Tab {
    Tab(std::unique_ptr<Pane> pane, UINT_PTR session)
        : root(std::move(pane)), focus(root.get()), id(session) {}
    const std::wstring& label(std::wstring_view mode = L"auto") const;
    mutable std::wstring displayTitle, details, folder;
    mutable ULONGLONG successUntil = 0;
    mutable bool directoryLabel = false;
    ProgramStatus::CommandState commandState() const { return commandState_; }
    bool labelDirty() const { return labelDirty_; }
    void invalidateLabel() const { labelDirty_ = true; }

    std::unique_ptr<Pane> root;
    Pane* focus = nullptr;
    UINT_PTR id = 0;
    TerminalProgress progress;
    std::wstring customTitle;
    bool maximized = false;
    Pane* visibleRoot() const { return maximized ? focus : root.get(); }

private:
    mutable std::wstring label_, mode_;
    mutable ProgramStatus::CommandState commandState_ = ProgramStatus::CommandState::None;
    mutable bool labelDirty_ = true;
};

Pane* findSessionPane(Pane& pane, UINT_PTR id);
Terminal* findSession(Pane& pane, UINT_PTR id);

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
    Workspace();
    const std::vector<Tab>& tabs() const { return tabs_; }
    size_t active() const { return active_; }
    Pane* focus() const { return tabs_.empty() ? nullptr : tabs_[active_].focus; }
    void add(std::unique_ptr<Pane> root);
    void select(size_t index);
    Pane* visibleRoot() const { return tabs_[active_].visibleRoot(); }
    size_t lastTab() const;
    Pane* neighbor(int dx, int dy) const;
    Pane* divider(bool stacked) const;
    void resizeDivider(bool stacked, int delta);
    void equalize();
    void maximize();
    void rename(std::wstring title) {
        tabs_[active_].customTitle = std::move(title);
        tabs_[active_].invalidateLabel();
    }
    void moveTab(size_t from, size_t to);
    bool transferActiveTo(Workspace& destination);
    std::unique_ptr<Pane> removeTab(size_t index);
    void split(std::unique_ptr<Pane> first, std::unique_ptr<Pane> second, bool stacked);
    std::unique_ptr<Pane> removeFocusedPane();
    void focusPane(Pane* pane);
    void replaceFocusedSession(SessionBinding replacement);
    bool refreshProgress(size_t index);

private:
    std::vector<Tab> tabs_;
    UINT_PTR previous_ = 0;
    size_t active_ = 0;
};

class SessionReaper {
public:
    SessionReaper();
    bool retire(std::unique_ptr<Pane> item);
    bool reap();
    bool delayed() const { return delayed_; }
    const auto& pending() const { return retired_; }

private:
    std::vector<std::shared_ptr<Terminal>> retired_;
    bool delayed_ = false;
};

}
