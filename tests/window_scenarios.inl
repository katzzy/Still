// Compiled into a separate executable so the tests drive the real window procedure.
#include "window_controls.inl"
#include "window_rendering.inl"
#include "window_dialogs.inl"
#include "window_fonts.inl"
#include "settings_controls.inl"
#include "settings_reload.inl"

bool testClipboardReadLifetime() {
    ClipboardState state;
    state.setReviewing(true);
    if (state.canStart(std::nullopt) || state.canStart(ClipboardPolicy::Ask) ||
        !state.canStart(ClipboardPolicy::Allow)) return false;
    state.start({{}, ClipboardPolicy::Allow, 1, 100, true, 42});
    if (state.canStart(ClipboardPolicy::Allow) || state.shouldCancel(false) ||
        !state.shouldCancel(true) || !state.timerFallback()) return false;
    const auto request = state.take();
    state.setReviewing(false);
    if (request.sequence != 42 || state.timerFallback() || !state.canStart(std::nullopt)) return false;
    state.start({{}, std::nullopt, 2, 200, false, 43});
    return state.shouldCancel(false);
}

bool testMenuChoiceLifetime(const Config& config) {
    MenuState state;
    ConfigStatus status;
    UINT_PTR sequence = 0;
    const std::vector<ShortcutBinding> bindings;
    MenuController controller(state, nullptr, 96, config, bindings, status, sequence, 12,
                              [](ShortcutAction, const CommandArgs&) { return CommandState{}; });
    const auto prepare = [&] {
        state.popup = std::make_unique<PopupMenu>(96, config, ShellChosen);
        controller.prepareMenu(*state.popup);
        state.popup->append(L"Enabled", 1);
        state.popup->append(L"Disabled", 2, false, false);
        return state.popup->ticket;
    };
    const auto old = prepare();
    const auto current = prepare();
    if (controller.takeChoice(ShellChosen, 1, old, true) || !state.popup ||
        controller.takeChoice(ShellChosen, 2, current, true)) return false;
    const auto stale = prepare();
    ++status.generation;
    if (controller.takeChoice(ShellChosen, 1, stale, true)) return false;
    const auto valid = prepare();
    return controller.takeChoice(ShellChosen, 1, valid, true) && !state.popup;
}

int runWindowTests(bool simulateTimeout, bool graphicsOnly, bool configReload) {
    WindowManager manager;
    if (configReload) settingsStage("Initialize the primary window");
    APTTYPE apartment{};
    APTTYPEQUALIFIER qualifier{};
    if (FAILED(CoGetApartmentType(&apartment, &qualifier)) || (apartment != APTTYPE_MAINSTA && apartment != APTTYPE_STA)) {
        std::fputs("The window thread must initialize an STA before creating windows.\n", stderr);
        return 1;
    }
    LaunchOptions options;
    if (simulateTimeout || graphicsOnly || configReload) options.shell = Shell::Cmd;
    Config config;
    config.directory = environment(L"SystemRoot");
    config.confirmCloseSurface = ConfirmCloseSurface::Never;
    if (!testClipboardReadLifetime()) {
        std::fputs("Clipboard review must gate reads and preserve explicit background policy.\n", stderr);
        return 1;
    }
    if (!testMenuChoiceLifetime(config)) {
        std::fputs("Menu selection must reject disabled, replaced and stale choices.\n", stderr);
        return 1;
    }
    const auto hwnd = createWindow(manager, options, config);
    if (!hwnd) {
        std::fputs("Could not create the test window.\n", stderr);
        return 1;
    }
    auto& window = *reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (simulateTimeout) {
        const auto other = createWindow(manager, options, config);
        if (!other) return 2;
        auto& last = *reinterpret_cast<Window*>(GetWindowLongPtrW(other, GWLP_USERDATA));
        const auto start = GetTickCount64() + 3000;
        while (!window.terminal()->status().empty() || !last.terminal()->status().empty()) {
            if (window.terminal()->finished() || last.terminal()->finished() || GetTickCount64() >= start) return 2;
            Sleep(10);
        }
        TerminalTestAccess::delayShutdown(*window.terminal(), 25000);
        TerminalTestAccess::delayShutdown(*last.terminal(), 500);
        SendMessageW(hwnd, WM_CLOSE, 0, 0);
        // Exercise the normal maintenance path after simulating a failed window timer.
        KillTimer(hwnd, ReapTimer);
        window.reapFallback_ = true;
        const auto isolationDeadline = GetTickCount64() + SessionShutdownGraceMs + 250;
        while (IsWindow(hwnd) && IsWindow(other) && GetTickCount64() < isolationDeadline) {
            Window::maintainWindows(manager);
            Sleep(40);
        }
        if (!IsWindow(hwnd) || !IsWindow(other) || last.lifecycle_.retiring() || window.reaper_.pending().empty() ||
            !window.reaper_.pending().front()->shutdownOverdue() ||
            diagnosticSummary().find(L"Closing ConPTY") == std::wstring::npos ||
            last.terminal()->paste(L"echo STILL-SHUTDOWN-ISOLATED", false) != PasteResult::Queued) {
            std::fputs("A stalled session should stay isolated while another window accepts input.\n", stderr);
            return 3;
        }
        last.newTab();
        if (last.workspace_.tabs().size() != 2) {
            std::fputs("Another window should still be able to open a session after a shutdown timeout.\n", stderr);
            return 3;
        }
        SendMessageW(other, WM_CLOSE, 0, 0);
        const auto completeBy = GetTickCount64() + 4000;
        while (IsWindow(other) && GetTickCount64() < completeBy) {
            Window::maintainWindows(manager);
            Sleep(40);
        }
        if (IsWindow(other)) return 4;
        constexpr char result[] = "Final window finished cleaning up\n";
        DWORD written{};
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), result, sizeof(result) - 1, &written, nullptr);
        // The deadline must still fire when the UI thread stops dispatching messages.
        Sleep(SessionShutdownGraceMs + 2000);
        return 5;
    }
    const auto require = [](bool success, const char* message) {
        if (!success) std::fprintf(stderr, "%s\n", message);
        return success;
    };
    const auto canceled = [&] {
        return window.input_.gesture().tabDrag == SIZE_MAX && !window.input_.gesture().draggingTab && !window.input_.gesture().dividerDrag &&
               !window.input_.gesture().scrollbarPane &&
               !window.input_.gesture().pointerPane && !window.input_.gesture().selectionDrag && !window.input_.gesture().selectionStarted && window.input_.gesture().pointerButtons.none() &&
               GetCapture() != hwnd;
    };
    const auto mouse = [&](UINT message, RECT area) {
        SendMessageW(hwnd, message, message == WM_LBUTTONUP ? 0 : MK_LBUTTON,
                     MAKELPARAM((area.left + area.right) / 2, (area.top + area.bottom) / 2));
    };
    const auto tests = [&] {
        if (!require(window.graphicsReady_, "Initial DirectWrite resources")) return false;
        if (configReload) {
            settingsStage("Create the peer window");
            const auto peerWindow = createWindow(manager, options, config);
            if (!require(peerWindow != nullptr, "Open a second window for config reload")) return false;
            auto& peer = *reinterpret_cast<Window*>(GetWindowLongPtrW(peerWindow, GWLP_USERDATA));
            if (!require(GraphicsTestAccess::sharing(window.graphics_, peer.graphics_),
                         "Share devices but isolate presenters, recovery and WARP")) return false;
            if (!require(GraphicsTestAccess::layers(peer.graphics_),
                         "Resize, detach and recover optional composition surfaces")) return false;
            peer.zoomFont(2);
            const bool reloaded = testConfigurationReload(manager, hwnd, *window.terminal(), *peer.terminal(), window.config_);
            if (!require(peer.points_ == window.points_ + 2 && peer.zoomOffset_ == 2,
                         "Reload must preserve the peer's independent zoom offset")) return false;
            peer.zoomFont(0);
            const auto tabs = peer.workspace_.tabs().size();
            const auto peerId = peer.id();
            if (!require(WindowManager::resolve(peerId) == &peer &&
                         !WindowManager::resolve({peerWindow, peerId.generation + 1}),
                         "Window lookup rejects another generation of the same handle")) return false;
            peer.menu_.popup = std::make_unique<PopupMenu>(96, config, ShellChosen);
            peer.menus().prepareMenu(*peer.menu_.popup);
            peer.menu_.popup->append(L"Launch", 0);
            --peer.menu_.popup->generation;
            SendMessageW(peerWindow, ShellChosen, 0, peer.menu_.popup->ticket);
            if (!require(peer.workspace_.tabs().size() == tabs,
                         "A shell selection queued before configuration reload must not launch a tab")) return false;
            settingsStage("Close the peer and dispatch late timer and paint messages");
            TerminalTestAccess::delayShutdown(*peer.terminal(), 150);
            const auto previousClosing = manager.closingCount();
            SendMessageW(peerWindow, WM_CLOSE, 0, 0);
            if (!require(IsWindow(peerWindow) && peer.workspace_.tabs().empty(),
                         "The closing peer should retain its HWND while sessions retire")) return false;
            SendMessageW(peerWindow, WM_CLOSE, 0, 0);
            SendMessageW(peerWindow, ShellChosen, 0, manager.configStatus.generation);
            if (!require(manager.closingCount() == previousClosing + 1 && peer.workspace_.tabs().empty(),
                         "Repeated close and late shell selection must not restart or double-count retirement")) return false;
            const auto redraws = peer.uiCounters_.redraws;
            SendMessageW(peerWindow, WM_TIMER, FrameDeadlineTimer, 0);
            if (!require(peer.uiCounters_.redraws == redraws,
                         "A late frame deadline should not redraw a closing window")) return false;
            peer.headerDirty_ = true;
            InvalidateRect(peerWindow, nullptr, FALSE);
            SendMessageW(peerWindow, WM_PAINT, 0, 0);
            if (!require(!GetUpdateRect(peerWindow, nullptr, FALSE) && peer.headerDirty_,
                         "A late paint should validate the closing window without drawing retired tabs")) return false;
            const auto deadline = GetTickCount64() + 3000;
            while (IsWindow(peerWindow) && GetTickCount64() < deadline) {
                Window::maintainWindows(manager);
                Sleep(10);
            }
            if (!require(reloaded && !IsWindow(peerWindow) && !WindowManager::resolve(peerId) &&
                         manager.closingCount() == previousClosing,
                         "Config reload preserves the current session, OSC colors, and previous valid settings")) return false;
            settingsStage("Reopen settings and verify the modeless dialog");
            const auto settingsDialog = openSettings(hwnd, window.config_);
            const bool singleDialog = settingsDialog && openSettings(hwnd, window.config_) == settingsDialog &&
                GetDlgItem(settingsDialog, IDOK) && GetDlgItem(settingsDialog, IDCANCEL) &&
                testDialogCaption(settingsDialog, GetDlgItem(settingsDialog, 200));
            if (settingsDialog) DestroyWindow(settingsDialog);
            return require(singleDialog, "Settings opens a single modeless dialog with save and cancel controls");
        }
        if (graphicsOnly) {
            if (GetEnvironmentVariableW(L"STILL_BENCHMARK_RENDER_THREAD", nullptr, 0) &&
                !require(benchmarkRenderScheduling(config), "Compare rendering schedules")) return false;
            return require(testKittyCompositing(window.graphics_), "Kitty bitmap layers and clipping") &&
                   require(testInlineCompositing(hwnd, window.graphics_, 0x202020, 0xeeeeee),
                           "Inline images preserve their pixels and split boundaries with the dark palette") &&
                   require(testInlineCompositing(hwnd, window.graphics_, 0x000000, 0xffff00),
                           "Inline images preserve their pixels and split boundaries with high-contrast colors");
        }
        const auto testCommandRouting = [&] {
            using Action = ShortcutAction;
            const auto sender = createWindow(manager, {.shell = Shell::Cmd}, config);
            auto* source = WindowManager::lookup(sender);
            if (!source) return false;
            const auto original = source->id();
            const auto picker = [&] {
                auto menu = std::make_unique<PopupMenu>(96, config, PickerChosen, static_cast<LPARAM>(Action::Palette));
                source->menus().prepareMenu(*menu);
                source->menus().populateCommands(*menu);
                menu->filterHistory();
                source->menu_.popup = std::move(menu);
                return source->menu_.popup->ticket;
            };
            const auto choose = [&](LPARAM ticket, Action action) {
                SendMessageW(sender, PickerChosen, static_cast<WPARAM>(action), ticket);
            };
            const auto stale = picker();
            const auto current = picker();
            choose(stale, Action::SplitRight);
            if (!source->menu_.popup || source->menu_.popup->ticket != current || source->execute(Action::MaximizePane))
                return false;
            auto& menu = *source->menu_.popup;
            for (const auto& item : menu.options) {
                const auto action = static_cast<Action>(item.command);
                const auto state = source->commandState(action, {});
                if (state.enabled() != item.enabled || state.checked != item.checked ||
                    (!item.enabled && (item.shortcut.empty() || item.shortcut != state.reason))) return false;
            }
            menu.query = L"pane.splitRight";
            menu.filterHistory();
            if (menu.items.size() != 2 || menu.items[1].label != L"Split Right") return false;
            choose(current, Action::SplitRight);
            if (source->menu_.recent != std::vector{Action::SplitRight}) return false;
            const auto otherPane = source->workspace_.visibleRoot()->first.get();
            if (!otherPane) return false;
            const auto beforeFocus = picker();
            source->focusPane(otherPane);
            choose(beforeFocus, Action::MaximizePane);
            if (source->workspace_.tabs()[0].maximized || !source->execute(Action::MaximizePane) ||
                !source->commandState(Action::MaximizePane, {}).checked || source->execute(Action::ResizeRight))
                return false;
            source->leaderKey('Z', 0);
            if (source->workspace_.tabs()[0].maximized) return false;
            const auto receiver = createWindow(manager, {}, config, false, WindowStart::ReceiveTab);
            if (!receiver) return false;
            ShowWindow(receiver, SW_SHOWNOACTIVATE);
            const auto pending = picker();
            if (source->menu_.popup->destination.handle != receiver) return false;
            DestroyWindow(receiver);
            const bool visible = IsWindowVisible(hwnd) != FALSE;
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            choose(pending, Action::MoveTabNextWindow);
            if (WindowManager::resolve(original) != source || source->menu_.recent.size() != 1) return false;
            auto* session = source->terminal();
            source->bindings_.push_back({Action::MoveTabNewWindow, VK_F11});
            if (!source->pretranslate(MSG{sender, WM_KEYDOWN, VK_F11, 1}) || WindowManager::resolve(original))
                return false;
            Window* moved = nullptr;
            for (auto* candidate : WindowManager::snapshot())
                if (candidate->terminal() == session) moved = candidate;
            if (!moved || moved->nextDestination() != &window) return false;
            const auto second = moved->id();
            if (!moved->execute(Action::MoveTabNextWindow) || WindowManager::resolve(second) ||
                window.terminal() != session) return false;
            window.closeTab(window.workspace_.active());
            if (!visible) ShowWindow(hwnd, SW_HIDE);
            return true;
        };
        if (!require(testCommandRouting(), "Commands must validate popup, pane and receiver identity across both moves"))
            return false;
        const auto testTabTransfer = [&] {
            const auto source = createWindow(manager, {.shell = Shell::Cmd}, config);
            const auto target = createWindow(manager, {}, config, false, WindowStart::ReceiveTab);
            auto* from = WindowManager::lookup(source);
            auto* to = WindowManager::lookup(target);
            if (!from || !to || !to->graphicsReady_ || to->terminal()) return false;
            from->split(false);
            auto* root = from->workspace_.visibleRoot();
            auto* focused = from->terminal();
            const auto session = focused->id();
            const auto original = window.terminal();
            if (!root->first || !root->second || from->transferTab(*from)) return false;
            to->graphicsReady_ = false;
            if (from->transferTab(*to) || from->terminal() != focused || to->terminal()) return false;
            to->graphicsReady_ = true;
            if (!from->transferTab(*to)) return false;
            if (IsWindow(source) || to->terminal() != focused || to->workspace_.visibleRoot() != root ||
                manager.sessions.find(session) != focused || focused->finished()) return false;
            MSG update{};
            bool routed = false;
            while (PeekMessageW(&update, target, SessionUpdate, SessionUpdate, PM_REMOVE)) {
                routed |= update.wParam == session;
                DispatchMessageW(&update);
            }
            if (!routed || !to->transferTab(window) || IsWindow(target) || window.terminal() != focused ||
                window.workspace_.visibleRoot() != root || focused->finished()) return false;
            window.closeTab(window.workspace_.active());
            return window.terminal() == original && !manager.sessions.find(session);
        };
        if (!require(testTabTransfer(), "A live split tab retains its sessions and targets updates to each receiving window"))
            return false;
        const auto closeConfirmation = [&] {
            const auto owner = createWindow(manager, {.shell = Shell::Cmd}, config);
            if (!owner) return false;
            auto& state = *reinterpret_cast<Window*>(GetWindowLongPtrW(owner, GWLP_USERDATA));
            ShowWindow(owner, SW_SHOWNORMAL);
            MONITORINFO monitor{sizeof(monitor)};
            if (GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor)) {
                const auto& work = monitor.rcWork;
                SetWindowPos(owner, nullptr, work.left, work.top, (work.right - work.left) * 2 / 3,
                             (work.bottom - work.top) * 2 / 3, SWP_NOACTIVATE | SWP_NOZORDER);
            }
            state.config_.confirmCloseSurface = ConfirmCloseSurface::Always;
            state.split(false);
            const auto pane = state.terminal()->id();
            auto& workspace = state.workspace_;
            auto* root = workspace.visibleRoot();
            if (!require(workspace.neighbor(-1, 0) == root->first.get() && !workspace.neighbor(1, 0),
                         "Directional navigation finds the adjacent pane and stops at edges")) return false;
            workspace.resizeDivider(false, 24);
            const auto ratio = root->ratio;
            workspace.maximize();
            state.layout();
            if (!require(workspace.visibleRoot() == state.focus() && ratio > 0.5, "Maximize shows the resized active pane")) return false;
            workspace.maximize();
            state.layout();
            if (!require(workspace.visibleRoot() == root && root->ratio == ratio, "Restore retains divider position")) return false;
            workspace.equalize();
            state.layout();
            const bool split = state.workspace_.tabs().front().root->first &&
                testCloseReview(owner, L"Close this split?", false, [&] { state.closePane(); }) &&
                state.terminal()->id() == pane &&
                testCloseReview(owner, L"Close this split?", true, [&] { state.closePane(); }) &&
                state.terminal()->id() != pane && !state.workspace_.tabs().front().root->first;
            state.newTab({}, Shell::Cmd);
            const auto active = state.terminal()->id();
            const bool tab = state.workspace_.tabs().size() == 2 &&
                testCloseReview(owner, L"Close this tab?", false, [&] { state.closeTab(0); }) &&
                state.workspace_.tabs().size() == 2 &&
                testCloseReview(owner, L"Close this tab?", true, [&] { state.closeTab(0); }) &&
                state.workspace_.tabs().size() == 1 && state.terminal()->id() == active;
            const auto close = [&] { SendMessageW(owner, WM_CLOSE, 0, 0); };
            const bool windowed = testCloseReview(owner, L"Close this window?", false, close) && !state.lifecycle_.retiring();
            ShowWindow(owner, SW_MAXIMIZE);
            const bool maximized = IsZoomed(owner) &&
                testCloseReview(owner, L"Close this window?", false, close) && !state.lifecycle_.retiring();
            std::promise<HRESULT> slowSave;
            state.files_.writeForTest() = slowSave.get_future();
            close();
            state.files_.expireClose();
            const bool cancelled = testNotice(owner, L"File still saving",
                L"Closing may interrupt the save. Cancel keeps this window open and lets the save continue.",
                true, [&] { state.advanceFileTasks(); }) && !state.files_.closeDeferred();
            slowSave.set_value(S_OK);
            state.advanceFileTasks();
            if (!require(cancelled && !state.lifecycle_.retiring(), "Cancelling a delayed close survives late save success"))
                return false;
            std::promise<HRESULT> cancelledSave;
            state.files_.writeForTest() = cancelledSave.get_future();
            close();
            cancelledSave.set_value(HRESULT_FROM_WIN32(ERROR_CANCELLED));
            state.advanceFileTasks();
            if (!require(IsWindow(owner) && state.lifecycle_.active() && !state.files_.closeDeferred(),
                         "Refusing an overwrite must cancel the deferred close")) return false;
            std::promise<HRESULT> pendingSave;
            state.files_.writeForTest() = pendingSave.get_future();
            state.closeTab(0);
            const bool deferred = IsWindow(owner) && !state.lifecycle_.retiring() && state.files_.closeDeferred();
            pendingSave.set_value(S_OK);
            const bool closed = IsWindow(owner) &&
                testCloseReview(owner, L"Close this window?", true, [&] { state.advanceFileTasks(); });
            if (IsWindow(owner) && !state.lifecycle_.retiring()) {
                state.config_.confirmCloseSurface = ConfirmCloseSurface::Never;
                close();
            }
            const auto deadline = GetTickCount64() + 3000;
            while (IsWindow(owner) && GetTickCount64() < deadline) {
                Window::maintainWindows(manager);
                Sleep(10);
            }
            const bool splitPassed = require(split, "Split close confirmation preserves or removes only the focused pane");
            const bool tabPassed = require(tab, "Tab close confirmation can cancel or close an inactive tab");
            const bool windowPassed = require(windowed && maximized && deferred && closed && !IsWindow(owner),
                "Closing the last tab waits for snapshot saving and then runs close confirmation");
            return splitPassed && tabPassed && windowPassed;
        };
        if (!closeConfirmation()) return false;
        if (!require(testImageUploadRecovery(hwnd), "Image uploads retry with bounded delays after successful Present"))
            return false;
        if (!require(testTerminalFonts(hwnd), "Terminal fonts preserve fixed grid metrics and diagnose fallback"))
            return false;
        if (!require(testLinkHoverRendering(hwnd),
                     "Link hover uses blue or the high-contrast color, preserves selection, and clears on exit"))
            return false;
        if (!require(testProgrammingLigatures(hwnd),
                     "Programming ligatures preserve grid columns and break at cursor and selection boundaries"))
            return false;
        const auto startup = [&](LaunchOptions launch, const wchar_t* expectedProfile, const std::wstring& directory) {
            Config config;
            config.directory = environment(L"SystemRoot");
            config.confirmCloseSurface = ConfirmCloseSurface::Never;
            config.defaultProfile = L"Build Tools";
            config.profiles.push_back({.name = config.defaultProfile, .executable = shellPath(Shell::Cmd, config),
                                       .directory = config.directory});
            const auto started = createWindow(manager, std::move(launch), std::move(config));
            if (!started) return false;
            auto& state = *reinterpret_cast<Window*>(GetWindowLongPtrW(started, GWLP_USERDATA));
            auto* terminal = state.terminal();
            const auto* profile = terminal->profile();
            const bool first = terminal->inheritedDirectory(true).resolve() == directory &&
                (expectedProfile ? profile && profile->name == expectedProfile : !profile && terminal->shell() == Shell::Cmd);
            state.newTab();
            profile = state.terminal()->profile();
            const bool next = profile && profile->name == L"Build Tools";
            SendMessageW(started, WM_CLOSE, 0, 0);
            const auto deadline = GetTickCount64() + 3000;
            while (IsWindow(started) && GetTickCount64() < deadline) {
                Window::maintainWindows(manager);
                Sleep(10);
            }
            return first && next && !IsWindow(started);
        };
        const auto explicitDirectory = std::filesystem::current_path().wstring();
        if (!require(startup({.directory = explicitDirectory, .shell = Shell::Cmd}, nullptr, explicitDirectory) &&
                     startup({.directory = explicitDirectory, .profile = L"build tools"}, L"Build Tools", explicitDirectory) &&
                     startup({.profile = L"Build Tools"}, L"Build Tools", environment(L"SystemRoot")),
                     "Startup options select the first tab and preserve configured defaults for later tabs")) return false;
        if (!require(testWindowGeometry(), "Pure layout keeps overflow controls and splits aligned across DPI")) return false;
        if (!require(testKittyCompositing(window.graphics_), "Kitty bitmaps respect background layers and split clipping"))
            return false;
        if (!require(testTextAtlas(window.graphics_), "Atlas batches cold glyphs, reuses warm glyphs and preserves complex fallback"))
            return false;
        if (!require(testAtlasEviction(window.graphics_, window.points_), "Recycled atlas tiles match fresh rasterization"))
            return false;
        if (!require(testWideCursor(window.graphics_, window.points_),
                     "Wide cursor shapes align on both cells and respect focus and visibility at 96, 120 and 144 DPI"))
            return false;
        if (!require(testRetainedRendering(window.graphics_), "Retained rows match direct rendering after edits and invalidation"))
            return false;
        if (!require(testScrollRendering(window.graphics_), "Scroll reuse and redraw match direct pixels"))
            return false;
        if (!require(GraphicsTestAccess::labelCache(window.graphics_),
                     "UI layouts distinguish width and alignment, retain hot labels and reset with fonts")) return false;
        if (!require(GraphicsTestAccess::lru(window.graphics_), "The layout cache retains hot glyphs and evicts cold glyphs"))
            return false;
        if (!require(testShellMenuAppearance(hwnd), "Shell menu paints themed rows and exposes the default item label"))
            return false;
        if (const auto path = environment(L"STILL_TEST_PALETTE_SCREENSHOT"); !path.empty()) {
            const auto capturePalette = [&](bool contrast, bool tabs) {
                PopupMenu picker(window.dpi_, ChromePalette(window.config_, contrast), PickerChosen,
                                 static_cast<LPARAM>(ShortcutAction::Palette));
                picker.history = true;
                picker.prompt = L"Command palette   ›   ";
                picker.query = tabs ? L"tab.select" : L"move tab";
                window.menus().populateCommands(picker);
                picker.filterHistory();
                if (!require(picker.create(hwnd, {40, 40}, L"Command palette"), "Create the filtered command palette"))
                    return false;
                ShowWindow(picker.window, SW_SHOWNOACTIVATE);
                SendMessageW(picker.list, LB_SETCURSEL, picker.firstEnabled(), 0);
                RedrawWindow(picker.window, nullptr, nullptr, RDW_UPDATENOW | RDW_INVALIDATE | RDW_ALLCHILDREN);
                auto screenshot = std::filesystem::path(path);
                if (tabs) {
                    if (picker.items.size() != 10 || !picker.items[1].checked || picker.items[2].enabled) return false;
                    screenshot.replace_filename(L"tabs.bmp");
                }
                if (contrast) screenshot.replace_filename(screenshot.stem().wstring() + L"-high-contrast.bmp");
                return captureDialog(picker.window, screenshot);
            };
            for (bool contrast : {false, true}) {
                if (!require(capturePalette(contrast, false) && capturePalette(contrast, true),
                             "Capture move, checked and unavailable tab commands")) return false;
            }
        }
        {
            PopupMenu picker(96, window.config_, PickerChosen);
            picker.options = {{L"Split Right", 1, false, L"Unavailable"}, {L"Split Down", 2}, {L"Paste", 3}};
            picker.query = L"sPl";
            picker.filterHistory();
            if (!require(picker.items.size() == 3 && picker.firstEnabled() == 2 &&
                         picker.items[2].command == 2, "Command filtering retains actions and skips disabled rows"))
                return false;
        }
        window.cycleFocus(false);
        if (!require(window.headerFocus_ == Window::HeaderFocus::Tabs, "Keyboard focus enters the tab strip")) return false;
        window.headerKey(VK_TAB, 0);
        if (!require(window.headerFocus_ == Window::HeaderFocus::NewTab, "Tab reaches the new tab button")) return false;
        const auto testKeyboardFocus = [&] {
            const auto saved = window.palette_;
            RECT client{};
            GetClientRect(hwnd, &client);
            bool rendered = true;
            for (const bool contrast : {false, true}) {
                window.palette_ = ChromePalette(window.config_, contrast);
                if (!window.graphics_.begin(client.right, client.bottom, window.config_.background)) {
                    rendered = false;
                    break;
                }
                window.paintHeader(client.right);
                const auto pixels = GraphicsTestAccess::readFrame(window.graphics_);
                rendered &= pixels.size() == static_cast<size_t>(client.right) * client.bottom;
            }
            window.palette_ = saved;
            return rendered;
        };
        if (!require(testKeyboardFocus(), "Tab focus renders in normal and high contrast palettes")) return false;
        window.headerKey(VK_ESCAPE, 0);
        if (!require(window.headerFocus_ == Window::HeaderFocus::None, "Escape returns to terminal input")) return false;
        const auto compactHeader = [&] {
            const auto& tab = window.chrome_.tabs[0];
            const auto clientHit = [&](RECT area) {
                POINT center{(area.left + area.right) / 2, (area.top + area.bottom) / 2};
                ClientToScreen(hwnd, &center);
                return SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(center.x, center.y)) == HTCLIENT;
            };
            const auto hit = [&](int x, int y) {
                POINT point{x, y};
                ClientToScreen(hwnd, &point);
                return SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y));
            };
            const auto& caption = window.chrome_.caption;
            if (hit(caption[1].left + window.scale(12), window.header() / 2) != HTMAXBUTTON ||
                hit(caption[0].left - window.scale(8), window.header() / 2) != HTCAPTION ||
                hit(caption[0].left - window.scale(8), window.header()) != HTCLIENT ||
                (!IsZoomed(hwnd) && hit(0, 0) != HTTOPLEFT)) return false;
            const auto& tabLabel = window.workspace_.tabs()[0].displayTitle;
            return !IsRectEmpty(&tab.hit) && IsRectEmpty(&tab.close) && tab.hit.right < window.chrome_.plus.left &&
                   tab.hit.right - tab.hit.left - window.scale(37) >= std::min(window.scale(200), window.graphics_.labelWidth(tabLabel)) &&
                   window.chrome_.plus.right == window.chrome_.shellMenu.left && window.chrome_.shellMenu.right < window.chrome_.caption[0].left &&
                   clientHit(tab.hit) && clientHit(window.chrome_.plus) && clientHit(window.chrome_.shellMenu);
        };
        if (!require(compactHeader(), "A single tab and both new-tab controls share the left side of the header"))
            return false;
        const auto testChromeDpiChange = [&] {
            RECT original{}, client{};
            if (!GetWindowRect(hwnd, &original) || !GetClientRect(hwnd, &client)) return false;
            const auto initial = window.dpi_;
            bool aligned = true;
            for (UINT dpi : {96u, 120u, 144u, 168u, 192u, initial}) {
                RECT suggested = original;
                if (dpi != initial) OffsetRect(&suggested, 12, 8);
                SendMessageW(hwnd, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&suggested));
                const auto& maximize = window.chrome_.caption[1];
                POINT center{(maximize.left + maximize.right) / 2, maximize.bottom / 2};
                ClientToScreen(hwnd, &center);
                aligned &= window.graphics_.fontDpi() == dpi && window.header() == pixels(40, dpi) &&
                    window.focus()->area.top == window.header() && maximize.bottom == window.header() &&
                    SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(center.x, center.y)) == HTMAXBUTTON;
                if (!window.graphics_.begin(client.right, client.bottom, window.config_.background)) return false;
                window.compositeHeader(client.right);
                const auto frame = GraphicsTestAccess::readFrame(window.graphics_);
                if (frame.size() != static_cast<size_t>(client.right) * client.bottom) return false;
                const auto boundary = static_cast<size_t>(window.header()) * client.right;
                aligned &= (frame[boundary + 2] >> 24) == 255 &&
                    (frame[boundary - client.right + 2] >> 24) == (window.graphics_.composed() ? 0u : 255u);
            }
            return aligned;
        };
        if (!require(testChromeDpiChange(), "DPI changes align the title bar, Snap target and opaque pane")) return false;
        if (!require(testPasteReview(hwnd), "The frameless paste review supports editing, scrolling, and cancellation")) return false;
        const auto testUpdateNotice = [&](bool hasAction) {
            bool accepted = false;
            const bool shown = testNotice(hwnd, L"Still Terminal Updates", L"Update status details", hasAction, [&] {
                accepted = showNotice(hwnd, L"Still Terminal Updates", L"Update status details",
                                      hasAction ? L"&View release" : nullptr);
            });
            return shown && accepted == !hasAction;
        };
        if (!require(testUpdateNotice(false) && testUpdateNotice(true),
                     "Update and release notices use themed controls, default focus, and keyboard dismissal")) return false;
        INT_PTR choice = 0;
        const bool conflict = testNotice(hwnd, L"Settings changed on disk", L"On disk: 12\r\nYour edit: 15", true, [&] {
            choice = reviewSettingsConflict(hwnd, L"On disk: 12\r\nYour edit: 15");
        });
        if (!require(conflict && choice == IDCANCEL, "Escape cancels the three-way settings conflict dialog")) return false;
        window.openShellMenu();
        const auto* launchMenu = window.menu_.popup.get();
        if (!launchMenu || !launchMenu->list || launchMenu->items.empty() ||
            launchMenu->items.back().label != L"About Still Terminal…" || !launchMenu->items.back().enabled)
            return require(false, "The launch menu offers About Still Terminal");
        const auto list = launchMenu->list;
        SendMessageW(list, WM_KEYDOWN, VK_END, 0);
        SendMessageW(list, WM_KEYDOWN, VK_RETURN, 0);
        MSG about{};
        if (!require(PeekMessageW(&about, hwnd, ShellChosen, ShellChosen, PM_REMOVE) && about.wParam == ShowAbout,
                     "The About entry can be opened with the keyboard")) return false;
        if (!require(testNotice(hwnd, L"About Still Terminal", L"Version " STILL_VERSION, false, [&] {
            DispatchMessageW(&about);
        }), "About displays the complete build version with the default button focused")) return false;
        if (!require(testClipboardReview(hwnd, L"Allow clipboard read?",
                         [&](const auto& text) { return window.clipboard().reviewClipboard(text, true); }),
                     "Clipboard read consent displays the entire multiline payload and denies the transfer")) return false;
        if (!require(testPasteEditor(hwnd, window.config_), "Multiline paste retains editor focus and returns edited text"))
            return false;
        if (!require(testClipboardReview(hwnd, L"Allow clipboard write?",
                         [&](const auto& text) { return window.clipboard().reviewClipboard(text, false); },
                         environment(L"STILL_TEST_CLIPBOARD_WRITE_SCREENSHOT")),
                     "Clipboard write consent displays the entire multiline payload and denies the transfer")) return false;
        if (!require(testFileWriteSlots(hwnd), "Save kinds share slots and losing the owner denies replacement"))
            return false;
        if (!require(testDownloadCommit(), "Download commit preserves the old file on denial and replacement failure")) return false;
        const auto dpi = window.graphics_.fontDpi();
        const auto width = window.graphics_.cellWidth(), height = window.graphics_.cellHeight();
        if (!require(!window.graphics_.setFont(0, dpi * 2) && window.graphics_.fontDpi() == dpi &&
                     window.graphics_.cellWidth() == width && window.graphics_.cellHeight() == height,
                     "A failed font update retained DPI and metrics")) return false;
        if (!require(window.graphics_.setFont(window.points_ + 4, dpi) && window.graphics_.cellHeight() > height,
                     "A successful font update committed the new grid")) return false;
        window.zoomFont(-100);
        const bool zoomMin = window.points_ == MinFontPoints;
        window.zoomFont(100);
        const bool zoomMax = window.points_ == MaxFontPoints;
        window.zoomFont(0);
        if (!require(zoomMin && zoomMax && window.points_ == window.config_.points,
                     "Zoom clamps to the configured font-size range and resets to the configured size")) return false;

        constexpr auto shortcut = GHOSTTY_MODS_ALT;
        constexpr auto shifted = GHOSTTY_MODS_ALT | GHOSTTY_MODS_SHIFT;
        constexpr auto windowsShortcut = GHOSTTY_MODS_CTRL | GHOSTTY_MODS_SHIFT;
        window.config_.shortcutStyle = still::builtinKeymap(L"mac");
        if (!require(shortcutFor(still::builtinKeymap(L"mac"), VK_OEM_COMMA, shortcut) == ShortcutAction::OpenConfig &&
                     shortcutFor(still::builtinKeymap(L"windows"), VK_OEM_COMMA, GHOSTTY_MODS_CTRL) == ShortcutAction::OpenConfig &&
                     !shortcutFor(still::builtinKeymap(L"mac"), VK_OEM_COMMA, shortcut | GHOSTTY_MODS_ALT_SIDE) &&
                     !shortcutFor(still::builtinKeymap(L"mac"), VK_OEM_COMMA, GHOSTTY_MODS_CTRL) &&
                     !shortcutFor(still::builtinKeymap(L"windows"), VK_OEM_COMMA, shortcut),
                     "The configuration shortcut follows the selected profile")) return false;

        const auto configFolder = std::filesystem::current_path() / (L"配置 " + std::to_wstring(GetCurrentProcessId()));
        const auto settings = (configFolder / L"config.toml").wstring();
        const auto configValue = [&](const wchar_t* key) {
            std::wstring error;
            const auto doc = readConfigDocument(settings, error);
            return doc ? doc->value(L"terminal", key).value_or(L"") : L"";
        };
        const Config defaultConfig;
        const bool seeded = ensureConfigFile(settings) && configValue(L"font") == defaultConfig.font &&
                            configValue(L"shell") == L"powershell" &&
                            configValue(L"font-size") == std::to_wstring(static_cast<int>(defaultConfig.points)) &&
                            configValue(L"font-ligatures") == L"on" &&
                            configValue(L"padding") == std::to_wstring(defaultConfig.padding) &&
                            configValue(L"scrollback-mib") == std::to_wstring(defaultConfig.scrollback / (1024 * 1024)) &&
                            configValue(L"shortcut-style") == L"mac";
        const bool wroteUnicode = seeded && (std::ofstream(std::filesystem::path(settings), std::ios::binary) << "version=2\n[font]\nfont='测试字体'\n");
        const bool preserved = wroteUnicode && ensureConfigFile(settings) && configValue(L"font") == L"测试字体";
        DeleteFileW(settings.c_str());
        RemoveDirectoryW(configFolder.c_str());
        if (!require(seeded && preserved, "Opening configuration seeds the example and keeps existing Unicode settings"))
            return false;

        const auto longBase = configFolder / std::wstring(140, L'a') / std::wstring(140, L'b');
        const auto previousLocal = environment(L"LOCALAPPDATA");
        if (!require(SetEnvironmentVariableW(L"LOCALAPPDATA", longBase.c_str()), "Set isolated config root")) return false;
        const auto longConfig = L"\\\\?\\" + configPath();
        const bool longCreated = ensureConfigFile(configPath());
        const auto writeConfig = [&](std::string_view bytes) {
            return static_cast<bool>(std::ofstream(std::filesystem::path(longConfig), std::ios::binary) << bytes);
        };
        std::wstring startupError;
        const bool invalidWritten = longCreated && writeConfig("version=2\n[font]\nfont-size='17junk'\n");
        const auto defaults = readStartupConfig(startupError);
        const bool validWritten = invalidWritten && !startupError.empty() && writeConfig(
            "version=2\n[terminal]\nshell='cmd'\nkitty-image-previews=false\ndefault-profile='编码助手'\n"
            "[font]\nfont-size=19\nfont-ligatures=false\n[keybindings]\nshortcut-style='tui'\n"
            "'terminal.search'='Ctrl+Shift+F'\n[profiles.'编码助手']\nexecutable='codex.exe'\n"
            "arguments='--no-alt-screen'\n[profiles.'编码助手'.environment]\nSTILL_PROBE='some value'\n");
        const auto configured = readStartupConfig(startupError);
        const bool wroteLegacy = saveDefaultShell(Shell::Bash);
        const auto legacy = readStartupConfig(startupError);
        const bool wrotePowerShell7 = saveDefaultShell(Shell::PowerShell7);
        const auto powerShell7 = readStartupConfig(startupError);
        SetEnvironmentVariableW(L"LOCALAPPDATA", previousLocal.empty() ? nullptr : previousLocal.c_str());
        DeleteFileW(longConfig.c_str());
        DeleteFileW((longConfig + L".bak").c_str());
        RemoveDirectoryW((L"\\\\?\\" + (longBase / L"Still").wstring()).c_str());
        RemoveDirectoryW((L"\\\\?\\" + longBase.wstring()).c_str());
        RemoveDirectoryW(longBase.parent_path().c_str());
        RemoveDirectoryW(configFolder.c_str());
        if (!require(validWritten && defaults.points == Config{}.points && defaults.padding == Config{}.padding &&
                     defaults.scrollback == Config{}.scrollback && configured.points == 19.f &&
                     defaults.shell == Shell::PowerShell && configured.shell == Shell::Cmd && wroteLegacy &&
                     legacy.shell == Shell::Bash && wrotePowerShell7 && powerShell7.shell == Shell::PowerShell7 &&
                     powerShell7.defaultProfile.empty() && powerShell7.points == configured.points &&
                     powerShell7.profiles.size() == configured.profiles.size(),
                     "Config defaults to PowerShell and preserves explicit shell settings")) return false;
        if (!require(configured.shortcutStyle == still::builtinKeymap(L"tui") && configured.shortcuts.size() == 1 &&
                     defaults.kittyImagePreviews && !configured.kittyImagePreviews &&
                     configured.defaultProfile == L"编码助手" && configured.profiles.size() == 1 &&
                     configured.profiles[0].arguments == L"--no-alt-screen" &&
                     configured.profiles[0].environment == Settings{{L"STILL_PROBE", L"some value"}},
                     "TOML supports Unicode launch profiles and shortcut overrides")) return false;
        if (!require(defaults.fontLigatures && !configured.fontLigatures,
                     "Programming ligatures are enabled by default and respect an explicit opt-out")) return false;
        {
            auto saved = std::exchange(window.config_, legacy);
            window.config_.defaultProfile.clear();
            PopupMenu missing(96, window.config_, ShellChosen), installed(96, window.config_, ShellChosen);
            window.menus().populateShellMenu(missing, false, false);
            window.menus().populateShellMenu(installed, true, true);
            window.config_.shell = Shell::PowerShell7;
            PopupMenu aliasOnly(96, window.config_, ShellChosen), binary(96, window.config_, ShellChosen);
            window.menus().populateShellMenu(aliasOnly, true, false, false, false, true);
            window.menus().populateShellMenu(binary, true, true);
            if (!require(aliasOnly.items[3].command == 3 && aliasOnly.defaultIndex == 3 && binary.defaultIndex == 3,
                         "A configured PowerShell 7 default can use the installed app execution alias")) return false;
            if (shellPath(window.config_.shell, window.config_).empty() && !powerShell7Alias().empty() &&
                !require(window.newTerminal(config.directory, window.config_.shell, nullptr)->shell() == Shell::PowerShell7,
                         "A Store-only PowerShell 7 installation is used for the configured default session")) return false;
            window.config_.shell = Shell::Bash;
            PopupMenu codex(96, window.config_, ShellChosen), claude(96, window.config_, ShellChosen);
            window.menus().populateShellMenu(codex, true, true, true, false);
            window.menus().populateShellMenu(claude, true, true, false, true);
            window.config_.defaultProfile = ClaudeProfileName;
            PopupMenu both(96, window.config_, ShellChosen);
            window.menus().populateShellMenu(both, true, true, true, true);
            window.config_.profiles.push_back({.name = L"Codex", .executable = L"codex.exe"});
            window.config_.defaultProfile = CodexProfileName;
            PopupMenu customized(96, window.config_, ShellChosen);
            window.menus().populateShellMenu(customized, true, true, true, true);
            window.config_ = std::move(saved);
            if (!require(missing.items.size() == 3 && missing.items[0].command == 1 &&
                         missing.items[1].command == 2 && missing.defaultIndex == 1 &&
                         missing.items[2].command == 4 &&
                         installed.items.size() == 5 && installed.items[0].label == L"Git Bash" &&
                         installed.items[0].command == 0 && installed.items[3].label == L"PowerShell 7" &&
                         installed.items[3].command == 3 && installed.items[4].command == 4 && installed.defaultIndex == 0,
                         "The menu lists optional shells when detected and keeps profile commands stable")) return false;
            if (!require(codex.items.size() == 6 && codex.items[4].command == LaunchCodex &&
                         claude.items.size() == 6 && claude.items[4].command == LaunchClaude &&
                         both.items.size() == 7 && both.items[4].label == CodexProfileName &&
                         both.items[5].label == ClaudeProfileName && both.defaultIndex == 5 &&
                         customized.items.size() == 7 && customized.items[4].command == LaunchClaude &&
                         customized.items[6].label == L"Codex" && customized.defaultIndex == 6,
                         "The menu lists each detected CLI and lets an existing Codex profile override discovery")) return false;
        }

        const auto originalSession = window.terminal()->id();
        TerminalTestAccess::output(*window.terminal(), "\x1b]2;short\x07");
        SendMessageW(hwnd, SessionUpdate, originalSession, 0);
        const auto shortTabEnd = window.chrome_.tabs.front().hit.right;
        const auto paneBeforeTitle = window.focus()->area;
        TerminalTestAccess::output(*window.terminal(), "\x1b]2;A substantially longer single tab title for layout\x07");
        SendMessageW(hwnd, SessionUpdate, originalSession, 0);
        if (!require(window.chrome_.tabs.front().hit.right > shortTabEnd &&
                     EqualRect(&paneBeforeTitle, &window.focus()->area),
                     "A single tab responds to its title without changing the pane bounds")) return false;
        auto clipboardFixture = std::make_shared<ClipboardReadRequest>();
        window.clipboard_.start(ClipboardState::PendingClipboardRead{
            clipboardFixture, ClipboardPolicy::Ask, originalSession, GetTickCount64() + 1000, true});
        TerminalTestAccess::failNextTerminalFinalNotification();
        window.newTab((configFolder / L"missing").wstring());
        if (!require(!window.clipboard_.pending() && !window.clipboardTimerFallback(),
                     "Switching tabs cancels a pending Ask clipboard read and its timer fallback")) return false;
        window.clipboard_.start(ClipboardState::PendingClipboardRead{
            clipboardFixture, ClipboardPolicy::Allow, originalSession, GetTickCount64() + 1000, true});
        window.clipboard().completePaste();
        if (!require(window.clipboard_.pending() && window.clipboardTimerFallback(),
                     "An Allow read can wait in the background until it completes")) return false;
        clipboardFixture->completedAt = GetTickCount64();
        window.clipboard().completePaste();
        if (!require(!window.clipboard_.pending() && !window.clipboardTimerFallback(),
                     "A background read completion takes and clears its entire request")) return false;
        if (!require(WaitForSingleObject(Terminal::updateFallbackEvent(), 3000) == WAIT_OBJECT_0 &&
                     window.terminal()->finished() && window.terminal()->needsUpdateDispatch(),
                     "A failed final session notification wakes the UI independently of queued messages")) return false;
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        KillTimer(hwnd, FrameTimer);
        window.scheduler_.reset();
        ValidateRect(hwnd, nullptr);
        Window::dispatchPendingSessionUpdates();
        RECT pendingPaint{}, client{};
        if (!require(!window.scheduler_.pending() && GetUpdateRect(hwnd, &pendingPaint, FALSE) && GetClientRect(hwnd, &client) &&
                     EqualRect(&pendingPaint, &client) && !window.terminal()->needsUpdateDispatch() &&
                     window.terminal()->recovery() == RecoveryAction::ChooseFolder && !window.terminal()->status().empty(),
                     "Fallback dispatch consumes the final update and invalidates the entire recovery frame")) return false;
        ValidateRect(hwnd, nullptr);
        Window::dispatchPendingSessionUpdates();
        if (!require(!GetUpdateRect(hwnd, nullptr, FALSE),
                     "Fallback dispatch acknowledges each pending session once")) return false;
        const auto failedSession = window.terminal()->id();
        window.scheduler_.simulatePending();
        SendMessageW(hwnd, SessionUpdate, failedSession, 0);
        if (!require(TerminalTestAccess::outputNotificationDeferred(*window.terminal()),
                     "A pending frame covers further output from the updated pane")) return false;
        SendMessageW(hwnd, WM_TIMER, FrameTimer, 0);
        if (!require(!window.scheduler_.pending() && !TerminalTestAccess::outputNotificationDeferred(*window.terminal()) &&
                     GetUpdateRect(hwnd, nullptr, FALSE),
                     "The frame timer requests a paint and re-enables output notifications")) return false;
        ValidateRect(hwnd, nullptr);
        SendMessageW(hwnd, WM_TIMER, FrameTimer, 0);
        if (!require(!GetUpdateRect(hwnd, nullptr, FALSE),
                     "A late fallback timer does not repaint an already dispatched frame")) return false;
        auto& [frameWake, animationWake, frameOwner, animationOwner] = manager.timers;
        frameWake.reset(CreateWaitableTimerW(nullptr, FALSE, nullptr));
        window.scheduler_.simulatePending();
        manager.timers.scheduleFrameWake(hwnd);
        if (!require(frameOwner == hwnd && WaitForSingleObject(frameWake.get(), 1000) == WAIT_OBJECT_0,
                     "The frame wake signals for the scheduled window")) return false;
        manager.timers.dispatchFrameWake();
        if (!require(!frameOwner && !window.scheduler_.pending() && GetUpdateRect(hwnd, nullptr, FALSE),
                     "The frame wake consumes the pending frame exactly once")) return false;
        ValidateRect(hwnd, nullptr);
        window.scheduler_.simulatePending();
        manager.timers.scheduleFrameWake(hwnd);
        SendMessageW(hwnd, WM_TIMER, FrameTimer, 0);
        if (!require(!frameOwner && !window.scheduler_.pending(), "Fallback dispatch cancels the precise wake")) return false;
        ValidateRect(hwnd, nullptr);
        const auto testOutputWake = [&] {
            using Clock = std::chrono::steady_clock;
            auto& session = *window.terminal();
            window.scheduler_.simulatePending();
            session.deferOutputNotification(true);
            // Use a synthetic timestamp so scheduler jitter cannot turn a busy check into a quiet one.
            window.scheduler_.simulatePending(Clock::now() + std::chrono::seconds(5));
            TerminalTestAccess::setOutputTime(session, window.scheduler_.deadline());
            SendMessageW(hwnd, FrameProbe, 0, 0);
            if (!require(frameOwner == hwnd && window.scheduler_.pending() &&
                         TerminalTestAccess::outputNotificationDeferred(session) && !GetUpdateRect(hwnd, nullptr, FALSE),
                         "Recent output reschedules the quiet check without releasing the batch")) return false;
            window.scheduler_.simulatePending(Clock::now());
            manager.timers.dispatchFrameWake();
            if (!require(!window.scheduler_.pending() && !TerminalTestAccess::outputNotificationDeferred(session) &&
                         GetUpdateRect(hwnd, nullptr, FALSE), "Continuous output cannot postpone the frame deadline"))
                return false;
            ValidateRect(hwnd, nullptr);
            window.scheduler_.simulatePending();
            session.deferOutputNotification(true);
            window.scheduler_.simulatePending(Clock::now() + std::chrono::seconds(5));
            TerminalTestAccess::setOutputTime(session, Clock::now() - std::chrono::seconds(1));
            SendMessageW(hwnd, FrameProbe, 0, 0);
            if (!require(!window.scheduler_.pending() && !TerminalTestAccess::outputNotificationDeferred(session) &&
                         GetUpdateRect(hwnd, nullptr, FALSE), "Quiet output is painted before the frame deadline"))
                return false;
            window.scheduler_.simulatePending();
            session.deferOutputNotification(true);
            manager.timers.scheduleFrameWake(hwnd);
            UpdateWindow(hwnd);
            return require(!frameOwner && !window.scheduler_.pending() && !TerminalTestAccess::outputNotificationDeferred(session),
                           "An intervening paint consumes the pending batch and restores notifications");
        };
        if (!testOutputWake()) return false;
        animationWake.reset(CreateWaitableTimerW(nullptr, FALSE, nullptr));
        const bool wasActive = std::exchange(window.activated_, true);
        window.scheduleFrameDeadline(std::chrono::milliseconds(4));
        ValidateRect(hwnd, nullptr);
        if (!require(animationOwner == hwnd && WaitForSingleObject(animationWake.get(), 1000) == WAIT_OBJECT_0,
                     "Animation deadlines have their own precise wake")) return false;
        manager.timers.dispatchAnimationWake();
        if (!require(!animationOwner && GetUpdateRect(hwnd, nullptr, FALSE),
                     "An animation wake requests a fresh frame")) return false;
        window.scheduleFrameDeadline(std::chrono::seconds(1));
        window.scheduleFrameDeadline({});
        if (!require(!animationOwner, "Stopping animation releases its wake")) return false;
        window.activated_ = wasActive;
        animationWake.close();
        frameWake.close();
        ValidateRect(hwnd, nullptr);
        window.blink_ = true;
        window.updateAfterKeyboardInput(*window.terminal(), PasteResult::Queued);
        if (!require(!GetUpdateRect(hwnd, nullptr, FALSE),
                     "A key with no visible local change waits for terminal output to repaint")) return false;
        window.blink_ = false;
        window.updateAfterKeyboardInput(*window.terminal(), PasteResult::Queued);
        if (!require(window.blink_ && GetUpdateRect(hwnd, nullptr, FALSE),
                     "Keyboard input still restores and redraws a blinking cursor")) return false;
        auto* recoveryPane = window.focus();
        const auto originalArea = recoveryPane->area;
        const auto savedDpi = window.dpi_;
        const auto savedPadding = window.config_.padding;
        bool recoveryEdges = true;
        for (UINT testDpi : {96u, 144u}) {
            window.dpi_ = testDpi;
            recoveryPane->area = {4, 30, 134, 130};
            window.config_.padding = 0;
            const auto button = window.recoveryButtonRect(*recoveryPane);
            window.config_.padding = 40;
            const auto padded = window.recoveryButtonRect(*recoveryPane);
            recoveryEdges &= !IsRectEmpty(&button) && EqualRect(&button, &padded) &&
                button.right <= recoveryPane->area.right && button.bottom <= recoveryPane->area.bottom &&
                PtInRect(&button, {button.left, button.top}) && !PtInRect(&button, {button.right, button.top});
            recoveryPane->area.right = recoveryPane->area.left + 1;
            const auto clipped = window.recoveryButtonRect(*recoveryPane);
            recoveryEdges &= IsRectEmpty(&clipped) != FALSE;
        }
        window.dpi_ = savedDpi;
        window.config_.padding = savedPadding;
        recoveryPane->area = originalArea;
        AccessibilitySnapshot recoverySnapshot;
        window.readAccessibility(recoverySnapshot);
        auto expectedButton = window.recoveryButtonRect(*recoveryPane);
        POINT origin{};
        ClientToScreen(hwnd, &origin);
        OffsetRect(&expectedButton, origin.x, origin.y);
        const bool accessibleEdges = std::any_of(recoverySnapshot.items.begin(), recoverySnapshot.items.end(),
            [&](const auto& item) {
                return item.kind == AccessibleItem::Recovery && item.id == recoveryPane->terminal->id() &&
                       EqualRect(&item.screen, &expectedButton);
            });
        window.closeTab(window.workspace_.active());
        ValidateRect(hwnd, nullptr);
        SendMessageW(hwnd, SessionUpdate, failedSession, 0);
        const bool staleUpdateIgnored = !GetUpdateRect(hwnd, nullptr, FALSE);
        ShowWindow(hwnd, SW_HIDE);
        if (!require(recoveryEdges && accessibleEdges,
                     "Recovery bounds match UIA, DPI scaling, padding and clipped hit edges") ||
            !require(window.terminal()->id() == originalSession && staleUpdateIgnored,
                     "An update from a closed session leaves the surviving pane unchanged")) return false;

        const auto testSnapshotWindow = [&] {
            if (!Terminal::snapshotsAvailable()) return true;
            const auto path = (std::filesystem::current_path() /
                (L"snapshot-window-" + std::to_wstring(GetCurrentProcessId()) + L".stillsnapshot")).wstring();
            struct RemoveFixture {
                const std::wstring& path;
                ~RemoveFixture() { DeleteFileW(path.c_str()); }
            } cleanup{path};
            auto source = window.newTerminal(config.directory, Shell::Cmd, nullptr);
            TerminalTestAccess::output(*source, "a中bXYZ\r\nc語dUVW\r\nthird row for the former recovery button");
            const auto peerPath = path + L".peer.stillsnapshot";
            const RemoveFixture peerCleanup{peerPath};
            const auto peerWindow = createWindow(manager, options, config);
            if (!peerWindow) return false;
            auto& peer = *reinterpret_cast<Window*>(GetWindowLongPtrW(peerWindow, GWLP_USERDATA));
            peer.config_.confirmCloseSurface = ConfirmCloseSurface::Never;
            auto peerSource = peer.newTerminal(config.directory, Shell::Cmd, nullptr);
            TerminalTestAccess::output(*peerSource, "Snapshot in a second window");
            const bool savedBoth = SUCCEEDED(window.startSnapshotWrite(path, source)) &&
                SUCCEEDED(peer.startSnapshotWrite(peerPath, peerSource)) &&
                window.files_.writeForTest().wait_for(std::chrono::seconds(5)) == std::future_status::ready &&
                peer.files_.writeForTest().wait_for(std::chrono::seconds(5)) == std::future_status::ready &&
                SUCCEEDED(window.finishWrite()) && SUCCEEDED(peer.finishWrite());
            SendMessageW(peerWindow, WM_CLOSE, 0, 0);
            const auto peerDeadline = GetTickCount64() + 3000;
            while (IsWindow(peerWindow) && GetTickCount64() < peerDeadline) {
                Window::maintainWindows(manager);
                Sleep(10);
            }
            if (!require(savedBoth && !IsWindow(peerWindow), "Two windows save snapshots independently")) return false;
            for (bool replace : {false, true}) {
                if (FAILED(window.startSnapshotWrite(path, source))) return false;
                const auto deadline = GetTickCount64() + 5000;
                while (!window.files_.needsApproval() && GetTickCount64() < deadline) Sleep(1);
                if (!require(window.files_.needsApproval(), "Existing snapshots require overwrite approval")) return false;
                if (replace) window.files_.approve(true);
                else if (!testNotice(hwnd, L"Save terminal snapshot", L"Replace the existing file?\r\n\r\n" + path,
                                     true, [&] { window.advanceSave(); })) return false;
                if (window.files_.writeForTest().wait_for(std::chrono::seconds(5)) != std::future_status::ready ||
                    window.finishWrite() != (replace ? S_OK : HRESULT_FROM_WIN32(ERROR_CANCELLED))) return false;
            }
            if (FAILED(window.startSnapshotRead(path)) ||
                window.startSnapshotRead(path) != HRESULT_FROM_WIN32(ERROR_BUSY) ||
                window.files_.readForTest().wait_for(std::chrono::seconds(5)) != std::future_status::ready) return false;
            window.advanceFileTasks();
            auto* snapshot = window.terminal();
            if (!snapshot || !snapshot->readOnly()) return false;
            while (snapshot->snapshotLoading()) window.advanceFileTasks();
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            const auto id = snapshot->id();
            const auto area = window.focus()->area;
            const auto emptyRecovery = window.recoveryButtonRect(*window.focus());
            const POINT previousButton{area.left + window.scale(21), area.top + window.scale(48)};
            SendMessageW(hwnd, AccessibilityInvoke, AccessibleItem::Recovery, id);
            window.recover();
            window.retry();
            window.click(previousButton, GHOSTTY_MOUSE_BUTTON_LEFT, false);
            const POINT drag{previousButton.x + window.scale(54), previousButton.y};
            window.move(drag);
            window.release(drag, GHOSTTY_MOUSE_BUTTON_LEFT);
            if (window.terminal() != snapshot || !snapshot->readOnly() || !snapshot->hasSelection() ||
                !IsRectEmpty(&emptyRecovery)) return false;

            const auto width = window.graphics_.cellWidth(), height = window.graphics_.cellHeight();
            const auto readSelection = [&](bool rectangle) {
                snapshot->select(width + 1, 1, true);
                snapshot->select(4 * width - 1, height + 1, false, false, 0, false, rectangle);
                snapshot->endSelectionGesture();
                snapshot->frame();
                window.updateAccessibility();
                Microsoft::WRL::ComPtr<IRawElementProviderSimple> pane;
                Microsoft::WRL::ComPtr<IUnknown> pattern;
                Microsoft::WRL::ComPtr<ITextProvider> text;
                SupportedTextSelection supported{};
                SAFEARRAY* raw = nullptr;
                std::vector<std::wstring> spans;
                if (FAILED(accessiblePaneProvider(window.accessibility_, id, pane.GetAddressOf())) ||
                    FAILED(pane->GetPatternProvider(UIA_TextPatternId, pattern.GetAddressOf())) ||
                    FAILED(pattern.As(&text)) || FAILED(text->get_SupportedTextSelection(&supported)) ||
                    supported != SupportedTextSelection_Multiple || FAILED(text->GetSelection(&raw)) || !raw)
                    return spans;
                const std::unique_ptr<SAFEARRAY, decltype(&SafeArrayDestroy)> ranges(raw, SafeArrayDestroy);
                LONG last = 0;
                if (FAILED(SafeArrayGetUBound(raw, 1, &last))) return spans;
                for (LONG index = 0; index <= last; ++index) {
                    Microsoft::WRL::ComPtr<IUnknown> entry;
                    Microsoft::WRL::ComPtr<ITextRangeProvider> range;
                    BSTR value = nullptr;
                    if (FAILED(SafeArrayGetElement(raw, &index, entry.GetAddressOf())) ||
                        FAILED(entry.As(&range)) || FAILED(range->GetText(-1, &value))) return std::vector<std::wstring>{};
                    const std::unique_ptr<wchar_t, decltype(&SysFreeString)> textValue(value, SysFreeString);
                    spans.emplace_back(value, SysStringLen(value));
                }
                return spans;
            };
            const auto rectangle = readSelection(true);
            const auto linear = readSelection(false);
            const auto accessibility = window.accessibility_->snapshot.load();
            const bool hasRecovery = std::ranges::any_of(accessibility->items, [id](const auto& item) {
                return item.kind == AccessibleItem::Recovery && item.id == id;
            });
            ShowWindow(hwnd, SW_HIDE);
            window.closeTab(window.workspace_.active());
            return !hasRecovery && rectangle == std::vector<std::wstring>{L"中b", L"語d"} && linear.size() == 1 &&
                linear.front().starts_with(L"中bXYZ") && linear.front().ends_with(L"\r\nc語d") &&
                window.terminal()->id() == originalSession;
        };
        if (!require(testSnapshotWindow(), "Snapshot file jobs preserve read-only selection and expose accurate UIA ranges"))
            return false;

        constexpr LPARAM keypadUp = 0x48LL << 16;
        constexpr LPARAM extended = 1LL << 24;
        if (!require(physicalKey(VK_UP, keypadUp) == GHOSTTY_KEY_NUMPAD_UP &&
                     physicalKey(VK_UP, keypadUp | extended) == GHOSTTY_KEY_ARROW_UP &&
                     physicalKey(VK_RETURN, extended) == GHOSTTY_KEY_NUMPAD_ENTER &&
                     physicalKey(VK_NUMPAD8, keypadUp) == GHOSTTY_KEY_NUMPAD_8,
                     "Num Lock and extended scans preserve physical keypad identity")) return false;

        if (!require(!shortcutFor(still::builtinKeymap(L"mac"), 'C', GHOSTTY_MODS_CTRL) &&
                     !shortcutFor(still::builtinKeymap(L"mac"), 'T', windowsShortcut) &&
                     shortcutFor(still::builtinKeymap(L"mac"), 'C', shortcut) == ShortcutAction::Copy &&
                     shortcutFor(still::builtinKeymap(L"mac"), 'V', shortcut) == ShortcutAction::Paste &&
                     shortcutFor(still::builtinKeymap(L"mac"), 'F', shortcut) == ShortcutAction::Search,
                     "Mac-style commands leave Ctrl chords available to Bash")) return false;
        for (const auto& entry : commandRegistry) {
            if (!require(findCommand(entry.id) == &entry &&
                         (entry.context == CommandContext::Menu || findLegacyCommand(entry.legacyId) == &entry) &&
                         !findCommand(entry.legacyId) && !entry.label.empty() && !entry.category().empty() &&
                         entry.id.contains(L'.') && &commandDefinition(entry.action) == &entry,
                         "Command IDs and legacy mappings must be unique and round-trip")) return false;
        }
        std::wstring bindingError;
        readBindings({{L"copy", L"F7"}}, &bindingError);
        if (!require(bindingError.contains(L"terminal.copy"), "Legacy bindings require manual migration")) return false;
        bindingError.clear();
        readBindings({{L"tab.new", L"F7"}, {L"TAB.NEW", L"none"}}, &bindingError);
        if (!require(!bindingError.empty(), "Duplicate command overrides must fail")) return false;
        const auto bindings = readBindings({{L"terminal.search", L"Ctrl+Shift+S"}, {L"terminal.paste", L"none"},
                                            {L"window.zoomIn", L"invalid"}});
        if (!require(!shortcutFor(still::builtinKeymap(L"mac"), bindings, 'F', shortcut) &&
                     !shortcutFor(still::builtinKeymap(L"mac"), bindings, 'V', shortcut) &&
                     shortcutFor(still::builtinKeymap(L"mac"), bindings, 'S', windowsShortcut) == ShortcutAction::Search &&
                     shortcutFor(still::builtinKeymap(L"mac"), bindings, VK_OEM_PLUS, shortcut) == ShortcutAction::ZoomIn &&
                     !shortcutFor(still::builtinKeymap(L"tui"), 'D', shortcut) &&
                     !shortcutFor(still::builtinKeymap(L"tui"), VK_TAB, GHOSTTY_MODS_SHIFT) &&
                     !shortcutFor(still::builtinKeymap(L"tui"), VK_PRIOR, GHOSTTY_MODS_SHIFT),
                     "Overrides replace preset chords and the TUI preset preserves app navigation")) return false;
        constexpr auto promptShortcut = GHOSTTY_MODS_CTRL | GHOSTTY_MODS_ALT;
        const auto promptBindings = readBindings({{L"terminal.previousPrompt", L"none"}, {L"terminal.nextPrompt", L"Ctrl+Shift+P"}});
        if (!require(shortcutFor(still::builtinKeymap(L"mac"), VK_PRIOR, promptShortcut) == ShortcutAction::PreviousPrompt &&
                     shortcutFor(still::builtinKeymap(L"windows"), VK_NEXT, promptShortcut) == ShortcutAction::NextPrompt &&
                     shortcutFor(still::builtinKeymap(L"windows"), VK_DOWN, windowsShortcut) == ShortcutAction::ShellMenu &&
                     !shortcutFor(still::builtinKeymap(L"tui"), promptBindings, VK_PRIOR, promptShortcut) &&
                     shortcutFor(still::builtinKeymap(L"tui"), promptBindings, 'P', windowsShortcut) == ShortcutAction::NextPrompt,
                     "Prompt shortcuts can be overridden without shadowing the shell menu")) return false;

        BYTE originalKeys[256]{};
        if (!require(GetKeyboardState(originalKeys), "Read the keyboard state")) return false;
        BYTE keys[256]{};
        keys[VK_MENU] = keys[VK_RMENU] = 0x80;
        if (!require(SetKeyboardState(keys), "Simulate right Alt")) return false;
        MSG keyMessage{hwnd, WM_SYSKEYDOWN, 'T', 1};
        const bool rightAltPasses = !window.pretranslate(keyMessage) &&
                                    (window.input_.textKeyState().mods & GHOSTTY_MODS_ALT_SIDE);
        keys[VK_CONTROL] = keys[VK_LCONTROL] = 0x80;
        const bool altGrPasses = SetKeyboardState(keys) && !window.pretranslate(keyMessage) && window.input_.textKeyState().mods == 0;
        keys[VK_CONTROL] = keys[VK_LCONTROL] = keys[VK_RMENU] = 0;
        keys[VK_LMENU] = 0x80;
        const bool leftAltSet = SetKeyboardState(keys) != FALSE;
        keyMessage.wParam = VK_SPACE;
        const bool systemShortcutPasses = leftAltSet && !window.pretranslate(keyMessage);
        const auto original = window.terminal()->id();
        keyMessage.wParam = 'T';
        const bool leftAltHandled = leftAltSet && window.pretranslate(keyMessage);
        const auto tabsAfterPress = window.workspace_.tabs().size();
        keyMessage.lParam |= 1 << 30;
        const bool repeatHandled = window.pretranslate(keyMessage) && window.workspace_.tabs().size() == tabsAfterPress;
        const bool restored = SetKeyboardState(originalKeys) != FALSE;
        keyMessage.message = WM_SYSKEYUP;
        const bool releaseHandled = window.pretranslate(keyMessage);
        if (!require(rightAltPasses && altGrPasses && systemShortcutPasses && leftAltHandled &&
                     repeatHandled && restored && releaseHandled,
                     "Key routing preserves right Alt, AltGr, and Alt+Space, and runs one-shot shortcuts once")) return false;
        const auto second = window.terminal()->id();
        if (!require(window.workspace_.tabs().size() == 2 && second != original, "New tab is active")) return false;
        constexpr LPARAM f24Press = (0x76 << 16) | 1;
        const MSG f24{hwnd, WM_KEYDOWN, VK_F24, f24Press};
        const auto f24Slot = keySlot(f24.wParam, f24.lParam);
        if (!require(window.pretranslate(f24) && window.input_.pressedKey(f24Slot) == GHOSTTY_KEY_F24,
                     "The active pane owns an extended physical key")) return false;
        const MSG pending{hwnd, WM_KEYDOWN, 'A', (0x1e << 16) | 1};
        if (!require(!window.pretranslate(pending) && window.input_.textKeyState().slot.has_value(),
                     "A printable key is pending Windows translation")) return false;
        window.selectTab(0);
        if (!require(!window.input_.textKeyState().slot && window.input_.pressedKey(f24Slot) == GHOSTTY_KEY_UNIDENTIFIED,
                     "Switching panes releases physical keys and drops pending translated text")) return false;
        SendMessageW(hwnd, WM_CHAR, 'a', pending.lParam);
        SendMessageW(hwnd, WM_KEYUP, VK_F24, f24Press | (1ull << 31));
        if (!require(window.input_.pressedKey(f24Slot) == GHOSTTY_KEY_UNIDENTIFIED,
                     "Late text and key-up do not become owned by the new pane")) return false;
        window.selectTab(1);
        TerminalTestAccess::output(*window.workspace_.tabs()[0].focus->terminal, "\a");
        TerminalTestAccess::output(*window.workspace_.tabs()[0].focus->terminal, "\x1b]9;4;2;25\a");
        SendMessageW(hwnd, SessionUpdate, original, 0);
        if (!require(hasPendingNotification(*window.workspace_.tabs()[0].root) &&
                     !hasPendingNotification(*window.workspace_.tabs()[1].root) &&
                     window.workspace_.tabs()[0].progress == TerminalProgress{TerminalProgress::Error, 25} &&
                     window.workspace_.tabs()[1].progress.state == TerminalProgress::None,
                     "A background session updates only its own tab's attention and progress")) return false;
        const auto testTaskbarProgress = [&] {
            const auto taskbar = Microsoft::WRL::Make<TestTaskbar>();
            if (!taskbar) return false;
            taskbar->calls.reserve(16);
            auto previousTaskbar = window.taskbar_.replace(Microsoft::WRL::ComPtr<ITaskbarList3>(taskbar));
            const auto report = [&](std::string_view sequence) {
                TerminalTestAccess::output(*window.terminal(), sequence);
                SendMessageW(hwnd, SessionUpdate, second, 0);
            };
            window.selectTab(0);
            window.selectTab(1);
            report("\x1b]9;4;4;40\a");
            report("\x1b]9;4;3\a");
            report("\x1b]9;4;3;90\a");
            taskbar->failNextValue = true;
            report("\x1b]9;4;1;60\a");
            SendMessageW(hwnd, SessionUpdate, second, 0);
            report("\x1b]9;4;1;70\a");
            report("\x1b]9;4;0\a");
            window.taskbar_.replace(std::move(previousTaskbar));
            window.updateTaskbarProgress();
            constexpr auto value = TBPF_NOPROGRESS;
            return taskbar->calls == std::vector<TestTaskbar::Call>{
                {TBPF_ERROR}, {value, 25, 100}, {TBPF_NOPROGRESS}, {TBPF_PAUSED}, {value, 40, 100},
                {TBPF_NOPROGRESS}, {TBPF_INDETERMINATE}, {TBPF_NORMAL}, {value, 60, 100},
                {TBPF_NORMAL}, {value, 60, 100}, {value, 70, 100}, {TBPF_NOPROGRESS},
            };
        };
        auto& backgroundTerminal = *window.workspace_.tabs()[0].focus->terminal;
        backgroundTerminal.acknowledge();
        MSG titleMessage{};
        while (PeekMessageW(&titleMessage, hwnd, SessionUpdate, SessionUpdate, PM_REMOVE)) {
            DispatchMessageW(&titleMessage);
        }
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        window.layout();
        ValidateRect(hwnd, nullptr);
        TerminalTestAccess::output(backgroundTerminal, "\x1b]2;first title\x07");
        TerminalTestAccess::output(backgroundTerminal, "\x1b]2;last title\x07");
        while (PeekMessageW(&titleMessage, hwnd, SessionUpdate, SessionUpdate, PM_REMOVE)) {
            DispatchMessageW(&titleMessage);
        }
        AccessibilitySnapshot accessibility;
        window.readAccessibility(accessibility);
        const auto invalidated = GetUpdateRect(hwnd, nullptr, FALSE);
        const bool updatedName = accessibility.items.size() >= 2 &&
            accessibility.items[1].name == L"Tab 1: last title, attention requested";
        if (accessibility.items.size() >= 2 && (!invalidated || !updatedName)) {
            std::fprintf(stderr, "Background tab update: invalidated=%d, title=%s\n",
                         invalidated, narrow(accessibility.items[1].name).c_str());
        }
        if (!require(invalidated && updatedName,
                     "Back-to-back background titles invalidate the window and update the accessible name while retaining attention"))
            return false;
        if (!require(accessibility.items.size() == 4 && accessibility.items[1].kind == AccessibleItem::Tab &&
                     accessibility.items[1].status == L"Error at 25%" &&
                     accessibility.items[2].selected && accessibility.items[3].kind == AccessibleItem::Pane,
                     "Accessibility exposes tab selection and the visible pane")) return false;
        if (!require(testTaskbarProgress(), "Taskbar follows the active tab, resets before indeterminate, and retries failed updates"))
            return false;
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        TerminalTestAccess::output(*window.terminal(), "\x1b[?1049h\x1b[HUIA-中文");
        window.terminal()->frame();
        window.updateAccessibility();
        Microsoft::WRL::ComPtr<IRawElementProviderSimple> paneProvider;
        Microsoft::WRL::ComPtr<IUnknown> pattern;
        Microsoft::WRL::ComPtr<ITextProvider> textProvider;
        Microsoft::WRL::ComPtr<ITextRangeProvider> range;
        BSTR contents = nullptr;
        const auto paneId = window.terminal()->id();
        const bool readable = SUCCEEDED(accessiblePaneProvider(window.accessibility_, paneId, paneProvider.GetAddressOf())) &&
            SUCCEEDED(paneProvider->GetPatternProvider(UIA_TextPatternId, pattern.GetAddressOf())) && pattern &&
            SUCCEEDED(pattern.As(&textProvider)) && SUCCEEDED(textProvider->get_DocumentRange(range.GetAddressOf())) &&
            SUCCEEDED(range->GetText(-1, &contents)) && contents &&
            std::wstring_view(contents, SysStringLen(contents)).find(L"UIA-中文") != std::wstring_view::npos;
        SysFreeString(contents);
        TerminalTestAccess::output(*window.terminal(), "\x1b[?1049l");
        const auto testScrollbar = [&] {
            auto& current = *window.terminal();
            std::string history;
            for (int i = 0; i < 200; ++i) history += "scrollbar row\r\n";
            TerminalTestAccess::output(current, history);
            current.frame();
            auto bar = window.scrollbarLayout(*window.focus());
            if (IsRectEmpty(&bar.thumb) || bar.thumb.bottom != bar.track.bottom) return false;
            const auto testScrollbarColors = [&] {
                const auto background = window.config_.background, foreground = window.config_.foreground;
                Frame colors;
                colors.background = background;
                colors.foreground = foreground;
                RECT client{};
                GetClientRect(hwnd, &client);
                const auto tab = window.chrome_.tabs[window.workspace_.active()].hit;
                const POINT thumb{(bar.thumb.left + bar.thumb.right) / 2, (bar.thumb.top + bar.thumb.bottom) / 2};
                const POINT progress{tab.left + (tab.right - tab.left) / 4, tab.bottom - window.scale(3)};
                const bool savedContrast = window.palette_.highContrast, savedActive = window.activated_;
                const POINT savedHover = window.input_.hover();
                const auto systemRgb = [](int index) {
                    const auto color = GetSysColor(index);
                    return (uint32_t(GetRValue(color)) << 16) | (uint32_t(GetGValue(color)) << 8) | GetBValue(color);
                };
                auto draw = [&](bool contrast, bool hovered, bool withProgress,
                                uint32_t thumbColor, uint32_t progressColor) {
                    window.palette_ = ChromePalette(window.config_, contrast);
                    window.activated_ = false;
                    window.input_.hoverAt(hovered ? thumb : POINT{-1, -1});
                    if (!window.graphics_.begin(client.right, client.bottom, background)) return false;
                    window.paintScrollbar(*window.focus(), colors);
                    window.paintTabProgress(tab, withProgress ? TerminalProgress{TerminalProgress::Normal, 50}
                                                               : TerminalProgress{}, window.palette_);
                    const auto pixels = GraphicsTestAccess::readFrame(window.graphics_);
                    if (pixels.size() != static_cast<size_t>(client.right) * client.bottom) return false;
                    const auto rgb = [&](POINT point) { return pixels[point.y * client.right + point.x] & 0xffffff; };
                    return rgb(thumb) == thumbColor && rgb(progress) == progressColor;
                };
                const bool ok = draw(false, false, false, blend(window.config_.chromeBackground, window.config_.chromeForeground, 39), background) &&
                    draw(false, true, true, blend(window.config_.chromeBackground, window.config_.chromeForeground, 67), window.config_.chromeForeground) &&
                    draw(true, true, true, systemRgb(COLOR_HIGHLIGHT), systemRgb(COLOR_HIGHLIGHT));
                window.palette_ = ChromePalette(window.config_, savedContrast);
                window.activated_ = savedActive;
                window.input_.hoverAt(savedHover);
                return ok;
            };
            if (!require(testScrollbarColors(), "Scrollbar and tab progress draw themed and high-contrast pixels"))
                return false;
            const auto testHeaderColors = [&] {
                const auto background = window.config_.chromeBackground;
                RECT client{};
                GetClientRect(hwnd, &client);
                const auto tab = window.chrome_.tabs[window.workspace_.active()].hit;
                const auto offset = window.scale(5);
                const POINT tabFill{(tab.left + tab.right) / 2, tab.top + window.scale(3)};
                const POINT plus{window.chrome_.plus.left + offset, window.chrome_.plus.top + offset};
                const POINT close{window.chrome_.caption[2].left + offset, offset};
                const auto systemRgb = [](int index) {
                    const auto color = GetSysColor(index);
                    return (uint32_t(GetRValue(color)) << 16) | (uint32_t(GetGValue(color)) << 8) | GetBValue(color);
                };
                const bool savedContrast = window.palette_.highContrast;
                const auto savedHover = window.input_.hover();
                const auto savedHot = window.input_.captionHot(), savedPressed = window.input_.captionPressed();
                const auto screenshots = environment(L"STILL_TEST_HEADER_SCREENSHOTS");
                const auto draw = [&](bool contrast, bool pressed) {
                    window.palette_ = ChromePalette(window.config_, contrast);
                    window.input_.hoverAt(plus);
                    window.input_.simulateCaption(2, pressed ? 2 : -1);
                    if (!window.graphics_.begin(client.right, client.bottom, background)) return false;
                    window.paintHeader(client.right);
                    const auto pixels = GraphicsTestAccess::readFrame(window.graphics_);
                    if (pixels.size() != static_cast<size_t>(client.right) * client.bottom) return false;
                    if (!screenshots.empty() && !pressed) {
                        const auto name = contrast ? L"header-high-contrast.bmp" : L"header-dark.bmp";
                        if (!saveWindowPreview(std::filesystem::path(screenshots) / name, pixels, client.right,
                                               window.header())) return false;
                    }
                    const auto rgb = [&](POINT point) { return pixels[point.y * client.right + point.x] & 0xffffff; };
                    const auto highlight = systemRgb(COLOR_HIGHLIGHT);
                    const bool transparent = !contrast && window.graphics_.composed();
                    const bool system = !transparent;
                    return (pixels[2 * client.right + 2] >> 24) == (transparent ? 0u : 255u) &&
                           (pixels[window.header() * client.right + 2] >> 24) == 255 &&
                           rgb({2, 2}) == (system ? systemRgb(COLOR_WINDOW) : 0) &&
                           rgb(tabFill) == (system ? highlight : blend(background, window.config_.accent, 16)) &&
                           rgb(plus) == (system ? highlight : ChromePalette(window.config_, false).hover) &&
                           rgb(close) == (system ? (pressed ? systemRgb(COLOR_WINDOWTEXT) : highlight) : 0xc42b1cu);
                };
                const auto cachedHeader = [&](bool contrast) {
                    window.palette_ = ChromePalette(window.config_, contrast);
                    window.input_.hoverAt({-1, -1});
                    window.input_.simulateCaption(-1, -1);
                    window.headerDirty_ = true;
                    if (!window.graphics_.begin(client.right, client.bottom, background)) return false;
                    window.paintHeader(client.right);
                    const auto direct = GraphicsTestAccess::readFrame(window.graphics_);
                    if (direct.empty() || !window.graphics_.begin(client.right, client.bottom, background)) return false;
                    window.compositeHeader(client.right);
                    const auto cached = GraphicsTestAccess::readFrame(window.graphics_);
                    // Direct2D can round antialiased edges differently on the two render targets.
                    const auto sameColor = [](uint32_t a, uint32_t b) {
                        if (a == b) return true;
                        if ((a >> 24) != (b >> 24)) return false;
                        for (int shift : {0, 8, 16}) {
                            const int delta = int((a >> shift) & 255) - int((b >> shift) & 255);
                            if (std::abs(delta) > 1) return false;
                        }
                        return true;
                    };
                    if (!std::ranges::equal(direct, cached, sameColor)) return false;
                    // Reusing the same bitmap must be bit-exact.
                    if (!window.graphics_.begin(client.right, client.bottom, background)) return false;
                    window.compositeHeader(client.right);
                    return cached == GraphicsTestAccess::readFrame(window.graphics_);
                };
                const bool composed = window.graphics_.composed();
                bool ok = draw(false, false) && draw(true, false) && draw(true, true) &&
                          cachedHeader(false) && cachedHeader(true);
                // Simulate an effects policy change without modifying the desktop settings.
                window.graphics_.enableBackdrop(false);
                ok &= cachedHeader(false) && !window.graphics_.composed() && draw(false, true);
                window.updateCaption();
                ok &= cachedHeader(false) && window.graphics_.composed() == composed;
                window.headerDirty_ = true;
                window.palette_ = ChromePalette(window.config_, savedContrast);
                window.input_.hoverAt(savedHover);
                window.input_.simulateCaption(savedHot, savedPressed);
                return ok;
            };
            if (!require(testHeaderColors(), "Title bar uses system colors for selected, hovered and pressed states"))
                return false;
            mouse(WM_LBUTTONDOWN, bar.thumb);
            if (window.input_.gesture().scrollbarPane != window.focus() || GetCapture() != hwnd) return false;
            SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(bar.thumb.left + 1, bar.track.top));
            mouse(WM_LBUTTONUP, bar.track);
            if (!canceled() || current.frame().scrollbar.offset != 0) return false;
            bar = window.scrollbarLayout(*window.focus());
            mouse(WM_LBUTTONDOWN, {bar.track.left, bar.thumb.bottom, bar.track.right, bar.track.bottom});
            mouse(WM_LBUTTONUP, bar.track);
            const auto page = current.frame().scrollbar;
            if (page.offset != page.len) return false;
            window.updateAccessibility();
            Microsoft::WRL::ComPtr<IUnknown> scrollPattern;
            Microsoft::WRL::ComPtr<IScrollProvider> provider;
            BOOL scrollable = FALSE;
            double percent = 0;
            if (!paneProvider || FAILED(paneProvider->GetPatternProvider(UIA_ScrollPatternId, scrollPattern.GetAddressOf())) ||
                !scrollPattern || FAILED(scrollPattern.As(&provider)) ||
                FAILED(provider->get_VerticallyScrollable(&scrollable)) || !scrollable ||
                FAILED(provider->get_VerticalScrollPercent(&percent)) || percent <= 0 || percent >= 100 ||
                FAILED(provider->SetScrollPercent(UIA_ScrollPatternNoScroll, 100.))) return false;
            MSG scroll{};
            if (!PeekMessageW(&scroll, hwnd, AccessibilityScroll, AccessibilityScroll, PM_REMOVE)) return false;
            DispatchMessageW(&scroll);
            const auto bottom = current.frame().scrollbar;
            const bool keyboard = window.shortcut(VK_HOME, GHOSTTY_MODS_SHIFT) && current.frame().scrollbar.offset == 0 &&
                window.shortcut(VK_END, GHOSTTY_MODS_SHIFT) && current.frame().scrollbar.offset == bottom.offset;
            TerminalTestAccess::output(current, "\x1b[?1049h");
            current.frame();
            const auto alternate = window.scrollbarLayout(*window.focus());
            TerminalTestAccess::output(current, "\x1b[?1049l");
            current.clearScreen();
            return keyboard && bottom.offset == bottom.total - bottom.len && IsRectEmpty(&alternate.track);
        };
        if (!require(testScrollbar(), "Scrollbar drag, page clicks, and UI Automation share the pane viewport"))
            return false;
        ShowWindow(hwnd, SW_HIDE);
        window.updateAccessibility();
        if (!require(readable, "UI Automation TextPattern reads visible Unicode text through a published snapshot"))
            return false;
        SendMessageW(hwnd, AccessibilityInvoke, AccessibleItem::Tab, accessibility.items[1].id);
        if (!require(window.terminal()->id() == original, "Accessible tab activation selects its session")) return false;
        SendMessageW(hwnd, AccessibilityInvoke, AccessibleItem::Tab, accessibility.items[2].id);

        if (!require(window.shortcut('1', shortcut) && window.terminal()->id() == original &&
                     window.shortcut('Q', shortcut) && window.terminal()->id() == second,
                     "Number keys select tabs and last-tab returns to the previous session")) return false;
        if (!require(!window.execute(ShortcutAction::Leader), "Unbound Leader must be unavailable")) return false;
        window.bindings_.push_back({ShortcutAction::Leader, VK_F12});
        window.execute(ShortcutAction::Leader);
        window.bindings_.pop_back();
        if (!require(window.leader_, "Leader starts a timed chord")) return false;
        SendMessageW(hwnd, WM_TIMER, LeaderTimer, 0);
        if (!require(!window.leader_, "Leader timeout restores normal keyboard routing")) return false;
        window.execute(ShortcutAction::CopyMode);
        const auto modeKey = [&](WPARAM key) {
            return window.pretranslate(MSG{hwnd, WM_KEYDOWN, key, 1}) &&
                   window.pretranslate(MSG{hwnd, WM_KEYUP, key, 1});
        };
        if (!require(modeKey('V') && window.copyShape_ == CopyShape::Character && modeKey(VK_ESCAPE) &&
                     window.copying_ && window.copyShape_ == CopyShape::None && modeKey(VK_ESCAPE) &&
                     !window.copying_, "Escape cancels the keyboard selection before leaving copy mode")) return false;
        window.shortcut(VK_OEM_4, shifted);
        if (!require(window.terminal()->id() == original, "Alt+Shift+[ selects the previous tab")) return false;
        window.shortcut(VK_OEM_6, shifted);
        if (!require(window.terminal()->id() == second, "Alt+Shift+] selects the next tab")) return false;
        window.config_.shortcutStyle = still::builtinKeymap(L"windows");
        if (!require(!window.shortcut('T', shortcut) &&
                     window.shortcut(VK_TAB, GHOSTTY_MODS_CTRL) && window.terminal()->id() == original &&
                     window.shortcut(VK_TAB, windowsShortcut) && window.terminal()->id() == second &&
                     shortcutFor(still::builtinKeymap(L"windows"), 'T', windowsShortcut) == ShortcutAction::NewTab,
                     "Windows style restores legacy tab shortcuts")) return false;
        window.config_.shortcutStyle = still::builtinKeymap(L"mac");

        mouse(WM_LBUTTONDOWN, window.chrome_.tabs[0].hit);
        if (!require(window.input_.gesture().tabDrag == 0, "Mouse down starts tab drag")) return false;
        SendMessageW(hwnd, WM_CAPTURECHANGED, 0, 0);
        mouse(WM_MOUSEMOVE, window.chrome_.tabs[1].hit);
        if (!require(canceled() && window.workspace_.tabs()[0].focus->terminal->id() == original,
                     "Capture loss canceled drag and prevented reorder")) return false;

        mouse(WM_LBUTTONDOWN, window.chrome_.tabs[0].hit);
        mouse(WM_MOUSEMOVE, window.chrome_.tabs[1].hit);
        if (!require(window.workspace_.active() == 1 && window.terminal()->id() == original &&
                     window.workspace_.tabs()[0].focus->terminal->id() == second,
                     "Dragging reorders tabs and keeps the dragged session active")) return false;
        window.shortcut('W', shortcut);
        mouse(WM_MOUSEMOVE, window.chrome_.tabs[0].hit);
        if (!require(canceled() && window.workspace_.tabs().size() == 1 && window.terminal()->id() == second && compactHeader(),
                     "Closing a dragged tab restores focus and cancels capture")) return false;

        ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
        if (!require(IsIconic(hwnd) && window.chrome_.tabs.empty(), "Minimizing invalidates header geometry"))
            return false;
        window.newTab({}, Shell::Cmd);
        if (!require(window.chrome_.tabs.empty(), "Adding a minimized tab does not reuse old geometry")) return false;
        window.closeTab(window.workspace_.active());
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        if (!require(!IsIconic(hwnd) && window.chrome_.tabs.size() == 1 && compactHeader(),
                     "Restoring rebuilds the header for the remaining tab")) return false;
        ShowWindow(hwnd, SW_HIDE);

        window.shortcut('D', shortcut);
        auto& root = *window.workspace_.tabs()[0].root;
        if (!require(root.second && !root.stacked && window.focus() == root.second.get(),
                     "Alt+D splits right and focuses the new pane")) return false;
        TerminalTestAccess::output(*root.first->terminal, "\x1b]9;4;2;30\a");
        TerminalTestAccess::output(*root.second->terminal, "\x1b]9;4;1;70\a");
        SendMessageW(hwnd, SessionUpdate, root.first->terminal->id(), 0);
        if (!require(window.workspace_.tabs()[0].progress == TerminalProgress{TerminalProgress::Error, 30},
                     "A background pane's error takes precedence over the focused pane's progress")) return false;
        TerminalTestAccess::output(*root.first->terminal, "\x1b]9;4;1;30\a");
        SendMessageW(hwnd, SessionUpdate, root.first->terminal->id(), 0);
        if (!require(window.workspace_.tabs()[0].progress == TerminalProgress{TerminalProgress::Normal, 70},
                     "The focused pane wins when two panes have the same progress state")) return false;
        TerminalTestAccess::output(*root.first->terminal, "\x1b]9;4;0\a");
        TerminalTestAccess::output(*root.second->terminal, "\x1b]9;4;0\a");
        SendMessageW(hwnd, SessionUpdate, root.second->terminal->id(), 0);
        window.shortcut(VK_OEM_4, shortcut);
        if (!require(window.focus() == root.first.get(), "Alt+[ selects the previous pane")) return false;
        window.shortcut(VK_OEM_6, shortcut);
        if (!require(window.focus() == root.second.get(), "Alt+] selects the next pane")) return false;
        const auto testUiInvalidation = [&] {
            if (window.scheduler_.pending()) window.finishOutputFrame();
            const auto plus = window.chrome_.plus;
            const POINT inside{plus.left + 2, plus.top + 2};
            window.move(inside);
            window.paneFrame(*root.first);
            window.paneFrame(*root.second);
            const auto before = window.uiCounters_;
            for (int i = 0; i < 100; ++i) window.move({inside.x + i % 4, inside.y});
            const auto redundant = window.uiCounters_.redraws - before.redraws;
            window.move({-1, -1});
            window.paneFrame(*root.first);
            window.paneFrame(*root.second);
            const auto hoverSnapshots = window.uiCounters_.snapshots - before.snapshots;
            if (redundant || hoverSnapshots || window.uiCounters_.redraws != before.redraws + 1) return false;
            TerminalTestAccess::output(*root.second->terminal, "\x1b[H#");
            SendMessageW(hwnd, SessionUpdate, root.second->terminal->id(), 0);
            if (window.scheduler_.pending()) window.finishOutputFrame();
            window.paneFrame(*root.first);
            const auto& refreshed = window.paneFrame(*root.second);
            if (refreshed.rows.empty() || refreshed.rows.front().empty() ||
                refreshed.rows.front().front().text != L"#") return false;
            const auto captures = window.uiCounters_.snapshots - before.snapshots;
            if (const auto path = environment(L"STILL_TEST_UI_METRICS"); !path.empty()) {
                std::ofstream out{std::filesystem::path(path)};
                out << "metric,value\nsame_target_redraws," << redundant << "\nhover_snapshots," << hoverSnapshots
                    << "\none_changed_pane_snapshots," << captures << '\n';
                // Isolate snapshot preparation from Present, shell scheduling and live output.
                std::array<std::unique_ptr<Pane>, 4> panes;
                for (auto& pane : panes) {
                    pane = window.pane({}, Shell::Cmd);
                    if (!pane->terminal->valid() || window.paneFrame(*pane).rows.empty()) return false;
                }
                const auto cycles = [&](bool all) -> ULONG64 {
                    ULONG64 start{}, end{};
                    if (!QueryThreadCycleTime(GetCurrentThread(), &start)) return 0;
                    for (int iteration = 0; iteration < 200; ++iteration) {
                        TerminalTestAccess::output(*panes.front()->terminal, (iteration % 2) != 0 ? "\rA" : "\rB");
                        for (auto& pane : panes) {
                            pane->needsSnapshot = all || pane == panes.front();
                            window.paneFrame(*pane);
                        }
                    }
                    return QueryThreadCycleTime(GetCurrentThread(), &end) ? (end - start) / 200 : 0;
                };
                std::array<ULONG64, 7> full{}, selective{};
                for (size_t i = 0; i < full.size(); ++i) {
                    full[i] = cycles(true);
                    selective[i] = cycles(false);
                }
                std::ranges::sort(full);
                std::ranges::sort(selective);
                out << "all_four_snapshot_cycles," << full[3] << "\nselective_snapshot_cycles," << selective[3] << '\n';
                if (!out || !full[3] || !selective[3]) return false;
            }
            return captures == 1;
        };
        if (!require(testUiInvalidation(), "Same-target moves skip redraws and only changed panes capture frames"))
            return false;
        const auto testPaneNotifications = [&] {
            const auto sendNotice = [&](Pane& pane, std::string_view sequence) {
                TerminalTestAccess::output(*pane.terminal, sequence);
                SendMessageW(hwnd, SessionUpdate, pane.terminal->id(), 0);
            };
            const bool activated = std::exchange(window.activated_, true);
            sendNotice(*root.first, "\x1b]777;notify;Codex;Task complete\a");
            const auto taggedSource = root.first->notificationPending && !root.second->notificationPending &&
                                      hasPendingNotification(root);
            window.updateAccessibility();
            AccessibilitySnapshot snapshot;
            window.readAccessibility(snapshot);
            const auto accessible = std::ranges::any_of(snapshot.items, [](const AccessibleItem& item) {
                return item.kind == AccessibleItem::Pane && item.status == L"Attention requested";
            });
            auto rendered = true;
            const bool savedContrast = window.palette_.highContrast;
            const auto screenshots = environment(L"STILL_TEST_NOTIFICATION_SCREENSHOTS");
            Frame hoveredLink;
            if (!screenshots.empty()) {
                TerminalTestAccess::output(*root.first->terminal,
                    "\x1b[H\x1b[2JCodex CLI\r\n\r\nTask complete. Review src/window.cpp:42.\r\n");
                TerminalTestAccess::output(*root.second->terminal, "\x1b[H\x1b[2JPowerShell\r\n\r\nPS> ");
                hoveredLink = root.first->terminal->frame(POINT{24, 2});
                rendered &= hoveredLink.hoveredLink.has_value();
            }
            for (const bool highContrast : {false, true}) {
                window.palette_ = ChromePalette(window.config_, highContrast);
                RECT client{};
                GetClientRect(hwnd, &client);
                const auto background = window.config_.background;
                if (!window.graphics_.begin(client.right, client.bottom, background)) { rendered = false; break; }
                window.paintHeader(client.right);
                window.paintPane(root, screenshots.empty() ? nullptr : root.first.get(),
                                 screenshots.empty() ? nullptr : &hoveredLink);
                const auto pixels = GraphicsTestAccess::readFrame(window.graphics_);
                if (pixels.size() != static_cast<size_t>(client.right) * client.bottom) { rendered = false; break; }
                const auto dotX = window.paneContent(*root.first).right - window.scale(4) - window.scale(3);
                const auto dotY = root.first->area.top + window.scale(4) + window.scale(3);
                const auto color = GetSysColor(COLOR_HOTLIGHT);
                const auto marker = highContrast ? (uint32_t(GetRValue(color)) << 16) |
                    (uint32_t(GetGValue(color)) << 8) | GetBValue(color) : window.config_.accent;
                rendered &= (pixels[dotY * client.right + dotX] & 0xffffff) == marker;
                if (!screenshots.empty()) {
                    const auto name = highContrast ? L"codex-notification-high-contrast.bmp" : L"codex-notification-dark.bmp";
                    rendered &= saveWindowPreview(std::filesystem::path(screenshots) / name, pixels, client.right, client.bottom);
                }
            }
            window.palette_ = ChromePalette(window.config_, savedContrast);
            window.focusPane(root.first.get());
            const auto cleared = !hasPendingNotification(root);
            sendNotice(*root.second, "\a");
            const auto taggedBell = !root.first->notificationPending && root.second->notificationPending;
            window.focusPane(root.second.get());
            window.activated_ = activated;
            return taggedSource && accessible && rendered && cleared && taggedBell && !hasPendingNotification(root);
        };
        if (!require(testPaneNotifications(), "Codex OSC notifications and bells mark their source pane until it is focused"))
            return false;
        auto paneCenter = [](const Pane& pane) {
            return POINT{(pane.area.left + pane.area.right) / 2, (pane.area.top + pane.area.bottom) / 2};
        };
        auto right = paneCenter(*root.second);
        auto left = paneCenter(*root.first);
        TerminalTestAccess::output(*root.second->terminal, "\x1b[?1002h\x1b[?1006h");
        window.click(right, GHOSTTY_MOUSE_BUTTON_LEFT, false);
        window.click(right, GHOSTTY_MOUSE_BUTTON_RIGHT, false);
        const bool twoButtons = window.input_.gesture().pointerButtons.count() == 2;
        window.release(right, GHOSTTY_MOUSE_BUTTON_LEFT);
        const bool retained = window.input_.gesture().pointerButtons.count() == 1 && window.input_.gesture().pointerButtons.test(GHOSTTY_MOUSE_BUTTON_RIGHT);
        window.release(right, GHOSTTY_MOUSE_BUTTON_RIGHT);
        LPARAM rightClick = MAKELPARAM(right.x, right.y);
        window.inputMessage(WM_RBUTTONDOWN, MK_RBUTTON, rightClick);
        const bool applicationRelease = window.inputMessage(WM_RBUTTONUP, 0, rightClick).has_value();
        TerminalTestAccess::output(*root.second->terminal, "\x1b[?1002l\x1b[?1006l");
        if (!require(twoButtons && retained && canceled(), "Mouse capture retains each pressed application button"))
            return false;
        window.inputMessage(WM_RBUTTONDOWN, MK_RBUTTON, rightClick);
        const bool opensContextMenu = !window.inputMessage(WM_RBUTTONUP, 0, rightClick).has_value();
        if (!require(applicationRelease && opensContextMenu && canceled(),
                     "Right-click requests a context menu when the terminal handles the mouse")) return false;
        ClientToScreen(hwnd, &left);
        ClientToScreen(hwnd, &right);
        window.wheel(left, WHEEL_DELTA / 2);
        window.wheel(right, WHEEL_DELTA / 2);
        if (!require(window.input_.wheelTarget() == root.second->terminal->id() && window.input_.wheelRemainder() == WHEEL_DELTA / 2,
                     "Precision wheel fractions cannot trigger a step in another pane")) return false;
        mouse(WM_LBUTTONDOWN, root.divider);
        if (!require(window.input_.gesture().dividerDrag == &root, "Clicking divider starts pane drag")) return false;
        const auto oldDivider = root.divider.left;
        const auto beforeDrag = window.uiCounters_;
        auto movedDivider = root.divider;
        for (int i = 1; i <= 39; ++i) {
            auto intermediate = root.divider;
            OffsetRect(&intermediate, window.scale(i), 0);
            mouse(WM_MOUSEMOVE, intermediate);
        }
        OffsetRect(&movedDivider, window.scale(40), 0);
        mouse(WM_MOUSEMOVE, movedDivider);
        SendMessageW(hwnd, WM_PAINT, 0, 0);
        const auto dragLayouts = window.uiCounters_.dividerLayouts - beforeDrag.dividerLayouts;
        if (const auto path = environment(L"STILL_TEST_UI_METRICS"); !path.empty())
            std::ofstream(std::filesystem::path(path), std::ios::app) << "layouts_for_40_moves," << dragLayouts << '\n';
        if (!require(root.divider.left > oldDivider && root.first->area.right == root.divider.left &&
                     dragLayouts == 1, "One paint applies the latest split position and both pane bounds")) return false;
        const auto painted = root.divider.left;
        OffsetRect(&movedDivider, -window.scale(25), 0);
        mouse(WM_MOUSEMOVE, movedDivider);
        mouse(WM_LBUTTONUP, movedDivider);
        if (!require(root.divider.left < painted && root.first->area.right == root.divider.left &&
                     !window.dividerPending_, "Release flushes a pending divider move before the next paint")) return false;
        mouse(WM_LBUTTONDOWN, root.divider);
        window.shortcut('W', shortcut);
        mouse(WM_MOUSEMOVE, window.focus()->area);
        if (!require(canceled() && window.focus() == window.workspace_.tabs()[0].root.get() &&
                     window.terminal()->id() == second,
                     "Closing split cancels divider drag and restores focus to the surviving pane")) return false;

        window.shortcut('D', shifted);
        if (!require(window.workspace_.tabs()[0].root->second && window.workspace_.tabs()[0].root->stacked,
                     "Alt+Shift+D splits down")) return false;
        window.shortcut('W', shortcut);

        const auto testClickImage = [&] {
            auto* pane = window.focus();
            auto& terminal = *pane->terminal;
            TerminalTestAccess::output(terminal,
                "\x1b[?1049h\x1b[H\x1b_Ga=T,f=32,s=2,v=1,c=4,r=2,q=2;/wAA/wD/AP8=\x1b\\");
            const auto& frame = terminal.frame();
            const auto scrollPosition = frame.scrollbar.offset;
            const POINT point{pane->area.left + window.padding() + 1, pane->area.top + window.padding() + 1};
            if (frame.images().empty() || !window.imageAt(*pane, point)) return false;
            const auto click = [&] {
                window.click(point, GHOSTTY_MOUSE_BUTTON_LEFT, false);
                window.release(point, GHOSTTY_MOUSE_BUTTON_LEFT);
            };
            if (!require(testImageViewerDialog(hwnd, L"2 × 1", click), "Open the full raster with a normal click") ||
                window.focus() != pane ||
                terminal.frame().scrollbar.offset != scrollPosition) return false;
            TerminalTestAccess::output(terminal, "\x1b[?1002h\x1b[?1006h");
            window.click(point, GHOSTTY_MOUSE_BUTTON_LEFT, false);
            const bool appOwnsClick = window.input_.gesture().pointerButtons.test(GHOSTTY_MOUSE_BUTTON_LEFT) &&
                                      !window.input_.gesture().pressedImage;
            window.release(point, GHOSTTY_MOUSE_BUTTON_LEFT);
            BYTE keyboard[256]{}, modKeys[256]{};
            if (!GetKeyboardState(keyboard)) return false;
            std::copy(std::begin(keyboard), std::end(keyboard), modKeys);
            modKeys[VK_MENU] = modKeys[VK_LMENU] = 0x80;
            modKeys[VK_RMENU] = modKeys[VK_CONTROL] = modKeys[VK_SHIFT] = 0;
            const auto style = std::exchange(window.config_.shortcutStyle, still::builtinKeymap(L"mac"));
            const bool modified = SetKeyboardState(modKeys) && testImageViewerDialog(hwnd, L"2 × 1", click);
            const bool restored = SetKeyboardState(keyboard) != FALSE;
            window.config_.shortcutStyle = style;
            TerminalTestAccess::output(terminal, "\x1b[?1002l\x1b[?1006l\x1b[?1049l");
            return require(appOwnsClick, "Application mouse reporting must intercept an unmodified click") &&
                   require(modified, "Alt-click must open the image during application mouse reporting") &&
                   require(restored, "Restore keyboard modifiers after the image viewer test");
        };
        if (!require(testClickImage(), "Clicking a Kitty placement opens its full stored raster and honors application mouse capture"))
            return false;
        const auto testOriginalImageFile = [&] {
            const auto file = std::filesystem::current_path() / (L"still image fixture " + std::to_wstring(GetCurrentProcessId()) + L".bmp");
            struct Cleanup {
                const std::filesystem::path& file;
                ~Cleanup() { std::error_code error; std::filesystem::remove(file, error); }
            } cleanup{file};
            constexpr int width = 1600, height = 900;
            const std::vector<uint32_t> pixels(width * height, 0xff386eb4);
            if (!saveWindowPreview(file, pixels, width, height)) return false;
            const auto open = [&](const std::wstring& path) { window.openTerminalLink(path, *window.terminal()); };
            if (!testImageViewerDialog(hwnd, L"1600 × 900", [&] { open(file.wstring()); })) return false;
            const auto missing = file.wstring() + L"-missing.png";
            if (!testImageViewerDialog(hwnd, L"Image could not be opened.", [&] { open(missing); })) return false;
            const auto previewFile = environment(L"STILL_TEST_IMAGE_VIEWER_PREVIEW_FILE");
            const auto preview = environment(L"STILL_TEST_IMAGE_VIEWER_SCREENSHOT");
            if (previewFile.empty() || preview.empty()) return true;
            const bool dark = testImageViewerDialog(hwnd, L"", [&] { open(previewFile); }, preview);
            const bool savedContrast = std::exchange(window.palette_.highContrast, true);
            auto contrastPath = std::filesystem::path(preview);
            contrastPath.replace_filename(contrastPath.stem().wstring() + L"-high-contrast.bmp");
            const bool contrast = testImageViewerDialog(hwnd, L"", [&] { open(previewFile); }, contrastPath.wstring());
            window.palette_ = ChromePalette(window.config_, savedContrast);
            return dark && contrast;
        };
        if (!require(testOriginalImageFile(), "A local image link opens the original pixels in the Still viewer")) return false;

        const auto area = window.focus()->area;
        const int x = area.left + window.padding() + window.graphics_.cellWidth() * 4;
        const int y = area.top + window.padding() + window.graphics_.cellHeight() * 4;
        const RECT cell = sizeRect(x, y, 1, 1);
        const RECT jitter = sizeRect(x + 1, y, 1, 1);
        const auto background = window.terminal()->frame().rows.at(4).at(4).background;
        mouse(WM_LBUTTONDOWN, cell);
        mouse(WM_MOUSEMOVE, jitter);
        mouse(WM_LBUTTONUP, jitter);
        if (!require(canceled() && window.terminal()->frame().rows.at(4).at(4).background == background,
                     "Clicking with small mouse movement leaves the blank cell unselected")) return false;

        const RECT end = sizeRect(x + window.graphics_.cellWidth() * 3, y, 1, 1);
        mouse(WM_LBUTTONDOWN, cell);
        mouse(WM_MOUSEMOVE, end);
        mouse(WM_LBUTTONUP, end);
        if (!require(canceled() && window.terminal()->frame().rows.at(4).at(4).background != background,
                     "Dragging across cells still highlights the selection")) return false;

        TerminalTestAccess::output(*window.terminal(), "\x1b[5;5Hhttps://example.test\x1b[?1000h");
        const auto startsLink = [&](const still::Keymap& style, int control = 0, int shift = 0, int alt = 0) {
            BYTE mouseKeys[256]{};
            if (control) mouseKeys[VK_CONTROL] = mouseKeys[control] = 0x80;
            if (shift) mouseKeys[VK_SHIFT] = mouseKeys[shift] = 0x80;
            if (alt) mouseKeys[VK_MENU] = mouseKeys[alt] = 0x80;
            window.config_.shortcutStyle = style;
            SetKeyboardState(mouseKeys);
            mouse(WM_LBUTTONDOWN, cell);
            const bool pressed = window.input_.gesture().pressedLink == L"https://example.test" &&
                                 window.input_.gesture().pointerButtons.none();
            mouse(WM_MOUSEMOVE, end);
            mouse(WM_LBUTTONUP, end);
            SetKeyboardState(originalKeys);
            return pressed;
        };
        const bool linkPresets = startsLink(still::builtinKeymap(L"mac"), 0, 0, VK_LMENU) &&
                                 !startsLink(still::builtinKeymap(L"mac"), 0, 0, VK_RMENU) &&
                                 startsLink(still::builtinKeymap(L"windows"), VK_LCONTROL) &&
                                 !startsLink(still::builtinKeymap(L"tui"), VK_LCONTROL) &&
                                 startsLink(still::builtinKeymap(L"tui"), VK_LCONTROL, VK_LSHIFT);
        TerminalTestAccess::output(*window.terminal(), "\x1b[?1000l");
        window.config_.shortcutStyle = still::builtinKeymap(L"mac");
        if (!require(linkPresets && window.input_.gesture().pressedLink.empty() && canceled(),
                     "Only the preset link chord overrides mouse reporting and dragging cancels the link")) return false;

        ShowWindow(hwnd, SW_SHOWNORMAL);
        SetFocus(hwnd);
        window.config_.shortcutStyle = still::builtinKeymap(L"windows");
        mouse(WM_MOUSEMOVE, cell);
        BYTE hoverKeys[256]{};
        hoverKeys[VK_CONTROL] = hoverKeys[VK_LCONTROL] = 0x80;
        ValidateRect(hwnd, nullptr);
        const bool pressed = SetKeyboardState(hoverKeys) != FALSE;
        window.pretranslate(MSG{hwnd, WM_KEYDOWN, VK_CONTROL});
        const auto hover = window.linkHoverCell(*window.focus());
        const bool highlighted = hover && window.terminal()->frame(hover).hoveredLink && GetUpdateRect(hwnd, nullptr, FALSE);
        ValidateRect(hwnd, nullptr);
        hoverKeys[VK_CONTROL] = hoverKeys[VK_LCONTROL] = 0;
        const bool released = SetKeyboardState(hoverKeys) != FALSE;
        window.pretranslate(MSG{hwnd, WM_KEYUP, VK_CONTROL});
        const bool cleared = !window.linkHoverCell(*window.focus()) && GetUpdateRect(hwnd, nullptr, FALSE);
        SetKeyboardState(originalKeys);
        window.config_.shortcutStyle = still::builtinKeymap(L"mac");
        if (!require(pressed && highlighted && released && cleared,
                     "Pressing and releasing the link modifier repaints under a stationary pointer")) return false;
        window.terminal()->select(4 * window.graphics_.cellWidth(), 4 * window.graphics_.cellHeight(), true, true);
        SendMessageW(hwnd, WM_CONTEXTMENU, reinterpret_cast<WPARAM>(hwnd), -1);
        auto* context = window.menu_.popup.get();
        const PopupMenu shellStyle(window.dpi_, window.config_, ShellChosen);
        for (const bool contrast : {false, true}) {
            PopupMenu history(window.dpi_, ChromePalette(window.config_, contrast), 0);
            history.history = true;
            history.commands = {L"git status", L"echo Still", L"git log"};
            history.query = L"STILL";
            history.filterHistory();
            if (!require(history.items.size() == 2 && history.items[1].command == 101 &&
                         history.items[1].label == L"echo Still", "History filtering preserves the original index")) return false;
            history.query = L"unmatched";
            history.filterHistory();
            if (!require(history.items.size() == 2 && !history.items[1].enabled,
                         "An empty history result cannot insert a command")) return false;
        }
        if (!context || !context->window || !context->list || context->items.size() < 8)
            return require(false, "The terminal context menu offers editing and export actions");
        if (!require(context->commandMessage == TerminalMenuChosen && context->surface == shellStyle.surface &&
                     context->highlight == shellStyle.highlight && context->edge == shellStyle.edge &&
                     context->items[1].enabled,
                     "The terminal context menu shares the shell menu palette and enables Copy for selected text")) return false;
        SendMessageW(context->list, WM_KEYDOWN, VK_ESCAPE, 0);
        window.terminal()->select(4 * window.graphics_.cellWidth(), 4 * window.graphics_.cellHeight(), true);
        SendMessageW(hwnd, WM_CONTEXTMENU, reinterpret_cast<WPARAM>(hwnd), -1);
        context = window.menu_.popup.get();
        if (!context || !context->window || !context->list || context->items.size() < 8)
            return require(false, "The terminal context menu reopens after the selection is cleared");
        if (!require(!context->items[1].enabled,
                     "The context menu disables Copy without a selection")) return false;
        SendMessageW(context->list, LB_SETCURSEL, 1, 0);
        SendMessageW(context->list, WM_KEYDOWN, VK_RETURN, 0);
        if (!require(context->window, "Activating the disabled Copy entry leaves the context menu open")) return false;
        const auto clear = std::ranges::find(context->items, static_cast<WPARAM>(ShortcutAction::ClearScreen),
                                             &PopupMenu::Item::command);
        if (!require(clear != context->items.end(), "The menu contains Clear Screen")) return false;
        SendMessageW(context->list, LB_SETCURSEL, clear - context->items.begin(), 0);
        SendMessageW(context->list, WM_KEYDOWN, VK_RETURN, 0);
        MSG menuChoice{};
        if (!require(!context->window && GetFocus() == hwnd &&
                     PeekMessageW(&menuChoice, hwnd, TerminalMenuChosen, TerminalMenuChosen, PM_REMOVE) &&
                     menuChoice.wParam == static_cast<WPARAM>(ShortcutAction::ClearScreen) &&
                     menuChoice.lParam == context->ticket && context->session == window.terminal()->id(),
                     "Selecting a menu action restores terminal focus and targets the session that opened it")) return false;
        window.applySearch(SearchBar::Action::Show);
        RECT edit{};
        GetWindowRect(window.searchBar_.input(), &edit);
        MapWindowPoints(nullptr, hwnd, reinterpret_cast<POINT*>(&edit), 2);
        const auto searchColors = [&] {
            const auto savedContrast = window.palette_.highContrast;
            const auto dc = CreateCompatibleDC(nullptr);
            if (!dc) return false;
            bool matches = true;
            for (bool contrast : {false, true}) {
                window.palette_ = ChromePalette(window.config_, contrast);
                const auto brush = SendMessageW(hwnd, WM_CTLCOLOREDIT, reinterpret_cast<WPARAM>(dc),
                                                reinterpret_cast<LPARAM>(window.searchBar_.input()));
                const ChromePalette palette(window.config_, contrast);
                const auto background = winColor(palette.editor(true, false, GetFocus() == window.searchBar_.input()).fill);
                const auto foreground = winColor(palette.ink);
                matches &= brush == reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH)) &&
                           GetDCBrushColor(dc) == background && GetBkColor(dc) == background &&
                           GetTextColor(dc) == foreground;
            }
            window.palette_ = ChromePalette(window.config_, savedContrast);
            DeleteDC(dc);
            return matches;
        };
        if (!require(window.searching() && window.searchBar_.font() && searchColors() &&
                     !(GetWindowLongPtrW(window.searchBar_.input(), GWL_EXSTYLE) & WS_EX_CLIENTEDGE) &&
                     edit.left > window.searchBar_.field().left && edit.top > window.searchBar_.field().top &&
                     edit.right < window.searchBar_.field().right && edit.bottom < window.searchBar_.field().bottom &&
                     (GetWindowLongPtrW(window.searchBar_.next(), GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW &&
                     (GetWindowLongPtrW(window.searchBar_.closeButton(), GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW,
                     "Search uses an inset native editor and styled buttons")) return false;
        SendMessageW(window.searchBar_.input(), WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"search query"));
        if (!require(testEditMenu(window.searchBar_.input(), false),
                     "Search uses the edit menu and restores focus after Select all")) return false;
        SendMessageW(window.searchBar_.next(), BM_CLICK, 0, 0);
        if (!require(!window.searchBar_.status().empty(), "Find displays a search result or progress")) return false;
        const MSG escapeSearch{window.searchBar_.input(), WM_KEYDOWN, VK_ESCAPE, 1};
        if (!require(window.pretranslate(escapeSearch) && !window.searching() && window.searchBar_.status().empty(),
                     "Escape closes search and clears its status")) return false;
        window.applySearch(SearchBar::Action::Show);
        const MSG closeSearch{window.searchBar_.closeButton(), WM_KEYDOWN, VK_RETURN, 1};
        if (!require(window.searching() && GetWindowTextLengthW(window.searchBar_.input()) == 12 &&
                     window.pretranslate(closeSearch) && !window.searching(),
                     "Search keeps its query when reopened and Close responds to Enter")) return false;

        const auto repaint = [&] {
            window.recovery_.expire();
            InvalidateRect(hwnd, nullptr, FALSE);
            UpdateWindow(hwnd);
        };
        window.graphicsReady_ = false;
        GraphicsTestAccess::failInitialize(window.graphics_);
        repaint();
        if (!require(!window.recovery_.preferSoftware() && window.recovery_.waiting(GetTickCount64()),
                     "Graphics initialization failure schedules recovery")) return false;
        GraphicsTestAccess::failBegin(window.graphics_);
        repaint();
        GraphicsTestAccess::failPresent(window.graphics_);
        repaint();
        if (!require(window.recovery_.preferSoftware(),
                     "A successful Begin does not clear earlier failures when Present fails")) return false;
        repaint();
        if (!require(!window.recovery_.preferSoftware() && window.graphics_.software(),
                     "Recovery presents through WARP and resets the failure count")) return false;
        if (!require(testScrollRendering(window.graphics_), "WARP scroll reuse and redraw match direct pixels"))
            return false;
        auto* session = window.terminal();
        const auto originalSize = TerminalTestAccess::requestedSize(*session);
        SendMessageW(hwnd, WM_ENTERSIZEMOVE, 0, 0);
        SetWindowPos(hwnd, nullptr, 0, 0, 640, 400, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        const bool preservedDuringDrag = TerminalTestAccess::requestedSize(*session) == originalSize;
        SendMessageW(hwnd, WM_EXITSIZEMOVE, 0, 0);
        if (!require(preservedDuringDrag && TerminalTestAccess::requestedSize(*session) != originalSize,
                     "A window drag sends only its final grid to ConPTY")) return false;

        for (int round = 0; round < 3; ++round) {
            ShowWindow(hwnd, SW_MAXIMIZE);
            if (!require(IsZoomed(hwnd), "Maximize the real window")) return false;
            MONITORINFO monitor{};
            monitor.cbSize = sizeof(monitor);
            WINDOWINFO bounds{};
            bounds.cbSize = sizeof(bounds);
            if (!require(GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor) &&
                         GetWindowInfo(hwnd, &bounds) && EqualRect(&bounds.rcWindow, &monitor.rcWork) &&
                         EqualRect(&bounds.rcClient, &monitor.rcWork),
                         "The maximized window fills the monitor work area and leaves the taskbar visible")) return false;
            const auto maximized = TerminalTestAccess::requestedSize(*session);
            ShowWindow(hwnd, SW_MINIMIZE);
            SendMessageW(hwnd, WM_TIMER, StartupTimer, 0);
            if (!require(IsIconic(hwnd) && TerminalTestAccess::requestedSize(*session) == maximized,
                         "Minimize and relayout preserve the last nonzero terminal grid")) return false;
            ShowWindow(hwnd, SW_RESTORE);
            if (IsZoomed(hwnd)) ShowWindow(hwnd, SW_RESTORE);
            UpdateWindow(hwnd);
            if (!require(!IsIconic(hwnd) && window.terminal() == session && !session->finished(),
                         "Restoring the window keeps the original session alive")) return false;
        }
        const auto restoredGrid = TerminalTestAccess::requestedSize(*session);
        const auto deadline = GetTickCount64() + 3000;
        do {
            const auto& rows = session->frame().rows;
            if (rows.size() == restoredGrid.rows && !rows.empty() && rows.front().size() == restoredGrid.columns)
                return true;
            Sleep(10);
        } while (GetTickCount64() < deadline);
        return require(false, "The restored session publishes a frame at the final grid size");
    };

    const bool passed = tests();
    if (configReload) settingsStage("Close the primary window and retire sessions");
    SendMessageW(hwnd, WM_CLOSE, 0, 0);
    const auto deadline = GetTickCount64() + 10000;
    while (IsWindow(hwnd) && GetTickCount64() < deadline) {
        MSG message{};
        while (IsWindow(hwnd) && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (window.pretranslate(message)) continue;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        Sleep(10);
    }
    const bool closed = require(!IsWindow(hwnd), "Test window and retired sessions shut down");
    if (configReload) settingsStage("Finish window checks");
    return passed && closed ? 0 : 1;
}
