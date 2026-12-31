#include "workspace.h"
#include "terminal.h"

#include <algorithm>

namespace still {

Pane* findSessionPane(Pane& pane, UINT_PTR id) {
    if (pane.terminal) return pane.terminal->id() == id ? &pane : nullptr;
    if (auto* first = findSessionPane(*pane.first, id)) return first;
    return findSessionPane(*pane.second, id);
}

Terminal* findSession(Pane& pane, UINT_PTR id) {
    const auto* found = findSessionPane(pane, id);
    return found ? found->terminal.get() : nullptr;
}

const std::wstring& Tab::label() const {
    if (!labelDirty_) return label_;
    bool encoding = false;
    visitLeaves(*root, [&](const Pane& pane) { encoding |= pane.terminal->encodingSnapshot(); });
    if (encoding) return label_;
    auto* source = focus->terminal.get();
    auto summary = source->programSummary();
    visitLeaves(*root, [&](Pane& pane) {
        if (pane.terminal.get() == focus->terminal.get()) return;
        auto candidate = pane.terminal->programSummary();
        if (candidate.priority > summary.priority) {
            source = pane.terminal.get();
            summary = std::move(candidate);
        }
    });
    auto title = source->title();
    commandState_ = summary.command;
    label_ = summary.label.empty() ? std::move(title) : summary.label + L" · " + title;
    labelDirty_ = false;
    return label_;
}

bool Workspace::refreshProgress(size_t index) {
    const auto priority = [](TerminalProgress::State state) {
        switch (state) {
        case TerminalProgress::Error: return 4;
        case TerminalProgress::Paused: return 3;
        case TerminalProgress::Normal: return 2;
        case TerminalProgress::Indeterminate: return 1;
        case TerminalProgress::None: return 0;
        }
        return 0;
    };
    auto& tab = tabs_[index];
    auto next = tab.focus->terminal->progress();
    visitLeaves(*tab.root, [&](const Pane& pane) {
        const auto candidate = pane.terminal->progress();
        if (priority(candidate.state) > priority(next.state)) next = candidate;
    });
    if (tab.progress == next) return false;
    tab.progress = next;
    return true;
}

void Workspace::replaceFocusedSession(std::shared_ptr<Terminal> replacement) {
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
SessionReaper::SessionReaper() { retired_.reserve(SessionLimit); }

void Workspace::add(std::unique_ptr<Pane> root) {
    const auto id = root->terminal->id();
    tabs_.emplace_back(std::move(root), id);
    active_ = tabs_.size() - 1;
}

void Workspace::select(size_t index) {
    if (index < tabs_.size()) active_ = index;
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
    leaf->first = std::move(first);
    leaf->first->terminal = std::move(leaf->terminal);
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

bool SessionReaper::retire(std::unique_ptr<Pane> item) {
    const bool wasEmpty = retired_.empty();
    visitLeaves(*item, [&](Pane& node) {
        node.terminal->stop();
        retired_.push_back(std::move(node.terminal));
    });
    return wasEmpty;
}

bool SessionReaper::reap() {
    std::erase_if(retired_, [](const auto& session) { return session->finished(); });
    bool delayed = false;
    for (const auto& session : retired_) delayed |= session->reportOverdueShutdown();
    return std::exchange(delayed_, delayed) != delayed;
}

}
