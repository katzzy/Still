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
    if (!workspace_.tabs().empty()) workspace_.tabs()[workspace_.active()].labelDirty = true;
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
    if (!workspace_.tabs().empty()) updateTabProgress(workspace_.active());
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
    auto& tab = workspace_.tabs()[index];
    auto next = tab.focus->terminal->progress();
    visitLeaves(*tab.root, [&](const Pane& pane) {
        const auto candidate = pane.terminal->progress();
        if (priority(candidate.state) > priority(next.state)) next = candidate;
    });
    if (tab.progress != next) {
        workspace_.setProgress(index, next);
        headerDirty_ = true;
        redraw(Refresh::ChangedPanes);
    }
    if (index == workspace_.active()) updateTaskbarProgress();
}

bool TaskbarController::connect() {
    taskbar_.Reset();
    taskbarProgress_.reset();
    if (SUCCEEDED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(taskbar_.GetAddressOf()))) && SUCCEEDED(taskbar_->HrInit()))
        return true;
    taskbar_.Reset();
    return false;
}

void TaskbarController::update(HWND owner, TerminalProgress progress) {
    if (!taskbar_) return;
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
        if (state == TBPF_INDETERMINATE) result = taskbar_->SetProgressState(owner, TBPF_NOPROGRESS);
        if (SUCCEEDED(result)) result = taskbar_->SetProgressState(owner, state);
    }
    if (SUCCEEDED(result) && state != TBPF_NOPROGRESS && state != TBPF_INDETERMINATE)
        result = taskbar_->SetProgressValue(owner, progress.percent, 100);
    if (SUCCEEDED(result)) taskbarProgress_ = progress;
    else taskbarProgress_.reset();
}

void Window::updateTaskbarProgress() {
    taskbar_.update(window_, workspace_.tabs().empty() ? TerminalProgress{} : workspace_.tabs()[workspace_.active()].progress);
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
    beginSessionSwitch();
    workspace_.add(std::move(root));
    chrome_.offset = std::min(chrome_.offset, workspace_.active());
    layout();
    leaf->terminal->start();
    finishSessionSwitch();
}

void Window::selectTab(size_t index) {
    if (index >= workspace_.tabs().size() || index == workspace_.active()) return;
    beginSessionSwitch();
    workspace_.select(index);
    layout();
    finishSessionSwitch();
}

void Window::retire(std::unique_ptr<Pane> item) {
    if (reaper_.retire(std::move(item))) {
        reapFallback_ = !SetTimer(window_, ReapTimer, 40, nullptr);
        timerFallback |= reapFallback_;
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
    if (destroyed_ || closeReviewActive_ || index >= workspace_.tabs().size()) return;
    if (workspace_.tabs().size() == 1) {
        SendMessageW(window_, WM_CLOSE, 0, 0);
        return;
    }
    if (needsCloseConfirmation(*workspace_.tabs()[index].root)) {
        const auto tabId = workspace_.tabs()[index].id;
        if (!reviewClose(L"Close this tab?")) return;
        const auto target = std::ranges::find(workspace_.tabs(), tabId, &Tab::id);
        if (target == workspace_.tabs().end()) return;
        index = static_cast<size_t>(target - workspace_.tabs().begin());
    }
    const bool closingActive = index == workspace_.active();
    if (closingActive) beginSessionSwitch();
    else cancelDrag();
    retire(workspace_.removeTab(index));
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
    workspace_.split(std::move(first), std::move(second), stacked);
    layout();
    terminal()->start();
    finishSessionSwitch();
}

void Window::closePane() {
    if (destroyed_ || closeReviewActive_) return;
    auto* leaf = focus();
    if (!leaf) return;
    if (workspace_.tabs()[workspace_.active()].root.get() == leaf) { closeTab(workspace_.active()); return; }
    if (needsCloseConfirmation(*leaf)) {
        const auto session = leaf->terminal->id();
        if (!reviewClose(L"Close this split?")) return;
        leaf = focus();
        if (!leaf || leaf->terminal->id() != session) return;
    }
    beginSessionSwitch();
    retire(workspace_.removeFocusedPane());
    layout();
    finishSessionSwitch();
}

void Window::focusPane(Pane* pane) {
    if (!pane || pane == focus()) return;
    beginSessionSwitch();
    workspace_.focusPane(pane);
    finishSessionSwitch();
}

void Window::cyclePane(int direction) {
    if (workspace_.tabs().empty()) return;
    std::vector<Pane*> panes;
    visitLeaves(*workspace_.tabs()[workspace_.active()].root, [&](Pane& pane) { panes.push_back(&pane); });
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
    if (snapshots_.deferClose()) return;
    if (std::ranges::any_of(workspace_.tabs(), [&](const Tab& tab) { return needsCloseConfirmation(*tab.root); }) &&
        !reviewClose(L"Close this window?")) return;
    saveWindowSize();
    destroyed_ = true;
    ++closingWindows;
    armShutdownDeadline();
    beginSessionSwitch();
    ShowWindow(window_, SW_HIDE);
    while (!workspace_.tabs().empty()) retire(workspace_.removeTab(0));
    updateTaskbarProgress();
    if (reaper_.pending().empty()) DestroyWindow(window_);
}

void Window::reapSessions() {
    if (reaper_.reap() && !destroyed_) {
        if (reaper_.delayed()) MessageBeep(MB_ICONWARNING);
        redraw();
    }
    if (reaper_.pending().empty()) {
        reapFallback_ = false;
        KillTimer(window_, ReapTimer);
        if (destroyed_) DestroyWindow(window_);
    }
}

}
