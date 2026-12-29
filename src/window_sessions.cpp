#include "window.h"
#include "diagnostics.h"

#include <functional>
#include <utility>

namespace still {
namespace { UINT_PTR nextSession = 0; }

std::shared_ptr<Terminal> Window::newTerminal(std::wstring directory, Shell shell, const LaunchProfile* profile,
                                              std::optional<std::wstring> executable) {
    if (!executable && !profile && (shell == Shell::Bash || shell == Shell::PowerShell7) && !benchmarkEnabled()) {
        executable = availableShellPath(shell, config_, true);
        if (!executable) shell = Shell::PowerShell;
    }
    return std::make_shared<Terminal>(window_, ++nextSession, config_, std::move(directory), shell, profile,
                                      std::move(executable));
}

std::unique_ptr<Pane> Window::pane(std::wstring directory, Shell shell, const LaunchProfile* profile,
                                   std::optional<std::wstring> executable) {
    auto result = std::make_unique<Pane>();
    result->terminal = newTerminal(std::move(directory), shell, profile, std::move(executable));
    return result;
}

void Window::beginSessionSwitch() {
    cancelPaste();
    cancelDrag();
    resetSearch();
    releaseKeys();
    if (terminal()) terminal()->focus(false);
    // Splitting, closing or replacing the focused pane can change the title before layoutChrome.
    if (!sessions_.tabs_.empty()) sessions_.tabs_[sessions_.active_].labelDirty = true;
}

void Window::finishSessionSwitch() {
    if (auto* current = terminal()) {
        current->focus(activated_ && GetFocus() == window_);
        if (activated_) {
            focus()->notificationPending = false;
            current->notifyPendingDownload();
        }
    }
    resetCursorBlink();
    if (searching()) search(false);
    if (!sessions_.tabs_.empty()) updateTabProgress(sessions_.active_);
    else updateTaskbarProgress();
    redraw();
}

void Window::updateTabProgress(size_t index) {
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
    auto& tab = sessions_.tabs_[index];
    auto next = tab.focus->terminal->progress();
    visitLeaves(*tab.root, [&](const Pane& pane) {
        const auto candidate = pane.terminal->progress();
        if (priority(candidate.state) > priority(next.state)) next = candidate;
    });
    if (tab.progress != next) {
        tab.progress = next;
        headerDirty_ = true;
        redraw(Refresh::ChangedPanes);
    }
    if (index == sessions_.active_) updateTaskbarProgress();
}

void Window::updateTaskbarProgress() {
    if (!taskbar_) return;
    auto progress = sessions_.tabs_.empty() ? TerminalProgress{} : sessions_.tabs_[sessions_.active_].progress;
    if (progress.state == TerminalProgress::Indeterminate) progress.percent = 0;
    if (taskbarProgress_ == progress) return;
    TBPFLAG state = TBPF_NOPROGRESS;
    switch (progress.state) {
    case TerminalProgress::None: break;
    case TerminalProgress::Normal: state = TBPF_NORMAL; break;
    case TerminalProgress::Error: state = TBPF_ERROR; break;
    case TerminalProgress::Indeterminate: state = TBPF_INDETERMINATE; break;
    case TerminalProgress::Paused: state = TBPF_PAUSED; break;
    }
    HRESULT result = S_OK;
    if (!taskbarProgress_ || taskbarProgress_->state != progress.state) {
        // Explorer can retain the previous error or paused bar when switching to indeterminate.
        if (state == TBPF_INDETERMINATE) result = taskbar_->SetProgressState(window_, TBPF_NOPROGRESS);
        if (SUCCEEDED(result)) result = taskbar_->SetProgressState(window_, state);
    }
    if (SUCCEEDED(result) && state != TBPF_NOPROGRESS && state != TBPF_INDETERMINATE)
        result = taskbar_->SetProgressValue(window_, progress.percent, 100);
    if (SUCCEEDED(result)) taskbarProgress_ = progress;
    else taskbarProgress_.reset();
}

void Window::newTab(std::wstring directory, std::optional<Shell> shell, const LaunchProfile* profile,
                    std::optional<std::wstring> executable) {
    if (!Terminal::hasCapacity()) { MessageBeep(MB_ICONWARNING); return; }
    std::optional<LaunchProfile> defaultProfile;
    if (!shell && !profile && !config_.defaultProfile.empty()) {
        defaultProfile = resolveLaunchProfile(config_, config_.defaultProfile);
        if (defaultProfile) profile = &*defaultProfile;
    }
    if (directory.empty() && profile) directory = profile->directory;
    if (directory.empty()) directory = terminal() ? terminal()->directory() : config_.directory;
    auto root = pane(std::move(directory), shell.value_or(config_.shell), profile, std::move(executable));
    auto* leaf = root.get();
    const auto id = leaf->terminal->id();
    beginSessionSwitch();
    sessions_.tabs_.push_back({std::move(root), leaf, id});
    sessions_.active_ = sessions_.tabs_.size() - 1;
    chrome_.offset = std::min(chrome_.offset, sessions_.active_);
    layout();
    leaf->terminal->start();
    finishSessionSwitch();
}

void Window::selectTab(size_t index) {
    if (index >= sessions_.tabs_.size() || index == sessions_.active_) return;
    beginSessionSwitch();
    sessions_.active_ = index;
    layout();
    finishSessionSwitch();
}

void Window::retire(std::unique_ptr<Pane> item) {
    const bool wasEmpty = sessions_.retired_.empty();
    visitLeaves(*item, [&](Pane& node) {
        node.terminal->stop();
        sessions_.retired_.push_back(std::move(node.terminal));
    });
    if (wasEmpty) {
        sessions_.reapFallback_ = !SetTimer(window_, ReapTimer, 40, nullptr);
        timerFallback |= sessions_.reapFallback_;
    }
}

bool Window::needsCloseConfirmation(Pane& root) {
    if (config_.confirmCloseSurface == ConfirmCloseSurface::Never) return false;
    bool needsConfirmation = false;
    visitLeaves(root, [&](Pane& pane) {
        if (!needsConfirmation) needsConfirmation = pane.terminal->needsCloseConfirmation(config_.confirmCloseSurface);
    });
    return needsConfirmation;
}

void Window::closeTab(size_t index) {
    if (destroyed_ || closeReviewActive_ || index >= sessions_.tabs_.size()) return;
    if (sessions_.tabs_.size() == 1) {
        SendMessageW(window_, WM_CLOSE, 0, 0);
        return;
    }
    if (needsCloseConfirmation(*sessions_.tabs_[index].root)) {
        const auto tabId = sessions_.tabs_[index].id;
        if (!reviewClose(L"Close this tab?")) return;
        const auto target = std::ranges::find(sessions_.tabs_, tabId, &Tab::id);
        if (target == sessions_.tabs_.end()) return;
        index = static_cast<size_t>(target - sessions_.tabs_.begin());
    }
    const bool closingActive = index == sessions_.active_;
    if (closingActive) beginSessionSwitch();
    else cancelDrag();
    retire(std::move(sessions_.tabs_[index].root));
    sessions_.tabs_.erase(sessions_.tabs_.begin() + index);
    if (sessions_.active_ > index || sessions_.active_ == sessions_.tabs_.size()) --sessions_.active_;
    layout();
    if (closingActive) finishSessionSwitch();
    else redraw();
}

void Window::split(bool stacked) {
    if (!Terminal::hasCapacity()) { MessageBeep(MB_ICONWARNING); return; }
    auto* leaf = focus();
    if (!leaf || leaf->area.right - leaf->area.left < scale(stacked ? 110 : 210) ||
        leaf->area.bottom - leaf->area.top < scale(stacked ? 140 : 65)) return;
    auto& current = *leaf->terminal;
    auto second = pane(current.profile() ? current.retryDirectory() : current.directory(),
                       current.shell(), current.profile());
    auto first = std::make_unique<Pane>();
    beginSessionSwitch();
    leaf->first = std::move(first);
    leaf->first->terminal = std::move(leaf->terminal);
    leaf->first->notificationPending = std::exchange(leaf->notificationPending, false);
    leaf->second = std::move(second);
    leaf->stacked = stacked;
    leaf->ratio = 0.5;
    sessions_.tabs_[sessions_.active_].focus = leaf->second.get();
    layout();
    terminal()->start();
    finishSessionSwitch();
}

void Window::closePane() {
    if (destroyed_ || closeReviewActive_) return;
    auto* leaf = focus();
    if (!leaf) return;
    if (sessions_.tabs_[sessions_.active_].root.get() == leaf) { closeTab(sessions_.active_); return; }
    if (needsCloseConfirmation(*leaf)) {
        const auto session = leaf->terminal->id();
        if (!reviewClose(L"Close this split?")) return;
        leaf = focus();
        if (!leaf || leaf->terminal->id() != session) return;
    }
    auto& tab = sessions_.tabs_[sessions_.active_];
    beginSessionSwitch();
    auto remove = [&](auto&& visit, std::unique_ptr<Pane>& node) -> bool {
        if (node->terminal) return false;
        if (node->first.get() == leaf || node->second.get() == leaf) {
            auto branch = std::move(node);
            bool left = branch->first.get() == leaf;
            node = left ? std::move(branch->second) : std::move(branch->first);
            retire(left ? std::move(branch->first) : std::move(branch->second));
            auto* replacement = node.get();
            while (!replacement->terminal) replacement = replacement->first.get();
            tab.focus = replacement;
            return true;
        }
        return visit(visit, node->first) || visit(visit, node->second);
    };
    remove(remove, tab.root);
    layout();
    finishSessionSwitch();
}

void Window::focusPane(Pane* pane) {
    if (!pane || pane == focus()) return;
    beginSessionSwitch();
    sessions_.tabs_[sessions_.active_].focus = pane;
    finishSessionSwitch();
}

void Window::cyclePane(int direction) {
    if (sessions_.tabs_.empty()) return;
    std::vector<Pane*> panes;
    visitLeaves(*sessions_.tabs_[sessions_.active_].root, [&](Pane& pane) { panes.push_back(&pane); });
    size_t index = std::find(panes.begin(), panes.end(), focus()) - panes.begin();
    focusPane(panes[(index + panes.size() + (direction < 0 ? panes.size() - 1 : 1)) % panes.size()]);
}

void Window::retry(std::wstring directory) {
    auto* selected = focus();
    if (!selected || !selected->terminal->canRecover()) return;
    if (directory.empty()) directory = selected->terminal->retryDirectory();
    auto replacement = newTerminal(std::move(directory), selected->terminal->shell(), selected->terminal->profile());
    beginSessionSwitch();
    selected->terminal = std::move(replacement);
    selected->notificationPending = false;
    layout();
    selected->terminal->start();
    finishSessionSwitch();
}

void Window::closeWindowSessions() {
    if (destroyed_ || closeReviewActive_) return;
    if (snapshotWrite_.valid()) {
        closeAfterSnapshotWrite_ = true;
        return;
    }
    if (std::ranges::any_of(sessions_.tabs_, [&](Tab& tab) { return needsCloseConfirmation(*tab.root); }) &&
        !reviewClose(L"Close this window?")) return;
    saveWindowSize();
    destroyed_ = true;
    ++closingWindows;
    armShutdownDeadline();
    beginSessionSwitch();
    ShowWindow(window_, SW_HIDE);
    for (auto& tab : sessions_.tabs_) retire(std::move(tab.root));
    sessions_.tabs_.clear();
    updateTaskbarProgress();
    if (sessions_.retired_.empty()) DestroyWindow(window_);
}

void Window::reapSessions() {
    std::erase_if(sessions_.retired_, [](const auto& session) { return session->finished(); });
    bool delayed = false;
    for (const auto& session : sessions_.retired_) delayed |= session->reportOverdueShutdown();
    const bool wasDelayed = std::exchange(sessions_.shutdownWarning_, delayed);
    if (delayed && !wasDelayed && !destroyed_) MessageBeep(MB_ICONWARNING);
    if (delayed != wasDelayed && !destroyed_) redraw();
    if (sessions_.retired_.empty()) {
        sessions_.reapFallback_ = sessions_.shutdownWarning_ = false;
        KillTimer(window_, ReapTimer);
        if (destroyed_) DestroyWindow(window_);
    }
}

}
