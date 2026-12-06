#include "terminal.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <chrono>
#include <cstdio>

struct TerminalTestAccess {
    static void output(Terminal& terminal, std::string_view text) {
        terminal.consumeOutput(reinterpret_cast<const uint8_t*>(text.data()), text.size());
    }
    static void failFrame(Terminal& terminal) { terminal.failNextFrame_ = true; }
    static void failResize(Terminal& terminal) { terminal.failNextResize_ = true; }
    static void failRead(Terminal& terminal) { terminal.failNextRead_ = true; }
    static void useRcFile(Terminal& terminal, const std::filesystem::path& path) {
        terminal.smokeRcPath_ = path.generic_wstring();
    }
    static void holdOutputWriter(Terminal& terminal) { terminal.holdOutputWriter_ = true; }
    static void expireHoldWithFailure(Terminal& terminal) {
        terminal.holdDeadline_ = GetTickCount64();
        terminal.failNextHoldRelease_ = true;
    }
    static const auto& input(Terminal& terminal) { return terminal.input_; }
    static bool resizeGrid(Terminal& terminal, uint16_t columns, uint16_t rows) {
        return terminal.resizeGrid({columns, rows, 8, 16});
    }
};

namespace {
constexpr std::wstring_view ProbeEnd = L"STILL-INPUT-PROBE-END";

class SmokeDeadline {
    std::mutex mutex_;
    std::condition_variable_any wake_;
    std::jthread worker_{[this](std::stop_token stop) {
        std::unique_lock lock(mutex_);
        wake_.wait_for(lock, stop, std::chrono::seconds(38), [] { return false; });
        if (stop.stop_requested()) return;
        std::fputs("Git Bash smoke watchdog expired. See the last checkpoint above.\n", stderr);
        std::fflush(stderr);
        TerminateProcess(GetCurrentProcess(), ERROR_TIMEOUT);
    }};
};

void require(bool condition, const char* reason) {
    if (!condition) {
        std::cerr << "Failed: " << reason << std::endl;
        throw std::runtime_error(reason);
    }
}

template <typename Predicate> void waitUntil(Predicate condition, const char* reason) {
    std::cerr << "Checking: " << reason << std::endl;
    const auto deadline = GetTickCount64() + 6000;
    do {
        if (condition()) return;
        Sleep(20);
    } while (GetTickCount64() < deadline);
    require(false, reason);
}

std::wstring screen(Terminal& term) {
    std::wstring text;
    for (const auto& row : term.frame().rows) {
        for (const auto& cell : row) {
            if (cell.width && cell.text.empty()) text += L' ';
            else text += cell.text;
        }
        text += L'\n';
    }
    return text;
}

void key(Terminal& term, GhosttyKey key, GhosttyMods mods = 0) {
    term.key(key, mods, GHOSTTY_KEY_ACTION_PRESS);
}

void command(Terminal& term, std::wstring_view text) {
    require(term.paste(text, false) == PasteResult::Queued, "Safe command paste");
    key(term, GHOSTTY_KEY_ENTER);
}

int runInputProbe() {
    const auto input = GetStdHandle(STD_INPUT_HANDLE);
    const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
    const auto requested = environment(L"STILL_PROBE_VT");
    const DWORD mode = requested == L"off" ? 0 : ENABLE_VIRTUAL_TERMINAL_INPUT;
    if (!SetConsoleMode(input, ENABLE_EXTENDED_FLAGS | mode) ||
        !SetConsoleMode(output, ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) return 2;
    std::ofstream events(std::filesystem::path(L"input-events.txt"));
    if (!events || environment(L"STILL_PROBE_PROFILE") != L"active") return 3;
    constexpr char ready[] = "\x1b[?2004h\x1b]52;c;5Lit5paH\x07STILL_INPUT_READY\r\n";
    DWORD count = 0;
    constexpr char kitty[] = "\x1b[>1u";
    if (requested == L"kitty" && !WriteFile(output, kitty, sizeof(kitty) - 1, &count, nullptr)) return 4;
    if (!WriteFile(output, ready, sizeof(ready) - 1, &count, nullptr)) return 4;
    size_t matched = 0;
    for (INPUT_RECORD record{}; ReadConsoleInputW(input, &record, 1, &count);) {
        if (!count || record.EventType != KEY_EVENT) continue;
        const auto& key = record.Event.KeyEvent;
        if (!key.bKeyDown) {
            events << key.wVirtualKeyCode << ' ' << key.dwControlKeyState << ' '
                   << static_cast<unsigned>(key.uChar.UnicodeChar) << " 0 " << key.wRepeatCount << '\n';
            continue;
        }
        const auto character = key.uChar.UnicodeChar;
        if (character == ProbeEnd[matched]) {
            if (++matched == ProbeEnd.size()) return events.good() ? 0 : 5;
        } else if (character) {
            matched = character == ProbeEnd.front() ? 1 : 0;
        }
        events << key.wVirtualKeyCode << ' ' << key.dwControlKeyState << ' '
               << static_cast<unsigned>(key.uChar.UnicodeChar) << " 1 " << key.wRepeatCount << '\n';
    }
    return 6;
}

void checkInstalledCodex(HWND window, const Config& config, const std::filesystem::path& home) {
    const auto executable = environment(L"STILL_TEST_CODEX");
    if (executable.empty()) return;
    std::filesystem::create_directory(home);
    std::ofstream(home / L"config.toml") << "check_for_update_on_startup = false\n";
    for (const auto* options : {L"--no-daemon", L"--no-daemon --no-alt-screen"}) {
        const LaunchProfile profile{L"Codex", executable, options, config.directory,
                                    {{L"CODEX_HOME", home.wstring()}, {L"OPENAI_API_KEY", L""}}};
        auto tui = config;
        tui.shortcutStyle = ShortcutStyle::Tui;
        Terminal codex(window, 15, tui, profile.directory, std::nullopt, &profile);
        codex.start();
        const auto hasMenu = [&] {
            const auto text = screen(codex);
            return text.find(L"Sign in with ChatGPT") != text.npos ||
                   text.find(L"Use your own API key") != text.npos;
        };
        waitUntil([&] { return hasMenu() || codex.finished(); }, "Installed Codex draws its sign-in screen through Still's ConPTY");
        require(!codex.finished(), "Installed Codex stays open for keyboard input");
        try {
            constexpr uint16_t widths[]{132, 68, 108, 80};
            for (const auto width : widths) {
                codex.resize(width, 30, 8, 16);
                waitUntil([&] {
                    const auto& rows = codex.frame().rows;
                    return rows.size() == 30 && rows.front().size() == width && hasMenu();
                }, "Installed Codex redraws after a live grid resize");
                require(!codex.finished(), "Resizing keeps the Codex process alive");
            }
            ULONGLONG nextPress = GetTickCount64() + 250;
            waitUntil([&] {
                if (codex.finished()) return true;
                const auto now = GetTickCount64();
                if (now >= nextPress) {
                    // Codex may flush input just after drawing the first menu frame.
                    codex.key(GHOSTTY_KEY_Q, 0, GHOSTTY_KEY_ACTION_PRESS, "q");
                    codex.key(GHOSTTY_KEY_Q, 0, GHOSTTY_KEY_ACTION_RELEASE);
                    nextPress = now + 250;
                }
                return false;
            }, "The Codex sign-in menu responds to its quit shortcut");
        } catch (...) {
            codex.stop();
            waitUntil([&] { return codex.finished(); }, "The Codex fixture shuts down");
            throw;
        }
    }
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && std::wstring_view(argv[1]) == L"--input-probe") return runInputProbe();
    SmokeDeadline deadline;
    auto scratch = std::filesystem::current_path() / (L"smoke 空格 & 100% " + std::to_wstring(GetCurrentProcessId()));
    const auto invalidImage = scratch / L"invalid-bash.exe";
    const auto shellRc = scratch / L"smoke.bashrc";
    const auto gridReport = scratch / L"smoke-grid.txt";
    bool ownsScratch = false;
    HWND window = nullptr;
    int result = 0;
    try {
        require(checkVt(), "Verified libghostty-vt features");
        ownsScratch = std::filesystem::create_directory(scratch);
        require(ownsScratch, "Create the smoke fixture directory");
        {
            std::ofstream rc(shellRc, std::ios::binary);
            rc << "export PATH=/usr/bin:/ucrt64/bin:/mingw64/bin:\"$PATH\"\n"
                  "export LC_ALL=C.UTF-8\nset -o emacs\nPS1='STILL-SMOKE> '\n";
            rc.close();
            require(static_cast<bool>(rc), "Write controlled Git Bash startup file");
        }
        constexpr wchar_t prefix[] = L"\"C:\\Program Files\\Still Terminal\\Still.exe\" --working-directory \"";
        std::wstring launchError;
        const auto parse = [&](const std::wstring& command) { return parseLaunchOptions(command.c_str(), launchError); };
        const auto explorer = parse(prefix + scratch.wstring() + L"\\.\"");
        require(explorer && explorer->directory == scratch.wstring(), "Quoted Explorer folder command");
        const auto root = scratch.root_path().wstring();
        const auto drive = parse(prefix + root + L"\\.\"");
        require(drive && drive->directory == root, "Explorer command at drive root");
        const auto defaults = parse(L"Still.exe");
        require(defaults && defaults->directory.empty() && !defaults->shell && defaults->profile.empty(),
                "Default launch options");
        const auto help = parse(L"Still.exe --help");
        require(help && help->help, "Help option");
        const auto shellLaunch = parse(L"Still.exe --shell CMD --working-directory .");
        const auto profileLaunch = parse(prefix + scratch.wstring() + L"\\.\" --profile \"开发 Shell\"");
        require(shellLaunch && shellLaunch->shell == Shell::Cmd && !shellLaunch->directory.empty() &&
                profileLaunch && profileLaunch->profile == L"开发 Shell" && profileLaunch->directory == scratch.wstring(),
                "Shell and quoted profile options combine with working directory in either order");
        require(!parse(L"Still.exe --working-directory") && !parse(L"Still.exe --profile \"\""),
                "Missing option values");
        require(!parse(L"Still.exe --shell unknown") && !parse(L"Still.exe --unknown") &&
                !parse(L"Still.exe --shell cmd --profile work") && !parse(L"Still.exe --shell cmd --shell bash") &&
                !parse(L"Still.exe --working-directory . --working-directory ."),
                "Unknown and conflicting launch options");
        require(!parse(prefix + (scratch / L"missing").wstring() + L"\""),
                "Nonexistent startup directory");
        Config config;
        config.shell = Shell::Bash;
        config.directory = explorer->directory;
        config.bash = environment(L"STILL_TEST_BASH");
        const auto inheritedTerminal = environment(L"WT_SESSION");
        SetEnvironmentVariableW(L"WT_SESSION", L"parent-terminal-fixture");
        const auto childEnvironment = shellEnvironment(Shell::Cmd);
        SetEnvironmentVariableW(L"WT_SESSION", inheritedTerminal.empty() ? nullptr : inheritedTerminal.c_str());
        bool ownIdentity = false, leakedIdentity = false;
        for (auto* item = childEnvironment.data(); *item; item += std::wcslen(item) + 1) {
            const std::wstring_view setting(item);
            ownIdentity |= setting == L"TERM_PROGRAM=Still";
            leakedIdentity |= _wcsnicmp(item, L"WT_SESSION=", 11) == 0;
        }
        require(ownIdentity && !leakedIdentity, "A new session advertises Still instead of the parent terminal");
        window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        require(window != nullptr, "Win32 session message sink");
        checkInstalledCodex(window, config, scratch / L"codex-home");
        for (const auto* mode : {L"on", L"off", L"kitty", L"vt-fallback"}) {
            std::wstring module(32768, L'\0');
            const auto size = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
            require(size && size < module.size(), "Resolve input probe executable");
            module.resize(size);
            LaunchProfile profile{L"Input probe", module, L"--input-probe", scratch.wstring(),
                                  {{L"STILL_PROBE_PROFILE", L"active"}, {L"STILL_PROBE_VT", mode}}};
            const bool nativeProbe = std::wstring_view(mode) == L"off";
            profile.shiftEnterAsCtrlJ = !nativeProbe;
            profile.clipboardWrite = true;
            if (std::wstring_view(mode) == L"vt-fallback") profile.keyboardMode = KeyboardMode::Vt;
            auto tui = config;
            tui.shortcutStyle = ShortcutStyle::Tui;
            Terminal probe(window, 8, tui, profile.directory, std::nullopt, &profile);
            probe.focus(true);
            require(probe.title() == profile.name, "Custom session displays its profile name");
            probe.start();
            waitUntil([&] { return probe.finished() || screen(probe).find(L"STILL_INPUT_READY") != std::wstring::npos; },
                      "Native raw-input probe starts with the profile arguments, directory and environment");
            if (probe.finished()) std::cerr << narrow(probe.status()) << '\n';
            require(!probe.finished(), "Native raw-input probe remains ready to receive keys");
            std::cerr << "Native OSC 52 forwarded: " << (probe.takeClipboardWrite() == L"中文") << '\n';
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
            } ctrlEnter, shiftEnter, keypadEnter, shiftTab, escape;
            for (unsigned vk, mods, character, down, repeat; events >> vk >> mods >> character >> down >> repeat;) {
                record += std::to_string(vk) + "/" + std::to_string(mods) + "/" + std::to_string(character) +
                          (down ? "↓ " : "↑ ");
                if (vk == VK_RETURN && character == L'\r' && (mods & LEFT_CTRL_PRESSED)) ctrlEnter.record(down, repeat);
                if (vk == VK_RETURN && character == L'\r' && (mods & SHIFT_PRESSED))
                    (mods & ENHANCED_KEY ? keypadEnter : shiftEnter).record(down, repeat);
                if (vk == VK_TAB && (mods & SHIFT_PRESSED)) shiftTab.record(down, repeat);
                if (vk == VK_ESCAPE && character == 27) escape.record(down, repeat);
                if (!down) continue;
                if (character) received.push_back(static_cast<wchar_t>(character));
            }
            std::cerr << "ConPTY input events (VK/modifiers/UTF-16): " << record << '\n';
            if (nativeProbe)
                require(received.starts_with(L"a\r\r") && ctrlEnter.complete() && shiftEnter.complete() &&
                        keypadEnter.complete() && shiftTab.complete() && escape.complete(),
                        "ReadConsoleInput receives Win32 modifiers, keypad identity, Escape, repeat and release");
            else require(received.starts_with(L"a\r\n"), "The configured Shift+Enter mapping sends LF after normal Enter");
            if (std::wstring_view(mode) == L"on")
                require(received.find(L"\x1b[Z") != received.npos, "VT input receives standard back-tab");
            if (std::wstring_view(mode) == L"kitty")
                require(received.find(L"\x1b[13;5u") != received.npos &&
                        received.find(L"\x1b[9;2u") != received.npos &&
                        received.find(L"\x1b[27u") != received.npos,
                        "Kitty negotiation preserves modified Enter, Shift+Tab and Escape in the child stream");
            if (std::wstring_view(mode) == L"vt-fallback")
                require(received.starts_with(L"a\r\n\x1b[Z\x1b") && !ctrlEnter.presses && !shiftEnter.presses,
                        "VT fallback preserves configured LF, back-tab and Escape without submitting modified Enter");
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
            if (shell == Shell::PowerShell7 && shellPath(shell, config).empty()) continue;
            Config nativeConfig = config;
            nativeConfig.shell = shell;
            Terminal native(window, 9, nativeConfig, config.directory);
            require(native.title() == shellName(shell), "The new session displays its shell name");
            native.resize(132, 24, 8, 16);
            native.start();
            const auto directoryTail = L"100% " + std::to_wstring(GetCurrentProcessId());
            try {
                waitUntil([&] { return screen(native).find(directoryTail) != std::wstring::npos; },
                          "Native shell prompt appears in the starting directory");
            } catch (...) {
                std::cerr << narrow(native.status()) << '\n' << narrow(screen(native)) << std::endl;
                throw;
            }
            if (shell == Shell::Cmd) command(native, L"echo STILL_CMD_^OK");
            else if (shell == Shell::PowerShell7) command(native, L"'STILL_PWSH_' + $PSVersionTable.PSVersion.Major");
            else command(native, L"'STILL_' + 'POWERSHELL_OK'");
            const std::wstring_view marker = shell == Shell::Cmd ? L"STILL_CMD_OK" :
                shell == Shell::PowerShell7 ? L"STILL_PWSH_7" : L"STILL_POWERSHELL_OK";
            waitUntil([&] { return screen(native).find(marker) != std::wstring::npos; },
                      "Native shell executes a command through ConPTY");
            command(native, L"exit 7");
            waitUntil([&] { return native.finished(); }, "Native shell exits cleanly");
            require(native.status() == std::wstring(shellName(shell)) + L" exited (7).",
                    "The native session reports the shell name and exit code");
        }
        {
            Terminal reflow(window, 7, config, config.directory);
            require(TerminalTestAccess::resizeGrid(reflow, 40, 3), "Create a small ConPTY-style renderer grid");
            TerminalTestAccess::output(reflow, "History A\r\nHistory B\r\nHEAD\r\nCENTER\r\nFOOT");
            require(screen(reflow).starts_with(L"HEAD"), "Initial viewport begins below its history");
            require(TerminalTestAccess::resizeGrid(reflow, 40, 6), "Grow the renderer grid");
            const auto previousRows = reflow.frame().rowStates;
            TerminalTestAccess::output(reflow, "\x1b[2;1H\x1b[2KUPDATE");
            const auto& updated = reflow.frame();
            const auto& rows = updated.rows;
            require(rows[0][0].text == L"H" && rows[1][0].text == L"U" && rows[2][0].text == L"F" &&
                    screen(reflow).find(L"History") == std::wstring::npos,
                    "A partial ConPTY repaint after growing keeps its rows aligned");
            require(previousRows.size() == 6 && updated.rowStates.size() == 6 &&
                    previousRows[0].revision == updated.rowStates[0].revision &&
                    previousRows[1].revision != updated.rowStates[1].revision &&
                    previousRows[2].revision == updated.rowStates[2].revision,
                    "Only the changed row advances its render revision");
            reflow.scroll(-6);
            require(screen(reflow).find(L"History A") != std::wstring::npos, "Growing the grid preserves scrollback");
        }
        {
            auto scrollConfig = config;
            scrollConfig.scrollOnInput = false;
            Terminal scroll(window, 7, scrollConfig, config.directory);
            std::string lines;
            for (int line = 0; line < 100; ++line) lines += "line " + std::to_string(line) + "\r\n";
            TerminalTestAccess::output(scroll, lines);
            scroll.scroll(-30);
            const auto reading = screen(scroll);
            require(reading.find(L"line 99") == reading.npos, "Scrolled viewport is in history");
            TerminalTestAccess::output(scroll, "more output\r\n");
            key(scroll, GHOSTTY_KEY_ENTER);
            require(screen(scroll) == reading, "Streaming output and input preserve the reading position");
            TerminalTestAccess::output(scroll, "\x1b[?1049h\x1b[HALTERNATE");
            require(screen(scroll).starts_with(L"ALTERNATE"), "Fullscreen TUI can draw in an alternate screen");
            TerminalTestAccess::output(scroll, "\x1b[?1049l");
            require(screen(scroll).find(L"ALTERNATE") == std::wstring::npos, "Exiting fullscreen restores the main grid");
        }
        {
            Terminal links(window, 7, config, config.directory);
            require(TerminalTestAccess::resizeGrid(links, 24, 4), "Create a grid for link hit testing");
            TerminalTestAccess::output(links, "(https://example.test/path).\r\n"
                "https://\r\nexample.test");
            require(links.webLinkAt(1, 0) == L"https://example.test/path" &&
                    links.webLinkAt(0, 1) == L"https://example.test/path" &&
                    links.webLinkAt(2, 1).empty() && links.webLinkAt(3, 1).empty() &&
                    links.webLinkAt(0, 2).empty() && links.webLinkAt(0, 3).empty(),
                    "Plain web links span soft wraps, exclude punctuation, and stop at hard line breaks");
            TerminalTestAccess::output(links, "\r\n\x1b]8;;https://example.test/target\x1b\\"
                "label\x1b]8;;\x1b\\ \x1b]8;;file:///C:/test\x1b\\http://a\x1b]8;;\x1b\\");
            require(links.webLinkAt(2, 3) == L"https://example.test/target" &&
                    links.webLinkAt(3, 4).empty() && links.webLinkAt(24, 0).empty(),
                    "OSC 8 links resolve to their web target and hit testing stays inside the viewport");
            require(links.webLinkAt(6, 3).empty(), "Non-web OSC 8 targets override printed web URLs");
            require(links.webLinkAt(0, 0) == L"https://example.test/path", "A link can start above the viewport");
            links.scroll(-20);
            require(links.webLinkAt(1, 0) == L"https://example.test/path", "Web links resolve in scrollback");
        }
        {
            LaunchProfile profile;
            profile.name = L"Clipboard probe";
            Terminal denied(window, 11, config, config.directory, std::nullopt, &profile);
            profile.clipboardWrite = true;
            Terminal permitted(window, 12, config, config.directory, std::nullopt, &profile);
            constexpr std::string_view copyRequest = "\x1b]52;c;5Lit5paH\x07";
            denied.focus(true);
            TerminalTestAccess::output(denied, copyRequest);
            TerminalTestAccess::output(permitted, copyRequest);
            require(denied.takeClipboardWrite().empty() && permitted.takeClipboardWrite().empty(),
                    "Clipboard writes require both opt-in and pane focus");
            permitted.focus(true);
            TerminalTestAccess::output(permitted, copyRequest);
            require(permitted.takeClipboardWrite() == L"中文", "OSC 52 decodes Unicode clipboard text");
            TerminalTestAccess::output(permitted, "\x1b]52;c;?\x07");
            require(permitted.takeClipboardWrite().empty(), "OSC 52 clipboard reads do not write to the clipboard");
        }
        {
            Terminal input(window, 13, config, config.directory);
            TerminalTestAccess::output(input, "\x1b[?1049h\x1b[?1007h\x1b[?1h");
            input.wheel(true, GHOSTTY_MODS_SHIFT, 4, 4, false);
            require(TerminalTestAccess::input(input).empty(), "Shift keeps the wheel in terminal scrollback");
            input.wheel(true, 0, 4, 4, false);
            require(TerminalTestAccess::input(input).back() == "\x1bOA",
                    "Alternate scroll sends the application's selected arrow encoding");
            TerminalTestAccess::output(input, "\x1b[?1049l\x1b[?1003h\x1b[?1006h");
            input.mouse(GHOSTTY_MOUSE_ACTION_MOTION, GHOSTTY_MOUSE_BUTTON_UNKNOWN, 0, 4, 4, false);
            input.mouse(GHOSTTY_MOUSE_ACTION_MOTION, GHOSTTY_MOUSE_BUTTON_UNKNOWN, 0, 12, 4, false);
            const auto& queued = TerminalTestAccess::input(input);
            require(queued.size() == 2 && queued.back() == "\x1b[<35;2;1M",
                    "Only the latest adjacent mouse motion stays queued");
            input.mouse(GHOSTTY_MOUSE_ACTION_PRESS, GHOSTTY_MOUSE_BUTTON_LEFT, 0, 12, 4, true);
            input.mouse(GHOSTTY_MOUSE_ACTION_MOTION, GHOSTTY_MOUSE_BUTTON_LEFT, 0, 28, 4, true);
            input.mouse(GHOSTTY_MOUSE_ACTION_RELEASE, GHOSTTY_MOUSE_BUTTON_LEFT, 0, 3000, 4, false);
            require(queued.size() == 5 && queued.back() == "\x1b[<0;80;1m",
                    "A button release outside its pane reaches the edge of the captured grid");
            input.wheel(true, 0, 12, 4, false, true);
            require(queued.back() == "\x1b[<67;2;1M", "Horizontal wheel is reported in the enabled mouse protocol");
            TerminalTestAccess::output(input, "\x1b[>1u");
            key(input, GHOSTTY_KEY_ENTER, GHOSTTY_MODS_CTRL);
            require(queued.back() == "\x1b[13;5u", "Kitty negotiation takes priority over native key records");
            require(input.commitText(narrow(L"中文🔒")) == PasteResult::Queued && queued.back() == narrow(L"中文🔒"),
                    "Committed IME text bypasses physical key encoding even in extended keyboard mode");
        }
        {
            Terminal rendering(window, 5, config, config.directory);
            rendering.focus(true);
            TerminalTestAccess::output(rendering, "\x1b[?1004h");
            rendering.focus(true);
            rendering.focus(false);
            rendering.focus(false);
            const auto& focusReports = TerminalTestAccess::input(rendering);
            require(focusReports.size() == 2 && focusReports.front() == "\x1b[I" && focusReports.back() == "\x1b[O",
                    "Focus reports follow logical transitions and initial mode negotiation");
            TerminalTestAccess::output(rendering, "\x1b=");
            require(rendering.applicationKeypad(), "VT application keypad mode is tracked");
            rendering.key(GHOSTTY_KEY_NUMPAD_1, 0, GHOSTTY_KEY_ACTION_PRESS);
            require(focusReports.back() == "\x1bOq", "Application keypad emits the physical-key escape sequence");
            TerminalTestAccess::output(rendering, "\x1b[?1035h");
            require(!rendering.applicationKeypad(), "Mode 1035 keeps the keypad numeric");
            TerminalTestAccess::output(rendering, "\x1b[?1035l\x1b>");
            require(!rendering.applicationKeypad(), "VT numeric keypad mode is restored");
            rendering.key(GHOSTTY_KEY_NUMPAD_1, GHOSTTY_MODS_NUM_LOCK, GHOSTTY_KEY_ACTION_PRESS, "1");
            require(focusReports.back() == "1", "Numeric keypad still produces translated text");
            TerminalTestAccess::output(rendering, "\x1b[4:2;58;2;4;5;6m中\x1b[0m");
            const auto& first = rendering.frame().rows.at(0).at(0);
            require(first.text == L"中" && first.width == 2 &&
                    first.underline == GHOSTTY_SGR_UNDERLINE_DOUBLE && first.underlineColor == 0x040506,
                    "Double underline keeps its RGB color and two-cell width");
            TerminalTestAccess::output(rendering, "\x1b[HNEW");
            TerminalTestAccess::failFrame(rendering);
            require(rendering.frame().rows.at(0).at(0).text == L"中", "Failed frame preserves the last complete snapshot");
            waitUntil([&] { return screen(rendering).starts_with(L"NEW"); }, "A failed dirty row is retried");
            TerminalTestAccess::output(rendering, "\x1b[?2026h\x1b[HHOLD");
            require(rendering.frameDelay() > 0 && screen(rendering).starts_with(L"NEW"),
                    "Synchronized output retains the previous frame and schedules a deadline");
            waitUntil([&] { return screen(rendering).starts_with(L"HOLD"); }, "An unmatched hold expires");
            TerminalTestAccess::output(rendering, "\x1b[?2026h\x1b[HEARLY\x1b[?2026l");
            require(rendering.frameDelay() == 0 && screen(rendering).starts_with(L"EARLY"),
                    "Explicit release cancels the hold deadline and commits the frame");
            TerminalTestAccess::output(rendering, "\x1b[?2026h\x1b[HRETRY");
            TerminalTestAccess::expireHoldWithFailure(rendering);
            require(screen(rendering).starts_with(L"EARLY") && rendering.frameDelay() > 0,
                    "Failed hold expiry preserves the previous frame and a retry");
            waitUntil([&] { return screen(rendering).starts_with(L"RETRY"); }, "An expired hold retries after release failure");
        }
        {
            Terminal missingFolder(window, 3, config, (scratch / L"removed folder").wstring());
            missingFolder.start();
            waitUntil([&] { return missingFolder.finished(); }, "Unavailable startup directory is reported");
            require(missingFolder.recovery() == RecoveryAction::ChooseFolder, "Invalid folder offers a folder picker");

            {
                std::ofstream invalid(invalidImage);
                require(static_cast<bool>(invalid << "Not a Windows executable.\n"), "Write invalid executable fixture");
            }
            Config brokenBash = config;
            brokenBash.bash = invalidImage.wstring();
            require(shellPath(Shell::Bash, brokenBash) != brokenBash.bash,
                    "A malformed Git Bash candidate is ignored during detection");
            LaunchProfile invalidProfile;
            invalidProfile.name = L"Invalid profile";
            invalidProfile.executable = invalidImage.wstring();
            Terminal invalid(window, 4, config, config.directory, std::nullopt, &invalidProfile);
            invalid.start();
            waitUntil([&] { return invalid.finished(); }, "Invalid executable is reported");
            require(invalid.status() == L"The selected Invalid profile file is not a Windows executable.",
                    "Malformed image is rejected before launching a Windows process");
        }
        {
            Terminal buffered(window, 2, config, config.directory);
            // No writer is running, so queue capacity stays deterministic between pastes.
            constexpr size_t capacity = 8 * 1024 * 1024;
            const auto tooLargeMultiline = std::wstring(capacity / 3 + 1, L'中') + L"\n";
            require(buffered.paste(tooLargeMultiline, false) == PasteResult::QueueFull,
                    "UTF-8 capacity takes precedence over confirmation for multiline text");
            require(buffered.paste(L"中文\U0001F642\r\n", false) == PasteResult::NeedsConfirmation &&
                    buffered.paste(L"\n", false) == PasteResult::NeedsConfirmation &&
                    TerminalTestAccess::input(buffered).empty(), "Multiline confirmation leaves input untouched");
            require(buffered.paste(std::wstring(capacity - 4, L'x'), false) == PasteResult::Queued,
                    "Queue near capacity");
            require(buffered.paste(L"12345", false) == PasteResult::QueueFull, "Reject paste that cannot fit");
            require(buffered.paste(L"1234", false) == PasteResult::Queued, "Rejected paste did not consume capacity");
            require(buffered.paste(L"x", false) == PasteResult::QueueFull, "Full queue reports rejection");
            require(buffered.key(GHOSTTY_KEY_ENTER, 0, GHOSTTY_KEY_ACTION_PRESS) == PasteResult::Queued,
                    "Interactive reserve remains available at the paste limit");
            TerminalTestAccess::output(buffered, "\x1b[5n");
            const auto& input = TerminalTestAccess::input(buffered);
            require(input.size() == 4 && input[1] == "1234" && input[2] == "\r" && input[3] == "\x1b[0n",
                    "Pastes, keyboard events and protocol replies share FIFO order");
            require(buffered.key(GHOSTTY_KEY_UNIDENTIFIED, 0, GHOSTTY_KEY_ACTION_PRESS, std::string(65537, 'a'))
                == PasteResult::QueueFull && buffered.warning() != nullptr,
                "Full interactive queue explicitly rejects input and produces a visible warning");
        }
        {
            Terminal brokenPipe(window, 6, config, config.directory);
            TerminalTestAccess::useRcFile(brokenPipe, shellRc);
            brokenPipe.start();
            waitUntil([&] { return screen(brokenPipe).find(L"STILL-SMOKE>") != std::wstring::npos; },
                      "Git Bash prompt before output-fault injection");
            command(brokenPipe, L"sleep .3; printf 'output\\n'; sleep 30");
            TerminalTestAccess::failRead(brokenPipe);
            waitUntil([&] { return brokenPipe.finished(); }, "Output failure cancels and joins session workers");
            require(brokenPipe.status() == L"Session I/O failed reading output (Windows error 30).",
                    "Output failure identifies the pipe direction and system error after teardown");
        }
        {
            Config fallback = config;
            fallback.directory = scratch.root_path().wstring();
            Terminal term(window, 1, fallback, config.directory);
            TerminalTestAccess::useRcFile(term, shellRc);
            TerminalTestAccess::holdOutputWriter(term);
            require(term.valid(), "Terminal creation");
            require(term.retryDirectory() == scratch.wstring(), "Retry retains explicit directory before OSC 7");
            term.start();
            waitUntil([&] { return screen(term).find(L"STILL-SMOKE>") != std::wstring::npos; },
                      "Git Bash prompt via ConPTY");
            command(term, L"printf '\\033[38;2;1;2;3m%s\\033[0m\\n' '中'; pwd; git --version; "
                          L"vim --version | head -1; less --version | head -1; printf '%s%s\\n' 'SMOKE_' 'READY'");
            waitUntil([&] { return screen(term).find(L"SMOKE_READY") != std::wstring::npos; },
                      "Git Bash command via ConPTY");
            auto text = screen(term);
            require(text.find(L"smoke 空格") != text.npos, "Unicode and space in startup directory");
            require(text.find(L"git version") != text.npos, "Git in Bash");
            require(text.find(L"VIM - Vi IMproved") != text.npos, "Vim available in Bash");
            require(text.find(L"less ") != text.npos, "less available in Bash");
            bool wideColor = false;
            for (const auto& row : term.frame().rows)
                for (const auto& cell : row)
                    if (cell.text == L"中" && cell.width == 2 && cell.foreground == 0x010203) wideColor = true;
            require(wideColor, "Wide glyph and true color in render snapshot");

            command(term, L"printf '\\033]7;file:///C:/Windows\\a'; "
                          L"printf '%s%s\\n' 'FIND_' 'HISTORY'; seq 1 15000; printf '%s%s\\n' 'HISTORY_' 'DONE'");
            waitUntil([&] { return screen(term).find(L"HISTORY_DONE") != std::wstring::npos; }, "Scrollback output");
            require(_wcsicmp(term.directory().c_str(), L"C:\\Windows") == 0, "OSC 7 directory");
            require(_wcsicmp(term.retryDirectory().c_str(), L"C:\\Windows") == 0, "Retry prefers valid OSC 7");
            auto match = term.find(L"FIND_HISTORY", false);
            waitUntil([&] {
                if (!match) match = term.advanceSearch();
                return match.has_value();
            }, "Incremental history search");
            require(match == L"1 / 1", "Find older content");
            require(term.copy() == L"FIND_HISTORY", "Copy mapped search selection");
            require(term.find(L"", false) == L"" && term.copy().empty(), "Empty query clears search highlight");
            for (int y = 0; const auto& row : term.frame().rows) {
                if (!row.empty() && row[0].text == L"F") {
                    term.select(1, y, true, true);
                    require(term.copy() == L"FIND_HISTORY", "Double-click still selects the word");
                    term.select(0, y, true);
                    require(term.copy().empty(), "Pressing a cell does not select it");
                    term.select(3, y, false);
                    break;
                }
                ++y;
            }
            require(term.copy() == L"FIND", "Pointer selection and copying");
            term.clearSearch();
            require(term.copy() == L"FIND", "Clearing search preserves pointer selection");
            TerminalTestAccess::failResize(term);
            term.resize(95, 30, 10, 19);
            waitUntil([&] { return term.frame().rows.size() == 30; }, "Resize VT viewport");
            std::string childGrid;
            ULONGLONG nextSizeProbe = 0;
            waitUntil([&] {
                std::ifstream report(gridReport);
                if (std::getline(report, childGrid) && !report.eof() && childGrid == "30 95") return true;
                const auto now = GetTickCount64();
                if (now >= nextSizeProbe) {
                    nextSizeProbe = now + 500;
                    key(term, GHOSTTY_KEY_U, GHOSTTY_MODS_CTRL);
                    command(term, L"stty size > smoke-grid.txt");
                }
                return false;
            }, "ConPTY and VT agree on the grid size");

            command(term, L"printf '\\033[?1049h'; for ((i=0; i<65; i++)); do "
                          L"printf '\\033[H\\033[2J%04d %s%s\\r\\n' \"$i\" 'RESIZE_' 'STREAM'; "
                          L"printf '正在输出 中文 🔒 | %.0s' {1..20}; sleep .04; done; "
                          L"printf '\\033[?1049lRESIZE_%s\\n' 'DONE'");
            waitUntil([&] { return screen(term).find(L"RESIZE_STREAM") != std::wstring::npos; },
                      "Fullscreen Unicode output is active");
            for (int transition = 0; transition < 16; ++transition) {
                const uint16_t columns = transition % 2 == 0 ? 176 : 95;
                const uint16_t rows = transition % 2 == 0 ? 54 : 30;
                term.resize(columns, rows, 10, 19);
                waitUntil([&] {
                    const auto& frame = term.frame();
                    return term.finished() || (frame.rows.size() == rows && frame.rows.front().size() == columns);
                }, "Apply maximize/restore grid during output");
                require(!term.finished(), "The private ConPTY host stays connected during fullscreen redraws");
                Sleep(30);
            }
            waitUntil([&] { return screen(term).find(L"RESIZE_DONE") != std::wstring::npos; },
                      "Fullscreen output exits and restores the shell after repeated resizing");

            command(term, L"printf '\\033[?25l\\033[5m%s%s\\033[0m\\n' 'TEXT_' 'BLINK'; sleep 1; printf '\\033[?25h'");
            waitUntil([&] {
                const auto& frame = term.frame();
                return frame.hasBlinkingText && !frame.cursor.visible;
            }, "Blinking text remains tracked with hidden cursor");
            waitUntil([&] { return term.frame().cursor.visible; }, "Cursor restored after blinking output");

            command(term, L"printf '%s%s\\n' 'CTRL_' 'STARTED'; sleep 30");
            waitUntil([&] { return screen(term).find(L"CTRL_STARTED") != std::wstring::npos; },
                      "Foreground command started before Ctrl+C");
            Sleep(100);
            key(term, GHOSTTY_KEY_C, GHOSTTY_MODS_CTRL);
            // A console control event can discard input while Bash regains the foreground.
            Sleep(500);
            command(term, L"printf '%s%s\\n' 'CTRL_' 'WORKS'");
            waitUntil([&] { return screen(term).find(L"CTRL_WORKS") != std::wstring::npos; }, "Ctrl+C reaches Bash");

            command(term, L"set -o emacs; bind 'set enable-bracketed-paste off'; printf '%s%s\\n' 'PASTE_' 'READY'");
            waitUntil([&] { return screen(term).find(L"PASTE_READY") != std::wstring::npos; }, "Prepare paste test");
            constexpr std::wstring_view continued = L"printf '%s%s\\n' \\\r\n  'PASTE_' 'CONTINUED'";
            require(term.paste(continued, false) == PasteResult::NeedsConfirmation, "Multiline paste needs confirmation");
            require(term.paste(continued, true) == PasteResult::Queued, "Paste a command with a CRLF continuation");
            key(term, GHOSTTY_KEY_ENTER);
            waitUntil([&] { return screen(term).find(L"PASTE_CONTINUED") != std::wstring::npos; },
                      "A CRLF continuation behaves like one line break");

            const auto longLine = L"xprintf '%s%s\\n' " + std::wstring(160, L' ') + L"'PASTE_' 'EDITED'";
            require(term.paste(longLine, false) == PasteResult::Queued, "Paste a long command without line breaks");
            waitUntil([&] { return screen(term).find(L"xprintf") != std::wstring::npos; }, "Paste is visible in Readline");
            for (size_t i = 0; i < longLine.size(); ++i) key(term, GHOSTTY_KEY_ARROW_LEFT);
            key(term, GHOSTTY_KEY_DELETE);
            key(term, GHOSTTY_KEY_ARROW_RIGHT);
            key(term, GHOSTTY_KEY_ENTER);
            waitUntil([&] { return screen(term).find(L"PASTE_EDITED") != std::wstring::npos; },
                      "Navigate across a wrapped command, edit its start, and submit with the cursor in the middle");

            // Wait for Bash to regain terminal input before sending the next command.
            command(term, L"printf '%s%s\\n' 'LESS_' 'PAGER' | less -F -X && printf '%s%s\\n' 'LESS_' 'EXITED'");
            waitUntil([&] { return screen(term).find(L"LESS_EXITED") != std::wstring::npos; }, "less returned to Bash");
            require(screen(term).find(L"LESS_PAGER") != std::wstring::npos, "less pager displayed output");
            command(term, L"vim -Nu NONE -i NONE -n +'call setline(1, \"VIM_\" . \"ACTIVE\")'"
                          L" && printf '%s%s\\n' 'VIM_' 'EXITED'");
            waitUntil([&] { return screen(term).find(L"VIM_ACTIVE") != std::wstring::npos; }, "Vim alternate screen");
            key(term, GHOSTTY_KEY_ESCAPE);
            term.key(GHOSTTY_KEY_Z, GHOSTTY_MODS_SHIFT, GHOSTTY_KEY_ACTION_PRESS, "Z");
            term.key(GHOSTTY_KEY_Q, GHOSTTY_MODS_SHIFT, GHOSTTY_KEY_ACTION_PRESS, "Q");
            waitUntil([&] { return screen(term).find(L"VIM_EXITED") != std::wstring::npos; }, "Return from Vim");
            command(term, L"sleep 30 & printf 'CHILD_%s\\n' \"$!\"; wait");
            waitUntil([&] {
                const auto text = screen(term);
                auto marker = text.find(L"CHILD_");
                while (marker != text.npos) {
                    if (marker + 6 < text.size() && iswdigit(text[marker + 6])) return true;
                    marker = text.find(L"CHILD_", marker + 6);
                }
                return false;
            }, "Child process started before closing");
            const auto closing = GetTickCount64();
            term.stop();
            waitUntil([&] { return term.finished(); }, "Close ConPTY with an active child and delayed output EOF");
            require(GetTickCount64() - closing < 5000, "Shutdown with delayed output EOF meets the five-second deadline");
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    if (window) DestroyWindow(window);
    if (ownsScratch) {
        if (!environment(L"STILL_TEST_CODEX").empty()) {
            std::error_code error;
            std::filesystem::remove_all(scratch / L"codex-home", error);
            if (error) {
                std::cerr << "Codex fixture cleanup failed: " << error.message() << '\n';
                result = 1;
            }
        }
        for (const auto& path : {invalidImage, gridReport, shellRc, scratch / L"input-events.txt", scratch}) {
            std::error_code error;
            std::filesystem::remove(path, error);
            if (error) {
                std::cerr << "Fixture cleanup failed: " << error.message() << '\n';
                result = 1;
            }
        }
    }
    if (!result)
        std::cout << "Passed Git Bash, Vim, less, true color, wide text, OSC 7, selection, search, resize and shutdown.\n";
    return result;
}
