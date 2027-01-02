#include "window.h"
#include "diagnostics.h"

#include <functional>
#include <utility>

namespace still {

std::shared_ptr<Terminal> Window::newTerminal(StartingDirectory directory, Shell shell, const LaunchProfile* profile,
                                              std::optional<std::wstring> executable) {
    if (!executable && !profile && (shell == Shell::Bash || shell == Shell::PowerShell7) && !benchmarkEnabled()) {
        executable = availableShellPath(shell, config_, true);
        if (!executable) shell = Shell::PowerShell;
    }
    return std::make_shared<Terminal>(window_, manager_.sessions.nextId(), config_, std::move(directory), shell, profile,
                                      std::move(executable));
}

std::unique_ptr<Pane> Window::pane(StartingDirectory directory, Shell shell, const LaunchProfile* profile,
                                   std::optional<std::wstring> executable) {
    auto result = std::make_unique<Pane>();
    result->terminal = manager_.sessions.attach(newTerminal(std::move(directory), shell, profile, std::move(executable)));
    return result;
}

void Window::beginSessionSwitch() {
    hints_.clear();
    leader_ = false;
    leaveCopyMode();
    clipboard().cancelPaste();
    cancelDrag();
    applySearch(SearchBar::Action::Reset);
    releaseKeys();
    if (terminal()) terminal()->focus(false);
}

void Window::finishSessionSwitch() {
    if (auto* current = terminal()) {
        focus()->lastFocused = GetTickCount64();
        if (workspace_.visibleRoot() != focus() && animateProgress_)
            SetTimer(window_, PaneFocusTimer, ChromeMetrics::focusDurationMs, nullptr);
        current->focus(activated_ && GetFocus() == window_);
        if (activated_) {
            focus()->notificationPending = false;
            current->notifyPendingDownload();
        }
    }
    resetCursorBlink();
    if (searching()) applySearch(SearchBar::Action::Next);
    if (!workspace_.tabs().empty()) updateTabProgress(workspace_.active());
    else updateTaskbarProgress();
    redraw();
}

void Window::updateTabProgress(size_t index) {
    if (workspace_.refreshProgress(index)) {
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

void Window::newTab(StartingDirectory directory, std::optional<Shell> shell, const LaunchProfile* profile,
                    std::optional<std::wstring> executable) {
    if (!Terminal::hasCapacity()) { MessageBeep(MB_ICONWARNING); return; }
    std::optional<LaunchProfile> defaultProfile;
    if (!shell && !profile && !config_.defaultProfile.empty()) {
        defaultProfile = resolveLaunchProfile(config_, config_.defaultProfile);
        if (defaultProfile) profile = &*defaultProfile;
    }
    if (directory.path.empty() && !directory.fallback && profile) directory = profile->directory;
    if (directory.path.empty() && !directory.fallback)
        directory = terminal() ? terminal()->inheritedDirectory() : StartingDirectory(config_.directory);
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
        manager_.timerFallback |= reapFallback_;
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
    if (!lifecycle_.active() || index >= workspace_.tabs().size()) return;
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

Window* Window::nextDestination() {
    for (auto* candidate : WindowManager::snapshot()) {
        if (candidate != this && &candidate->manager_.sessions == &manager_.sessions && candidate->lifecycle_.active() &&
            candidate->graphicsReady_ && candidate->files_.idle() &&
            IsWindowEnabled(candidate->window_) && IsWindowVisible(candidate->window_)) return candidate;
    }
    return nullptr;
}

bool Window::canMoveTab() {
    if (!lifecycle_.active() || !focus() || !files_.idle()) return false;
    bool loading = false;
    visitLeaves(*workspace_.tabs()[workspace_.active()].root, [&](Pane& pane) {
        loading |= pane.terminal->snapshotLoading() || pane.terminal->encodingSnapshot();
    });
    return !loading;
}

bool Window::transferTab(Window& destination) {
    if (&destination == this || &manager_.sessions != &destination.manager_.sessions || !canMoveTab() ||
        !destination.lifecycle_.active() || !destination.graphicsReady_ ||
        !destination.files_.idle()) return false;
    const auto sourceId = id();
    const auto targetId = destination.id();
    const auto tabId = workspace_.tabs()[workspace_.active()].id;
    const auto session = terminal()->id();
    finishOutputFrame();
    beginSessionSwitch();
    if (!WindowManager::resolve(sourceId) || !WindowManager::resolve(targetId)) {
        if (auto* source = WindowManager::resolve(sourceId); source && source->lifecycle_.active())
            source->finishSessionSwitch();
        return false;
    }
    destination.finishOutputFrame();
    destination.beginSessionSwitch();
    if (!WindowManager::resolve(sourceId) || !WindowManager::resolve(targetId) ||
        !canMoveTab() || terminal()->id() != session || !destination.lifecycle_.active() ||
        !destination.files_.idle() ||
        workspace_.tabs()[workspace_.active()].id != tabId ||
        !workspace_.transferActiveTo(destination.workspace_)) {
        if (auto* source = WindowManager::resolve(sourceId); source && source->lifecycle_.active())
            source->finishSessionSwitch();
        if (auto* target = WindowManager::resolve(targetId); target && target->lifecycle_.active())
            target->finishSessionSwitch();
        return false;
    }
    auto& moved = destination.workspace_.tabs().back();
    visitLeaves(*moved.root, [&](Pane& pane) {
        pane.grid = {};
        pane.needsSnapshot = true;
        pane.snapshotHover.reset();
        pane.terminal->rebind(destination.window_, destination.dpi_);
    });
    // The binding is committed. A presentation failure must not discard the new window.
    try {
        destination.layout();
        if (WindowManager::resolve(targetId)) destination.finishSessionSwitch();
    } catch (...) {
        diagnoseException(DiagnosticOperation::WindowMessage);
        if (WindowManager::resolve(targetId)) SetTimer(targetId.handle, StartupTimer, 100, nullptr);
    }
    if (!WindowManager::resolve(sourceId)) return true;
    if (workspace_.tabs().empty()) closeWindowSessions();
    else {
        layout();
        finishSessionSwitch();
    }
    return true;
}

void Window::moveTabToWindow(WindowId destination) {
    const bool create = !destination.handle;
    const auto session = terminal()->id();
    const auto sender = id();
    auto* target = create ? WindowManager::lookup(createWindow(manager_, {}, config_, true, WindowStart::ReceiveTab))
                          : WindowManager::resolve(destination);
    if (!target) {
        MessageBeep(MB_ICONWARNING);
        return;
    }
    const auto targetId = target->id();
    try {
        if (!WindowManager::resolve(sender) || !terminal() || terminal()->id() != session ||
            !transferTab(*target)) {
            if (create && WindowManager::resolve(targetId)) DestroyWindow(targetId.handle);
            MessageBeep(MB_ICONWARNING);
            return;
        }
    } catch (...) {
        if (create && WindowManager::resolve(targetId)) {
            if (target->workspace_.tabs().empty()) DestroyWindow(targetId.handle);
            else ShowWindow(targetId.handle, SW_SHOW);
        }
        throw;
    }
    if (WindowManager::resolve(targetId)) {
        ShowWindow(targetId.handle, IsIconic(targetId.handle) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(targetId.handle);
    }
}

bool Window::canSplit(bool stacked) {
    auto* leaf = focus();
    return leaf && leaf->area.right - leaf->area.left >= scale(stacked ? 110 : 210) &&
           leaf->area.bottom - leaf->area.top >= scale(stacked ? 140 : 65);
}

void Window::split(bool stacked) {
    if (!Terminal::hasCapacity()) { MessageBeep(MB_ICONWARNING); return; }
    if (!canSplit(stacked)) return;
    auto* leaf = focus();
    auto& current = *leaf->terminal;
    auto second = pane(current.inheritedDirectory(current.profile() != nullptr),
                       current.shell(), current.profile());
    auto first = std::make_unique<Pane>();
    beginSessionSwitch();
    workspace_.split(std::move(first), std::move(second), stacked);
    layout();
    terminal()->start();
    finishSessionSwitch();
}

void Window::closePane() {
    if (!lifecycle_.active()) return;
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
    layout();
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
    auto& current = *selected->terminal;
    auto start = directory.empty() ? current.inheritedDirectory(true) : StartingDirectory(std::move(directory));
    auto replacement = newTerminal(std::move(start), current.shell(), current.profile());
    beginSessionSwitch();
    workspace_.replaceFocusedSession(manager_.sessions.attach(std::move(replacement)));
    layout();
    selected->terminal->start();
    finishSessionSwitch();
}

void Window::closeWindowSessions(bool waitForSave) {
    if (!lifecycle_.active()) return;
    if (waitForSave && files_.deferClose()) {
        lifecycle_.waitForSave();
        return;
    }
    if (std::ranges::any_of(workspace_.tabs(), [&](const Tab& tab) { return needsCloseConfirmation(*tab.root); }) &&
        !reviewClose(L"Close this window?")) return;
    saveWindowSize();
    if (!lifecycle_.retire()) return;
    scheduleFrameDeadline({});
    finishOutputFrame();
    manager_.retiring();
    beginSessionSwitch();
    ShowWindow(window_, SW_HIDE);
    while (!workspace_.tabs().empty()) retire(workspace_.removeTab(0));
    updateTaskbarProgress();
    if (reaper_.pending().empty()) DestroyWindow(window_);
}

void Window::reapSessions() {
    if (reaper_.reap() && !lifecycle_.retiring()) {
        if (reaper_.delayed()) MessageBeep(MB_ICONWARNING);
        redraw();
    }
    if (reaper_.pending().empty()) {
        reapFallback_ = false;
        KillTimer(window_, ReapTimer);
        if (lifecycle_.retiring()) DestroyWindow(window_);
    }
}

}
