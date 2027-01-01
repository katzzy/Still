#include "workspace.h"
#include "session_limits.h"

#include <algorithm>

namespace still {

Pane* findSessionPane(Pane& pane, UINT_PTR id) {
    if (pane.terminal) return pane.terminal.id() == id ? &pane : nullptr;
    if (auto* first = findSessionPane(*pane.first, id)) return first;
    return findSessionPane(*pane.second, id);
}

Terminal* findSession(Pane& pane, UINT_PTR id) {
    const auto* found = findSessionPane(pane, id);
    return found ? found->terminal.get() : nullptr;
}

void Workspace::replaceFocusedSession(SessionBinding replacement) {
    auto* pane = focus();
    if (!pane || !replacement) return;
    pane->terminal = std::move(replacement);
    pane->notificationPending = false;
    pane->grid = {};
    pane->needsSnapshot = true;
    pane->snapshotHover.reset();
    tabs_[active_].invalidateLabel();
}

Workspace::Workspace() { tabs_.reserve(SessionLimit); }

void Workspace::add(std::unique_ptr<Pane> root) {
    const auto id = root->terminal.id();
    if (!tabs_.empty()) previous_ = tabs_[active_].id;
    tabs_.emplace_back(std::move(root), id);
    active_ = tabs_.size() - 1;
}

void Workspace::select(size_t index) {
    if (index >= tabs_.size() || index == active_) return;
    previous_ = tabs_[active_].id;
    active_ = index;
}

size_t Workspace::lastTab() const {
    for (size_t i = 0; i < tabs_.size(); ++i)
        if (tabs_[i].id == previous_) return i;
    return active_;
}

Pane* Workspace::neighbor(int dx, int dy) const {
    if (!focus() || tabs_[active_].maximized) return nullptr;
    const RECT a = focus()->area;
    Pane* best = nullptr;
    long long score = LLONG_MAX;
    visitLeaves(*visibleRoot(), [&](Pane& pane) {
        const RECT b = pane.area;
        const auto gap = dx ? (dx < 0 ? a.left - b.right : b.left - a.right)
                            : (dy < 0 ? a.top - b.bottom : b.top - a.bottom);
        const auto overlap = dx ? std::min(a.bottom, b.bottom) - std::max(a.top, b.top)
                                : std::min(a.right, b.right) - std::max(a.left, b.left);
        if (gap < 0 || overlap <= 0 || &pane == focus()) return;
        const auto distance = dx ? std::abs(a.top + a.bottom - b.top - b.bottom)
                                 : std::abs(a.left + a.right - b.left - b.right);
        const auto rank = gap * 1000000LL + distance;
        if (rank < score) {
            score = rank;
            best = &pane;
        }
    });
    return best;
}

Pane* Workspace::divider(bool stacked) const {
    Pane* divider = nullptr;
    auto find = [&](auto&& self, Pane& pane) -> bool {
        if (pane.terminal) return &pane == focus();
        if (!self(self, *pane.first) && !self(self, *pane.second)) return false;
        if (!divider && pane.stacked == stacked) divider = &pane;
        return true;
    };
    find(find, *visibleRoot());
    return divider;
}

void Workspace::resizeDivider(bool stacked, int delta) {
    auto* divider = this->divider(stacked);
    if (!divider) return;
    const auto& area = divider->area;
    const auto extent = stacked ? area.bottom - area.top : area.right - area.left;
    if (extent > 0) divider->ratio = std::clamp(divider->ratio + double(delta) / extent, 0.1, 0.9);
}

void Workspace::equalize() {
    tabs_[active_].maximized = false;
    auto reset = [](auto&& self, Pane& pane) -> int {
        if (pane.terminal) return 1;
        const int left = self(self, *pane.first);
        const int total = left + self(self, *pane.second);
        pane.ratio = double(left) / total;
        return total;
    };
    reset(reset, *visibleRoot());
}

void Workspace::maximize() {
    auto& tab = tabs_[active_];
    tab.maximized = !tab.root->terminal && !tab.maximized;
}

void Workspace::moveTab(size_t from, size_t to) {
    if (from >= tabs_.size() || to >= tabs_.size() || from == to) return;
    auto begin = tabs_.begin();
    if (to < from) std::rotate(begin + to, begin + from, begin + from + 1);
    else std::rotate(begin + from, begin + from + 1, begin + to + 1);
    if (active_ == from) active_ = to;
    else if (from < active_ && active_ <= to) --active_;
    else if (to <= active_ && active_ < from) ++active_;
}

bool Workspace::transferActiveTo(Workspace& destination) {
    if (this == &destination || tabs_.empty() || destination.tabs_.size() >= SessionLimit) return false;
    // Both vectors reserve the process session limit at construction. Preserve the
    // split tree and its focus pointer together, without freeing or recreating panes.
    static_assert(std::is_nothrow_move_constructible_v<Tab> && std::is_nothrow_move_assignable_v<Tab>);
    if (!destination.tabs_.empty()) destination.previous_ = destination.tabs_[destination.active_].id;
    destination.tabs_.push_back(std::move(tabs_[active_]));
    destination.active_ = destination.tabs_.size() - 1;
    tabs_.erase(tabs_.begin() + active_);
    if (active_ && active_ == tabs_.size()) --active_;
    return true;
}

std::unique_ptr<Pane> Workspace::removeTab(size_t index) {
    if (index >= tabs_.size()) return {};
    auto root = std::move(tabs_[index].root);
    tabs_.erase(tabs_.begin() + index);
    if (active_ && (active_ > index || active_ == tabs_.size())) --active_;
    return root;
}

void Workspace::focusPane(Pane* pane) {
    if (tabs_.empty() || !pane) return;
    auto& tab = tabs_[active_];
    visitLeaves(*tab.root, [&](Pane& leaf) {
        if (&leaf == pane && tab.focus != pane) {
            tab.focus = pane;
            tab.invalidateLabel();
        }
    });
}

void Workspace::split(std::unique_ptr<Pane> first, std::unique_ptr<Pane> second, bool stacked) {
    auto* leaf = focus();
    if (!leaf) return;
    tabs_[active_].maximized = false;
    leaf->first = std::move(first);
    leaf->first->terminal = std::move(leaf->terminal);
    leaf->first->lastFocused = leaf->lastFocused;
    leaf->first->notificationPending = std::exchange(leaf->notificationPending, false);
    leaf->second = std::move(second);
    leaf->stacked = stacked;
    leaf->ratio = 0.5;
    tabs_[active_].focus = leaf->second.get();
    tabs_[active_].invalidateLabel();
}

std::unique_ptr<Pane> Workspace::removeFocusedPane() {
    auto* leaf = focus();
    if (!leaf) return {};
    auto& tab = tabs_[active_];
    tab.maximized = false;
    std::unique_ptr<Pane> removed;
    auto remove = [&](auto&& visit, std::unique_ptr<Pane>& node) -> bool {
        if (node->terminal) return false;
        if (node->first.get() == leaf || node->second.get() == leaf) {
            auto branch = std::move(node);
            bool left = branch->first.get() == leaf;
            node = left ? std::move(branch->second) : std::move(branch->first);
            removed = left ? std::move(branch->first) : std::move(branch->second);
            auto* replacement = node.get();
            while (!replacement->terminal) replacement = replacement->first.get();
            tab.focus = replacement;
            tab.invalidateLabel();
            return true;
        }
        return visit(visit, node->first) || visit(visit, node->second);
    };
    remove(remove, tab.root);
    return removed;
}

}
