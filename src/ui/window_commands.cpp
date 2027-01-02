#include "window.h"
#include "diagnostics.h"

namespace still {
Window::CommandState Window::commandState(ShortcutAction action, const CommandArgs& args) {
    using enum ShortcutAction;
    if (!lifecycle_.active() || static_cast<size_t>(action) >= std::size(commandRegistry))
        return {L"Window unavailable"};
    const auto& definition = commandDefinition(action);
    if (args.source && args.source != window_ && (!IsChild(window_, args.source) || GetFocus() != args.source))
        return {L"Focus changed"};
    if (definition.context != CommandContext::Window && !terminal()) return {L"No active session"};
    const auto count = workspace_.tabs().size();
    const auto active = workspace_.active();
    if (definition.context == CommandContext::Split && workspace_.tabs()[active].root->terminal)
        return {L"Requires a split"};
    if (definition.tabNumber) {
        if (definition.tabNumber > count) return {L"Tab unavailable"};
        return {{}, definition.tabNumber == active + 1};
    }
    const bool edit = args.source && args.source == searchBar_.input();
    switch (action) {
    case SplitRight:
    case SplitDown:
        if (!canSplit(action == SplitDown)) return {L"Pane too small"};
        [[fallthrough]];
    case NewTab:
    case NewWindow:
    case LaunchProfile:
        if (!Terminal::hasCapacity()) return {L"Session limit reached"};
        break;
    case NextTab:
    case PreviousTab:
        if (count < 2) return {L"No target tab"};
        break;
    case LastTab:
        if (workspace_.lastTab() == active || workspace_.lastTab() >= count) return {L"No target tab"};
        break;
    case MoveTabLeft:
    case MoveTabRight:
        if (action == MoveTabLeft ? !active : active + 1 >= count) return {L"No target tab"};
        break;
    case MoveTabNewWindow:
    case MoveTabNextWindow: {
        if (!canMoveTab()) return {L"Session busy"};
        if (action == MoveTabNewWindow) break;
        auto* target = nextDestination();
        if (!target || (args.destination.handle && WindowManager::resolve(args.destination) != target))
            return {L"No other window"};
        return {{}, false, target->id()};
    }
    case FocusLeft:
    case FocusRight:
    case FocusDown:
    case FocusUp:
        if (!workspace_.neighbor((action == FocusRight) - (action == FocusLeft),
                                 (action == FocusDown) - (action == FocusUp))) return {L"No adjacent pane"};
        break;
    case ResizeLeft:
    case ResizeRight:
    case ResizeDown:
    case ResizeUp:
        if (workspace_.tabs()[active].maximized) return {L"Restore panes first"};
        if (!workspace_.divider(action == ResizeUp || action == ResizeDown)) return {L"No divider"};
        break;
    case MaximizePane: return {{}, workspace_.tabs()[active].maximized};
    case Leader:
        if (actionHint(config_.shortcutStyle, bindings_, action).empty()) return {L"Assign a shortcut first"};
        if (copying_) return {L"Exit copy mode first"};
        return {{}, leader_};
    case Search: return {{}, searching()};
    case CopyMode: return {{}, copying_};
    case Copy:
        if (edit) {
            DWORD start{}, end{};
            SendMessageW(args.source, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
            if (start == end) return {L"No selection"};
        } else if (!terminal()->hasSelection()) return {L"No selection"};
        break;
    case Paste:
        if (!edit && terminal()->readOnly()) return {L"Read-only session"};
        break;
    case SelectTab:
    case CloseTab:
        if (args.index >= count) return {L"Tab unavailable"};
        return {{}, action == SelectTab && args.index == active};
    case SaveSelection:
        if (!terminal()->hasSelection()) return {L"No selection"};
        break;
    case CopyInput:
    case InsertInput:
        if (!args.output || terminal()->commandInput().empty()) return {L"No command"};
        if (action == InsertInput && !terminal()->atShellPrompt()) return {L"Requires a shell prompt"};
        break;
    case CopyCommand:
        if (!args.output) return {L"No command output"};
        break;
    case OpenDirectory:
    case ClearScreen:
        if (terminal()->readOnly()) return {L"Read-only session"};
        break;
    case RecentDirectories:
        if (recentDirectories_.empty()) return {L"No recent directories"};
        break;
    case Directory:
        if (args.index >= menuDirectories_.size()) return {L"Directory unavailable"};
        break;
    case ViewImage:
        if (menuImage_.expired()) return {L"Image unavailable"};
        break;
    case OpenSnapshot:
    case SaveSnapshot:
        if (!Terminal::snapshotsAvailable()) return {L"Snapshots unavailable"};
        if (action == SaveSnapshot && (terminal()->snapshotLoading() || terminal()->snapshotIncomplete()))
            return {L"Incomplete snapshot"};
        break;
    case Updates:
        if (manager_.updates && manager_.updates->inProgress()) return {L"Checking for updates…"};
        break;
    case Release:
        if (manager_.availableUpdate().empty()) return {L"Update unavailable"};
        break;
    default: break;
    }
    return {};
}

bool Window::shortcut(WPARAM key, GhosttyMods mods, HWND source, bool repeat) {
    const auto action = shortcutFor(config_.shortcutStyle, bindings_, key, mods);
    if (!action) return false;
    if (repeat && !commandDefinition(*action).repeatable) return true;
    execute(*action, {.source = source});
    // A disabled binding still owns its chord. Never forward it to the shell.
    return true;
}

bool Window::execute(ShortcutAction command, CommandArgs args) {
    const auto state = commandState(command, args);
    if (!state.enabled()) return false;
    if (args.palette) {
        std::erase(recentCommands_, command);
        recentCommands_.insert(recentCommands_.begin(), command);
    }
    const auto source = args.source;
    switch (command) {
    case ShortcutAction::FocusNext:
    case ShortcutAction::FocusPrevious:
        cycleFocus(command == ShortcutAction::FocusPrevious);
        break;
    case ShortcutAction::ContextMenu: openTerminalMenu(args.point); break;
    case ShortcutAction::Leader:
        if (!copying_) {
            SetFocus(window_);
            leader_ = SetTimer(window_, LeaderTimer, 2500, nullptr) != 0;
            redraw();
        }
        break;
    case ShortcutAction::Hints:
        if (terminal()) {
            cancelDrag();
            releaseKeys();
            SetFocus(window_);
            hints_ = terminal()->visibleHints();
            if (hints_.empty()) MessageBeep(MB_ICONINFORMATION);
            redraw();
        }
        break;
    case ShortcutAction::CopyMode:
        if (terminal()) {
            cancelDrag();
            releaseKeys();
            SetFocus(window_);
            const auto& cursor = terminal()->publishedFrame().cursor;
            copyCell_ = cursor.viewport_has_value ? POINT{cursor.viewport_x, cursor.viewport_y} : POINT{};
            copying_ = true;
            redraw();
        }
        break;
    case ShortcutAction::Palette:
    case ShortcutAction::Sessions:
    case ShortcutAction::RenameTab:
        openPicker(command);
        break;
    case ShortcutAction::NewTab: newTab(); break;
    case ShortcutAction::ShellMenu: openShellMenu(); break;
    case ShortcutAction::NewWindow:
        openWindow(manager_, {.inheritedDirectory = terminal() ? terminal()->inheritedDirectory() : StartingDirectory{}}, config_);
        break;
    case ShortcutAction::Close: closePane(); break;
    case ShortcutAction::SplitRight: split(false); break;
    case ShortcutAction::SplitDown: split(true); break;
    case ShortcutAction::Search: toggleSearch(true); break;
    case ShortcutAction::OpenConfig: openConfig(); break;
    case ShortcutAction::CopyLastCommand:
    case ShortcutAction::CopyLastOutput:
    case ShortcutAction::SelectLastOutput:
        if (terminal() && terminal()->lastOutput(command == ShortcutAction::SelectLastOutput)) {
            if (command == ShortcutAction::CopyLastOutput) copy(true);
            else if (command == ShortcutAction::SelectLastOutput) redrawPane(*focus());
            else if (auto text = terminal()->commandInput(); !text.empty()) writeClipboard(window_, text);
        } else MessageBeep(MB_ICONINFORMATION);
        break;
    case ShortcutAction::CopyDiagnostics: {
        const auto report = diagnosticSummary();
        if (!writeClipboard(window_, report))
            showNotice(window_, L"Still Terminal diagnostics", report.c_str());
        break;
    }
    case ShortcutAction::Copy:
        if (source && source == searchBar_.input()) SendMessageW(source, WM_COPY, 0, 0);
        else copy();
        break;
    case ShortcutAction::Paste:
        if (source && source == searchBar_.input()) SendMessageW(source, WM_PASTE, 0, 0);
        else paste();
        break;
    case ShortcutAction::PreviousTab:
    case ShortcutAction::NextTab:
        if (!workspace_.tabs().empty()) {
            const auto step = command == ShortcutAction::PreviousTab ? workspace_.tabs().size() - 1 : 1;
            selectTab((workspace_.active() + step) % workspace_.tabs().size());
        }
        break;
    case ShortcutAction::Tab1:
    case ShortcutAction::Tab2:
    case ShortcutAction::Tab3:
    case ShortcutAction::Tab4:
    case ShortcutAction::Tab5:
    case ShortcutAction::Tab6:
    case ShortcutAction::Tab7:
    case ShortcutAction::Tab8:
    case ShortcutAction::Tab9:
        selectTab(commandDefinition(command).tabNumber - 1);
        break;
    case ShortcutAction::LastTab:
        if (focus()) selectTab(workspace_.lastTab());
        break;
    case ShortcutAction::MoveTabLeft:
    case ShortcutAction::MoveTabRight:
        cancelDrag();
        workspace_.moveTab(workspace_.active(), workspace_.active() + (command == ShortcutAction::MoveTabLeft ? -1 : 1));
        layout();
        redraw();
        break;
    case ShortcutAction::MoveTabNewWindow:
    case ShortcutAction::MoveTabNextWindow:
        moveTabToWindow(state.destination);
        return true;
    case ShortcutAction::FocusLeft:
    case ShortcutAction::FocusDown:
    case ShortcutAction::FocusUp:
    case ShortcutAction::FocusRight:
        focusPane(workspace_.neighbor((command == ShortcutAction::FocusRight) - (command == ShortcutAction::FocusLeft),
                                      (command == ShortcutAction::FocusDown) - (command == ShortcutAction::FocusUp)));
        break;
    case ShortcutAction::ResizeLeft:
    case ShortcutAction::ResizeDown:
    case ShortcutAction::ResizeUp:
    case ShortcutAction::ResizeRight:
    case ShortcutAction::MaximizePane:
    case ShortcutAction::EqualizePanes:
        if (focus()) {
            cancelDrag();
            if (command == ShortcutAction::MaximizePane) workspace_.maximize();
            else if (command == ShortcutAction::EqualizePanes) workspace_.equalize();
            else {
                const bool vertical = command == ShortcutAction::ResizeUp || command == ShortcutAction::ResizeDown;
                const int sign = command == ShortcutAction::ResizeLeft || command == ShortcutAction::ResizeUp ? -1 : 1;
                workspace_.resizeDivider(vertical, sign * (vertical ? graphics_.cellHeight() : 2 * graphics_.cellWidth()));
            }
            layout();
            redraw();
        }
        break;
    case ShortcutAction::PreviousPane: cyclePane(-1); break;
    case ShortcutAction::NextPane: cyclePane(1); break;
    case ShortcutAction::ZoomIn: zoomFont(1); break;
    case ShortcutAction::ZoomOut: zoomFont(-1); break;
    case ShortcutAction::ResetZoom: zoomFont(0); break;
    case ShortcutAction::ScrollUp:
    case ShortcutAction::ScrollDown:
        if (auto* pane = focus()) {
            pane->terminal->scrollPage(command == ShortcutAction::ScrollUp ? -1 : 1);
            redrawPane(*pane);
        }
        break;
    case ShortcutAction::ScrollTop:
    case ShortcutAction::ScrollBottom:
        if (auto* pane = focus()) {
            pane->terminal->scrollTo(command == ShortcutAction::ScrollBottom ? 1. : 0.);
            redrawPane(*pane);
        }
        break;
    case ShortcutAction::PreviousPrompt:
    case ShortcutAction::NextPrompt:
        if (auto* pane = focus()) {
            pane->terminal->scroll(command == ShortcutAction::PreviousPrompt ? -1 : 1, true);
            redrawPane(*pane);
        }
        break;
    case ShortcutAction::SelectTab: selectTab(args.index); break;
    case ShortcutAction::CloseTab: closeTab(args.index); break;
    default: return executeMenu(command, args);
    }
    return true;
}
}
