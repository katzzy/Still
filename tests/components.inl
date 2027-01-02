void testTomlDocument() {
    const auto paths = configPaths();
    require(paths.file() == paths.root / L"config.toml" && paths.root.filename() == L"Still" &&
            paths.cache() != paths.state() && paths.logs() != paths.cache() && paths.logs() != paths.state(),
            "Configuration, runtime state, cache and logs have independent locations");
    std::wstring error;
    for (const auto invalid : {"version = 1", "version = '2'", "version=2\n[terminal]\nbell='on'",
                               "version=2\n[window]\npadding=-1", "version=2\n[window]\nunknown=5",
                               "version=2\n[keybindings]\n'copy'='F8'", "version=2\n[font]\nfont-size=8.5"}) {
        require(!decodeConfigDocument(invalid, error) && error.contains(L"config.toml ("),
                "Invalid versions, types, keys and ranges report a location");
    }
    require(!decodeConfigDocument(std::string(1024 * 1024 + 1, ' '), error), "TOML files are limited to 1 MiB");
    const auto initial = decodeConfigDocument("version=2\r\n[font]\r\nfont='等宽' # retain\r\n"
        "[keybindings]\r\n\"terminal.copy\"='F7'\r\n[window]\r\npadding=10", error);
    require(initial.has_value(), "UTF-8 TOML accepts Unicode without a BOM");
    auto next = initial->edited({{L"terminal", L"font", {}, L"A\\B\"C"}, {L"terminal", L"padding", {}, L"6"},
                                 {L"shortcuts", L"terminal.copy", {}, {}}, {L"terminal", L"bell", {}, L"off"}}, error);
    require(next && next->bytes.contains(" # retain\r\n") && !next->bytes.contains("terminal.copy") &&
            next->value(L"terminal", L"font") == L"A\\B\"C" && next->value(L"terminal", L"padding") == L"6" &&
            next->value(L"terminal", L"bell") == L"off",
            "TOML edits preserve comments, escape strings and delete quoted keys through end of file");
}

void testWindowLifecycle() {
    still::WindowLifecycle lifecycle;
    require(!lifecycle.canRender() && !lifecycle.retire(), "Creation cannot retire or render a partial workspace");
    lifecycle.activate();
    require(lifecycle.beginReview() && !lifecycle.beginReview() && !lifecycle.retire(),
            "A close prompt blocks reentrant close requests");
    lifecycle.endReview();
    require(lifecycle.active(), "Cancelling a prompt restores input");
    lifecycle.waitForSave();
    require(lifecycle.beginReview(), "An overwrite prompt can interrupt a deferred close");
    lifecycle.endReview();
    require(lifecycle.phase() == still::WindowLifecycle::Phase::Saving && lifecycle.canRender(),
            "Overwrite review preserves the pending save");
    lifecycle.finishSave();
    require(lifecycle.retire() && !lifecycle.canRender() && !lifecycle.retire(),
            "Retirement is counted once and stops drawing");
    lifecycle.destroying();
    lifecycle.destroyed();
    lifecycle.activate();
    lifecycle.finishSave();
    lifecycle.endReview();
    require(lifecycle.phase() == still::WindowLifecycle::Phase::Destroyed, "Late completions cannot revive an HWND");
}

void testStartingDirectories() {
    const auto root = environment(L"SystemRoot");
    const auto missing = root + L"\\still-missing-" + std::to_wstring(GetCurrentProcessId());
    StartingDirectory directory(parseLocalDirectory(narrow(missing)));
    require(directory.path == missing && localDirectory(narrow(missing)).empty(),
            "Parsing an inherited directory preserves a missing candidate until launch");
    require(directory.resolve().empty(), "An explicit directory cannot silently fall back");
    directory.fallback = root;
    require(directory.resolve() == root, "An unavailable inherited directory falls back to configuration");
    directory.previous = root + L"\\System32";
    require(directory.resolve() == directory.previous, "Retry prefers the previous launch folder");
    directory.path = root;
    require(directory.resolve() == root, "A valid shell directory takes precedence on retry");
}

void testInstallerContract(const std::filesystem::path& path) {
    std::ifstream file(path);
    require(file.good(), "Read the Inno Setup definition");
    const std::string script(std::istreambuf_iterator<char>(file), {});
    std::ifstream xml(path.parent_path() / "identity.xml.in");
    const std::string identity(std::istreambuf_iterator<char>(xml), {});
    require(identity.contains("Type=\"Directory\"") && identity.contains("Type=\"Directory\\Background\"") &&
            identity.contains("<com:SurrogateServer") && identity.contains("Path=\"StillExplorer.dll\"") &&
            identity.contains("ProcessorArchitecture=\"@STILL_ARCH@\""), "Both folder verbs use the architecture-specific surrogate");
    require(script.contains("UpdateIdentity(PreviousInstallDir, 'remove')") &&
            script.contains("UpdateIdentity(ExpandConstant('{app}'), 'remove')") &&
            script.contains("WizardIsTaskSelected('explorercontext')") && script.contains("#ifdef IdentityDir") &&
            script.contains("Still.exe\"\" --working-directory \"\"%V") &&
            script.contains("Still.exe\"\" --working-directory \"\"%1"), "Optional registration retains both classic verbs");
    const auto minimum = script.find("MinVersion=");
    require(minimum < script.find("#if StillArch") && minimum == script.rfind("MinVersion=") &&
            script.substr(minimum).starts_with("MinVersion=10.0.26100\n"),
            "The installer requires Windows build 26100 on both architectures");
    const auto constant = [&](std::string name, int value) {
        return script.find(name + " = " + std::to_string(value) + ";") != script.npos;
    };
    require(constant("MinFontSize", MinFontPoints) && constant("MaxFontSize", MaxFontPoints) &&
            constant("DefaultFontSize", static_cast<int>(Config{}.points)), "Installer font limits match Still");
    for (int size : {MinFontPoints - 1, MinFontPoints, MaxFontPoints, MaxFontPoints + 1}) {
        std::wstring error;
        const auto document = decodeConfigDocument("version = 2\n[font]\nfont-size=" + std::to_string(size), error);
        const auto config = document ? parseConfig(*document, error) : std::nullopt;
        require(config.has_value() == (size >= MinFontPoints && size <= MaxFontPoints),
                "Config validation accepts exactly the installer font range at its boundaries");
    }
    for (size_t i = 0; i < std::size(BuiltinShells); ++i) {
        const auto shell = BuiltinShells[i];
        const int mask = 1 << i;
        auto bit = std::to_string(mask);
        if (shell == Shell::PowerShell7) {
            bit = "PowerShell7Bit";
            require(constant(bit, mask), "Installer PowerShell 7 mask matches the shell probe");
        }
        const auto start = script.find("if (Detected and " + bit + ") <> 0 then");
        require(start != script.npos && script.substr(start, script.find(';', start) - start).ends_with(
                    "'" + narrow(shellKey(shell)) + "')"), "Each detected shell bit selects its configuration key");
    }
}

void testGridRequests() {
    GridRequests grid;
    const auto initial = grid.latest();
    require(!grid.publish(initial.size, false), "An unchanged grid needs no wakeup");
    auto next = initial.size;
    ++next.columns;
    require(grid.publish(next, false), "Publish a resize while an earlier request is in flight");
    const auto pending = grid.latest();
    require(pending.size == next && pending.generation != initial.generation,
            "A new grid supersedes an earlier resize attempt");
    require(grid.publish(next, true) && grid.latest().generation != pending.generation,
            "Retrying a failed resize wakes the worker even for the same size");
}

void testInputQueueLeases() {
    InputQueue queue;
    using Priority = InputQueue::Priority;
    require(queue.enqueue(std::string(InputQueue::Capacity, 'x'), Priority::Bulk) == PasteResult::Queued,
            "Fill the queue without a terminal");
    {
        auto lease = queue.waitNext();
        require(lease && queue.enqueue("x", Priority::Bulk) == PasteResult::QueueFull,
                "An in-flight write retains the paste budget");
        require(queue.enqueue("interrupt", Priority::Interrupt) == PasteResult::Queued && lease.interrupted(),
                "Interrupt cancels the active paste");
    }
    require(queue.pendingBytes() == 9, "Releasing a write preserves newly queued bytes");
    queue.stop();
    require(!queue.waitNext() && !queue.pendingBytes(), "Stopping discards pending writes");
    InputQueue waiting;
    bool released = false;
    std::thread writer([&] { released = !waiting.waitNext(); });
    waiting.stop();
    writer.join();
    require(released, "Stop releases a waiting writer");
}

void testGraphicsRecovery() {
    still::GraphicsRecovery recovery;
    require(recovery.failed(100) == 100 && recovery.waiting(199) && !recovery.waiting(200),
            "Retry starts at the deadline");
    require(recovery.failed(200) == 200 && !recovery.preferSoftware() &&
            recovery.failed(400) == 400 && recovery.preferSoftware(),
            "Three consecutive failures trigger software rendering");
    for (unsigned attempt = 0; attempt < 10; ++attempt) recovery.failed(10000);
    require(recovery.waiting(13199) && !recovery.waiting(13200), "Retry delay caps at 3200 ms");
    recovery.presented();
    require(!recovery.waiting(10001) && !recovery.preferSoftware() && recovery.failed(10002) == 100,
            "Successful presentation clears the deadline and backoff");
}

void testFrameScheduler() {
    using still::FrameScheduler;
    FrameScheduler timing;
    using Action = FrameScheduler::Action;
    const auto start = FrameScheduler::Clock::time_point{};
    require(timing.output(1000, false) == Action::Redraw &&
            timing.output(1010, false) == Action::ArmTimer &&
            timing.arm(1010, start, true, false, false) &&
            timing.output(1011, false) == Action::Defer &&
            timing.output(1012, true) == Action::Redraw && timing.pending() &&
            timing.target(start + std::chrono::seconds(1)) == start + std::chrono::milliseconds(7),
            "Interactive echo preserves the pending frame deadline");
    timing.finish();
    require(timing.output(1200, false) == Action::Redraw && !timing.pending(),
            "An idle gap ends output coalescing");
    require(!timing.arm(1500, start, false, false, true) && timing.pending(),
            "Background software frames use only the fallback timer");
    timing.finish();
    require(timing.arm(1600, start, true, false, true) == std::chrono::milliseconds(10) &&
            timing.target(start + std::chrono::seconds(1)) == start + FrameScheduler::FallbackInterval &&
            timing.output(1601, false) == Action::Defer,
            "Active software frames coalesce output until the first timer deadline");
    timing.finish();
    for (const unsigned hz : {60u, 90u, 120u, 144u, 165u, 240u, 360u, 540u}) {
        timing.setRefreshRate(hz);
        require(timing.interval() == std::chrono::nanoseconds(1'000'000'000 / hz) &&
                timing.arm(2000, start, true, true, false) &&
                timing.target(start + std::chrono::seconds(1)) == start + timing.interval() * 3 / 4,
                "Continuous output leaves drawing time inside the monitor refresh period");
        timing.finish();
    }
    timing.setRefreshRate(144);
    require(timing.output(3000, false) == Action::Redraw &&
            timing.output(3001, true) == Action::Redraw &&
            timing.output(3006, true) == Action::ArmTimer &&
            timing.output(3008, true) == Action::Redraw,
            "Interactive batches can echo again after one 144 Hz frame");
    timing.setRefreshRate(1);
    require(timing.interval() == std::chrono::nanoseconds(16'666'666), "Unknown monitor rates fall back to 60 Hz");
    timing.setRefreshRate(144);
    const auto period = timing.interval();
    timing.beginPaint(start);
    timing.animate();
    require(timing.remaining(start + std::chrono::milliseconds(2)) == period - std::chrono::milliseconds(2),
            "Animation pacing accounts for rendering time");
    timing.beginPaint(start + period + std::chrono::milliseconds(1));
    timing.animate();
    require(timing.remaining(start + period + std::chrono::milliseconds(2)) == period - std::chrono::milliseconds(2),
            "A late wake does not accumulate drift");
    timing.beginPaint(start + period * 10);
    timing.animate();
    require(timing.remaining(start + period * 10) == period, "Missed animations do not queue catch-up frames");
    timing.beginPaint(start + period * 11);
    require(timing.remaining(start + period * 11) == FrameScheduler::Clock::duration::zero(),
            "A stationary header stops scheduling animation");
    timing.request(33);
    timing.request(12);
    timing.request(16);
    require(timing.delay() == 12, "The earliest requested redraw wins");
    timing.beginPaint();
    require(!timing.delay(), "Each paint computes its own deadline");
}

void testWorkspace() {
    // No HWND, shell or session worker is needed to exercise the tree.
    still::SessionManager sessions;
    still::Workspace workspace;
    const auto pane = [&](UINT_PTR id) {
        auto item = std::make_unique<still::Pane>();
        item->terminal = sessions.attach(std::make_shared<Terminal>(nullptr, id, Config{}, L""));
        require(item->terminal->valid(), "Initialize a windowless terminal");
        return item;
    };
    workspace.add(pane(1));
    workspace.add(pane(2));
    workspace.add(pane(3));
    workspace.select(1);
    const auto* original = workspace.focus();
    require(sessions.find(2) == original->terminal.get(), "The manager resolves a pane by its stable ID");
    bool rejected = false;
    try {
        sessions.attach(original->terminal.retain());
    } catch (const std::logic_error&) {
        rejected = true;
    }
    require(rejected && sessions.find(2) == original->terminal.get(), "A session cannot drive two panes");
    workspace.moveTab(0, 2);
    require(workspace.focus() == original && workspace.active() == 0,
            "Moving an inactive tab preserves the focused session");
    workspace.moveTab(0, 2);
    workspace.removeTab(1);
    require(workspace.focus() == original && workspace.active() == 1,
            "Removing a preceding tab keeps the moved tab active");
    workspace.focusPane(workspace.tabs().front().focus);
    require(workspace.focus() == original, "Focus cannot cross tab boundaries");
    const auto& tab = workspace.tabs()[workspace.active()];
    TerminalTestAccess::output(*original->terminal, "\x1b]2;Original\x07\x1b]9;4;2;25\x07");
    require(tab.label() == L"Original" && !tab.labelDirty(), "Reading the tab title fills its cache");
    workspace.split(std::make_unique<still::Pane>(), pane(4), true);
    TerminalTestAccess::output(*workspace.focus()->terminal, "\x1b]2;Split\x07\x1b]9;4;1;70\x07");
    require(tab.labelDirty() && tab.label() == L"Split", "A split invalidates the cached title");
    require(workspace.refreshProgress(workspace.active()) && tab.progress.state == TerminalProgress::Error &&
            !workspace.refreshProgress(workspace.active()), "An error in another pane outranks focused progress");
    TerminalTestAccess::output(*tab.root->first->terminal, "\x1b]133;C\x07\x1b]133;D;1\x07");
    tab.invalidateLabel();
    require(tab.label() == L"Split" && tab.commandState() == ProgramStatus::CommandState::Failed,
            "Background errors must preserve the focused pane title");
    workspace.focusPane(tab.root->first.get());
    require(tab.label() == L"Original", "Changing focus refreshes the title without a window");
    workspace.focusPane(tab.root->second.get());
    workspace.split(std::make_unique<still::Pane>(), pane(5), false);
    require(workspace.removeFocusedPane()->terminal->id() == 5 && workspace.focus()->terminal->id() == 4,
            "Closing a nested split promotes its sibling");
    workspace.removeFocusedPane();
    require(workspace.focus()->terminal->id() == 2, "Unsplit restores the original terminal");
    workspace.focus()->notificationPending = true;
    workspace.focus()->needsSnapshot = false;
    workspace.replaceFocusedSession(std::move(pane(6)->terminal));
    require(!sessions.find(2) && sessions.find(6) == workspace.focus()->terminal.get(),
            "Replacing a failed session removes its old binding");
    require(tab.labelDirty() && workspace.focus()->needsSnapshot && !workspace.focus()->notificationPending &&
            workspace.focus()->terminal->id() == 6, "A replacement session discards stale pane state");
    still::Workspace destination;
    destination.add(pane(7));
    workspace.rename(L"Build output");
    const auto* remaining = workspace.tabs().front().focus;
    const auto* moved = workspace.focus();
    require(workspace.transferActiveTo(destination) && workspace.focus() == remaining &&
            destination.focus() == moved && destination.tabs().back().label() == L"Build output" &&
            destination.lastTab() == 0 && destination.focus()->terminal.id() == 6,
            "Moving a renamed tab preserves its binding and selects a surviving source tab");
    require(destination.transferActiveTo(workspace) && workspace.focus() == moved &&
            destination.focus()->terminal.id() == 7 && workspace.lastTab() == 0,
            "Moving a tab back restores the destination focus and previous tab");
    workspace.removeTab(1);
    workspace.removeTab(0);
    require(workspace.tabs().empty() && !workspace.focus() && !workspace.active(),
            "Removing the last tab leaves an empty workspace");
}

void testTerminalEvents() {
    ProgramStatus status;
    GhosttyTerminalProgressReport progress{};
    progress.state = GHOSTTY_TERMINAL_PROGRESS_STATE_PAUSE;
    require(status.updateProgress(progress) && status.progress() == TerminalProgress{TerminalProgress::Paused, 10} &&
            !status.updateProgress(progress), "Paused progress has a visible minimum and coalesces identical reports");
    GhosttyTerminalSemanticPrompt command{};
    command.kind = GHOSTTY_SEMANTIC_PROMPT_OUTPUT_START;
    require(status.updateCommand(command) && !status.updateCommand(command) && status.takeChanged() &&
            status.summary(false).label == L"Command running", "Command state produces one wakeup per transition");
    require(status.reset() && status.summary(false).label.empty(), "Reset clears command state");
    TerminalNotifications notices;
    require(notices.ring() && !notices.ring() && notices.takeBell() && !notices.takeBell(),
            "Bell delivery coalesces until consumed");
    for (int i = 0; i < 18; ++i) notices.publish({std::to_wstring(i), {}});
    const auto batch = notices.takeDesktopNotifications();
    require(batch.size() == 16 && batch.front().title == L"2" && notices.takeDesktopNotifications().empty(),
            "Desktop notifications drop the oldest entry at capacity");
}

void testClipboardProtocol() {
    ClipboardProtocol protocol;
    unsigned denied = 0;
    auto deny = [&](std::wstring_view) { ++denied; };
    require(!protocol.request(ClipboardPolicy::Ask, false, deny) && denied == 1,
            "Unfocused clipboard prompts return an empty reply");
    require(protocol.request(ClipboardPolicy::Ask, true, deny) &&
            !protocol.request(ClipboardPolicy::Ask, true, deny), "Only one read may be outstanding");
    protocol.queueWrite(L"pending", ClipboardPolicy::Ask);
    protocol.blur([&] { ++denied; });
    require(denied == 2 && !protocol.takeRead() && !protocol.takeWrite(), "Blur revokes pending clipboard prompts");
    protocol.complete([&] { ++denied; });
    require(denied == 2, "A cancelled clipboard request cannot reply twice");
}
