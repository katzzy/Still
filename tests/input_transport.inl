void testFinishedDownload(HWND window, const Config& config) {
    std::wstring module(32768, L'\0');
    const auto size = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    require(size && size < module.size(), "Resolve download probe executable");
    module.resize(size);
    LaunchProfile profile{L"Download probe", module, L"--download-probe", config.directory};
    Terminal probe(window, 587, config, config.directory, std::nullopt, &profile);
    probe.setVisible(false);
    probe.start();
    waitUntil([&] { return probe.finished(); }, "The background download probe exits");
    require(probe.status() == L"Download probe exited (0).", "The child exits right after writing its download");
    MSG update{};
    while (PeekMessageW(&update, window, SessionUpdate, SessionUpdate, PM_REMOVE)) {}
    probe.acknowledge();
    probe.notifyPendingDownload();
    require(PeekMessageW(&update, window, SessionUpdate, SessionUpdate, PM_REMOVE) && update.wParam == probe.id(),
            "Selecting the finished session republishes its pending download");
    const auto item = probe.takeDownload();
    require(item && item->bytes == std::vector<uint8_t>{'A'} && !probe.takeDownload(),
            "The finished session can deliver its download exactly once");
}

void testInputInterrupt(HWND window, const Config& config, const std::filesystem::path& scratch) {
    std::wstring module(32768, L'\0');
    const auto size = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    require(size && size < module.size(), "Resolve input probe executable");
    module.resize(size);
    LaunchProfile profile{L"Slow input probe", module, L"--input-probe", scratch.wstring(),
                          {{L"STILL_PROBE_PROFILE", L"active"}, {L"STILL_PROBE_VT", L"interrupt"}}};
    Terminal probe(window, 92, config, profile.directory, std::nullopt, &profile);
    probe.start();
    waitUntil([&] { return probe.finished() || screen(probe).find(L"STILL_INPUT_READY") != std::wstring::npos; },
              "Slow reader enables bracketed paste");
    require(!probe.finished(), "Slow input probe starts successfully");
    const std::wstring text(4 * 1024 * 1024, L'x');
    require(probe.paste(text, false) == PasteResult::Queued, "Queue a large paste for the slow reader");
    waitUntil([&] { return probe.finished() || screen(probe).find(L"STILL_PASTE_OPEN") != std::wstring::npos; },
              "Slow reader receives the opening bracketed-paste marker and pauses");
    require(!probe.finished(), "Slow input probe is still waiting at the paste gate");
    require(probe.key(GHOSTTY_KEY_C, GHOSTTY_MODS_CTRL, GHOSTTY_KEY_ACTION_PRESS) == PasteResult::Queued &&
            probe.commitText(narrow(ProbeEnd)) == PasteResult::Queued, "Queue the interrupt and later input");
    const auto gate = scratch / L"input-read-ready";
    require(static_cast<bool>(std::ofstream(gate)), "Release the slow reader");
    try {
        waitUntil([&] { return probe.finished(); }, "The interrupted child receives the following input");
    } catch (...) {
        std::cerr << "Slow input probe still active with " << TerminalTestAccess::pendingInputBytes(probe)
                  << " bytes queued or in flight.\n" << narrow(screen(probe)) << std::endl;
        throw;
    }
    require(probe.status() == L"Slow input probe exited (0)." && !TerminalTestAccess::pendingInputBytes(probe),
            "Child exit releases all queued and in-flight bytes");
    std::ifstream events(scratch / L"input-events.txt");
    std::string received;
    unsigned keyCode, keys, character, down, repeat;
    while (events >> keyCode >> keys >> character >> down >> repeat) {
        if (down && character && character < 128) received.append(repeat, static_cast<char>(character));
    }
    const auto begin = received.find("\x1b[200~");
    const auto ctrlC = received.find('\x03');
    require(begin != received.npos && ctrlC != received.npos && begin < ctrlC &&
            std::string_view(received).substr(begin, ctrlC - begin).ends_with("\x1b[201~") &&
            std::ranges::count(received, 'x') < std::ssize(text),
            "The slow child receives the closing paste marker and Ctrl+C before the original payload ends");
}

void testKittyPasteTransport(HWND window, const Config& config, const std::filesystem::path& scratch) {
    std::wstring executable(32768, L'\0');
    const auto size = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    require(size && size < executable.size(), "Resolve the Kitty paste probe executable");
    executable.resize(size);
    const LaunchProfile profile{L"Kitty paste probe", std::move(executable),
                                L"--kitty-paste-probe", scratch.wstring()};
    Terminal probe(window, 93, config, profile.directory, std::nullopt, &profile);
    probe.focus(true);
    probe.start();
    waitUntil([&] { return probe.finished() || screen(probe).find(L"STILL_KITTY_PASTE_READY") != std::wstring::npos; },
              "The ConPTY child enables Kitty paste events");
    require(!probe.finished() && probe.usesKittyPasteEvents(), "ConPTY forwards the Kitty paste mode change");
    still::ClipboardReadRequest request;
    request.result = still::ClipboardRead::Success;
    request.text = L"中文";
    request.sequence = GetClipboardSequenceNumber();
    require(probe.pasteClipboard(request) == PasteResult::Queued, "Queue the paste event for the ConPTY child");
    waitUntil([&] { return probe.finished(); }, "The ConPTY child requests and receives its paste data");
    if (probe.status() != L"Kitty paste probe exited (0).") std::cerr << narrow(probe.status()) << '\n';
    require(probe.status() == L"Kitty paste probe exited (0).",
            "The ConPTY child receives the authorized Unicode clipboard reply");
}

void testInputProbes(HWND window, const Config& config, const std::filesystem::path& scratch) {
    for (const auto* mode : {L"on", L"off", L"kitty", L"vt-fallback"}) {
        std::wstring module(32768, L'\0');
        const auto size = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
        require(size && size < module.size(), "Resolve input probe executable");
        module.resize(size);
        LaunchProfile profile{L"Input probe", module, L"--input-probe", scratch.wstring(),
                              {{L"STILL_PROBE_PROFILE", L"active"}, {L"STILL_PROBE_VT", mode}}};
        const bool nativeProbe = std::wstring_view(mode) == L"off";
        profile.clipboardWrite = ClipboardPolicy::Allow;
        profile.clipboardRead = nativeProbe ? ClipboardPolicy::Deny : ClipboardPolicy::Allow;
        auto tui = config;
        tui.shortcutStyle = still::builtinKeymap(L"tui");
        Terminal probe(window, 8, tui, profile.directory, std::nullopt, &profile);
        TerminalTestAccess::setClipboardReadFixture(probe, L"中文");
        probe.focus(true);
        require(probe.title() == profile.name, "Custom session displays its profile name");
        probe.start();
        waitUntil([&] { return probe.finished() || screen(probe).find(L"STILL_INPUT_READY") != std::wstring::npos; },
                  "Native raw-input probe starts with the profile arguments, directory and environment");
        if (probe.finished()) std::cerr << narrow(probe.status()) << '\n';
        require(!probe.finished(), "Native raw-input probe remains ready to receive keys");
        const auto write = probe.takeClipboardWrite();
        require(write && write->text == L"中文", "ConPTY forwards OSC 52 writes");
        require(probe.frame().images().size() == 1 &&
                probe.frame().images().front().pixels->bgra == std::vector<uint8_t>{0, 0, 255, 255},
                "ConPTY forwards Kitty graphics with decoded RGB pixels");
        waitUntil([&] { return screen(probe).find(L"中e\u0301👩\u200d💻!") != std::wstring::npos; },
                  "ConPTY preserves native Unicode output and adjacent grapheme boundaries");
        const auto& readyCell = probe.frame().rows.at(0).at(0);
        require(readyCell.foreground == 0x0c2238 && readyCell.background == 0x4e5a0c,
                "ConPTY preserves 24-bit TUI foreground and background");
        if (std::wstring_view(mode) == L"vt-fallback") TerminalTestAccess::output(probe, "\x1b[?9001l");
        probe.key(GHOSTTY_KEY_A, 0, GHOSTTY_KEY_ACTION_PRESS, "a");
        key(probe, GHOSTTY_KEY_ENTER);
        const auto probeKey = [&](GhosttyKey physical, GhosttyMods mods) {
            key(probe, physical, mods);
            if (nativeProbe) {
                probe.key(physical, mods, GHOSTTY_KEY_ACTION_REPEAT);
                probe.key(physical, mods, GHOSTTY_KEY_ACTION_RELEASE);
            }
        };
        probeKey(GHOSTTY_KEY_ENTER, GHOSTTY_MODS_SHIFT);
        probeKey(GHOSTTY_KEY_ENTER, GHOSTTY_MODS_CTRL);
        probeKey(GHOSTTY_KEY_NUMPAD_ENTER, GHOSTTY_MODS_SHIFT);
        probeKey(GHOSTTY_KEY_TAB, GHOSTTY_MODS_SHIFT);
        probeKey(GHOSTTY_KEY_ESCAPE, 0);
        require(probe.commitText(narrow(L"中文")) == PasteResult::Queued, "Queue committed text");
        constexpr std::wstring_view pasted = L"p\r\n\r\nq\r\n";
        require(probe.paste(pasted, false) == PasteResult::NeedsConfirmation, "Multiline paste is reviewed");
        require(probe.paste(pasted, true) == PasteResult::Queued, "Queue confirmed multiline input");
        probeKey(GHOSTTY_KEY_V, GHOSTTY_MODS_CTRL | GHOSTTY_MODS_ALT);
        if (std::wstring_view(mode) == L"on") {
            require(probe.mouse(GHOSTTY_MOUSE_ACTION_PRESS, GHOSTTY_MOUSE_BUTTON_LEFT, 0, 4, 4, true) &&
                    probe.mouse(GHOSTTY_MOUSE_ACTION_MOTION, GHOSTTY_MOUSE_BUTTON_LEFT, 0, 12, 4, true) &&
                    probe.mouse(GHOSTTY_MOUSE_ACTION_RELEASE, GHOSTTY_MOUSE_BUTTON_LEFT, 0, 20, 4, false),
                    "ConPTY probe enables application mouse reporting");
        }
        require(probe.paste(ProbeEnd, false) == PasteResult::Queued, "Queue the probe completion marker");
        waitUntil([&] { return probe.finished(); }, "Native input probe receives its final key");
        require(probe.status() == L"Input probe exited (0).", "Input probe wrote its console events");
        std::ifstream events(scratch / L"input-events.txt");
        std::wstring received;
        std::string record;
        struct KeyCounts {
            unsigned presses = 0, releases = 0;
            void record(unsigned down, unsigned repeat) { (down ? presses : releases) += repeat; }
            bool complete() const { return presses >= 2 && releases >= 1; }
        } ctrlEnter, shiftEnter, keypadEnter, shiftTab, escape, imagePaste;
        for (unsigned vk, mods, character, down, repeat; events >> vk >> mods >> character >> down >> repeat;) {
            record += std::to_string(vk) + "/" + std::to_string(mods) + "/" + std::to_string(character) +
                      (down ? "↓ " : "↑ ");
            if (vk == VK_RETURN && character == L'\n' && (mods & LEFT_CTRL_PRESSED)) ctrlEnter.record(down, repeat);
            if (vk == VK_RETURN && character == L'\r' && (mods & SHIFT_PRESSED))
                (mods & ENHANCED_KEY ? keypadEnter : shiftEnter).record(down, repeat);
            if (vk == VK_TAB && (mods & SHIFT_PRESSED)) shiftTab.record(down, repeat);
            if (vk == VK_ESCAPE && character == 27) escape.record(down, repeat);
            if (vk == 'V' && !character && (mods & LEFT_CTRL_PRESSED) && (mods & LEFT_ALT_PRESSED))
                imagePaste.record(down, repeat);
            if (!down) continue;
            if (character) received.push_back(static_cast<wchar_t>(character));
        }
        constexpr std::wstring_view graphicsReply = L"\x1b_Gi=125;OK\x1b\\";
        constexpr std::wstring_view clipboardReply = L"\x1b]52;c;5Lit5paH\x07";
        if (const auto reply = received.find(clipboardReply); reply != received.npos)
            received.erase(reply, clipboardReply.size());
        else if (std::wstring_view(mode) == L"on")
            require(false, "ConPTY forwards the OSC 52 read response to the requesting child");
        if (const auto reply = received.find(graphicsReply); reply != received.npos)
            received.erase(reply, graphicsReply.size());
        else if (std::wstring_view(mode) == L"on")
            require(false, "ConPTY forwards the Kitty graphics query response in VT input mode");
        std::cerr << "ConPTY input events (VK/modifiers/UTF-16): " << record << '\n';
        if (nativeProbe)
            require(received.starts_with(L"a\r\r") && ctrlEnter.complete() && shiftEnter.complete() &&
                    keypadEnter.complete() && shiftTab.complete() && escape.complete() && imagePaste.complete(),
                    "ReadConsoleInput preserves modifiers, keypad identity, Escape and the image paste chord");
        else require(received.starts_with(L"a\r"), "The child receives ordinary text followed by Enter");
        if (std::wstring_view(mode) == L"on")
            require(received.find(L"\x1b[Z") != received.npos &&
                    received.find(L"\x1b[<0;1;1M\x1b[<32;2;1M\x1b[<0;3;1m") != received.npos,
                    "VT input receives standard back-tab and the full SGR drag sequence");
        if (std::wstring_view(mode) == L"kitty")
            require(received.find(L"\x1b[13;5u") != received.npos &&
                    received.find(L"\x1b[9;2u") != received.npos &&
                    received.find(L"\x1b[27u") != received.npos,
                    "Kitty negotiation preserves modified Enter, Shift+Tab and Escape in the child stream");
        if (std::wstring_view(mode) == L"vt-fallback")
            require(received.find(L"\x1b[Z\x1b") != received.npos && !ctrlEnter.presses && !shiftEnter.presses,
                    "Resetting mode 9001 sends normal VT keys without native key records");
        if (std::wstring_view(mode) != L"off")
            require(received.find(L"\x1b[200~p\n\nq\n\x1b[201~") != received.npos,
                    "VT paste retains its boundaries, blank line and final newline");
        require(received.find(L"中文") != received.npos, "Native input receives committed Chinese text");
        const auto first = received.find(L'p');
        const auto last = received.find(L'q', first);
        require(first != received.npos && last != received.npos && last - first == 3 &&
                (received[first + 1] == L'\r' || received[first + 1] == L'\n') &&
                received[first + 2] == received[first + 1] && last + 1 < received.size() &&
                received[last + 1] == received[first + 1], "Native paste preserves blank and final lines");
    }
    for (const auto shell : {Shell::Cmd, Shell::PowerShell, Shell::PowerShell7}) {
        std::optional<std::wstring> executable;
        if (shell == Shell::PowerShell7) {
            executable = testPowerShell7(config);
            if (executable->empty()) continue;
        }
        Config nativeConfig = config;
        nativeConfig.shell = shell;
        Terminal native(window, 9, nativeConfig, config.directory, shell, nullptr, std::move(executable));
        require(native.title() == shellName(shell), "The new session displays its shell name");
        native.resize(132, 24, 8, 16);
        std::cerr << "Starting native shell: " << narrow(shellName(shell)) << std::endl;
        native.start();
        const auto directoryTail = L"100% " + std::to_wstring(GetCurrentProcessId());
        waitForShellPrompt(native, shell, [&] { return screen(native).find(directoryTail) != std::wstring::npos; },
                           "Native shell prompt appears in the starting directory");
        require(!native.finished(), "Native shell stays running after startup");
        if (shell == Shell::Cmd) command(native, L"echo STILL_CMD_^OK %KITTY_WINDOW_ID%");
        else if (shell == Shell::PowerShell7)
            command(native, L"'STILL_PWSH_' + $PSVersionTable.PSVersion.Major + ' ' + $env:KITTY_WINDOW_ID");
        else command(native, L"'STILL_' + 'POWERSHELL_OK ' + $env:KITTY_WINDOW_ID");
        const std::wstring_view marker = shell == Shell::Cmd ? L"STILL_CMD_OK 0" :
            shell == Shell::PowerShell7 ? L"STILL_PWSH_7 0" : L"STILL_POWERSHELL_OK 0";
        waitUntil([&] { return screen(native).find(marker) != std::wstring::npos; },
                  "Native shell receives the preview setting through ConPTY");
        const unsigned exitCode = shell == Shell::Cmd ? 259u : 7u;
        command(native, L"exit " + std::to_wstring(exitCode));
        waitUntil([&] { return native.finished(); }, "Native shell exits cleanly");
        require(native.status() == std::wstring(shellName(shell)) + L" exited (" + std::to_wstring(exitCode) + L").",
                "The native session reports the shell name and exit code");
    }
    Terminal stopped(window, 93, config, config.directory, Shell::Cmd);
    stopped.start();
    waitUntil([&] { return stopped.status().empty(); }, "The session starts before cancellation");
    stopped.stop();
    waitUntil([&] { return stopped.finished(); }, "The cancelled shell finishes");
    require(stopped.status().ends_with(L" session stopped."), "Cancellation has an explicit status");
    require(!stopped.needsCloseConfirmation(ConfirmCloseSurface::Always), "A finished session can close immediately");
}
