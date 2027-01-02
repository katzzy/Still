#include <winsock2.h>

#include "terminal.h"
#include "workspace.h"
#include "window_lifecycle.h"
#include "resources.h"
#include "frame_scheduler.h"
#include "terminal_graphics.h"
#include "inline_media.h"
#include "terminal_graphics_util.h"
#include "terminal_runtime.h"

#include <wincrypt.h>
#include <psapi.h>
#include <algorithm>
#include <cctype>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <span>
#include <stdexcept>
#include <chrono>
#include <cstdio>
#include <cstring>

struct TerminalTestAccess {
    static void output(Terminal& terminal, std::string_view text) {
        terminal.consumeOutput(reinterpret_cast<const uint8_t*>(text.data()), text.size());
    }
    static uint64_t historyRows(Terminal& terminal) {
        uint64_t rows = 0;
        ghostty_terminal_get(terminal.core_.vt(), GHOSTTY_TERMINAL_DATA_SCROLLBACK_ROWS, &rows);
        return rows;
    }
    static size_t extraScrollback(const Terminal& terminal) { return terminal.core_.reservedScrollback(); }
    static void pauseSnapshot(Terminal& terminal, std::shared_future<void> resume) {
        terminal.resumeSnapshotForTest_ = std::move(resume);
    }
    static auto reserveSnapshotMemory(size_t length) {
        SnapshotCodec::SnapshotMemory memory;
        if (!memory.reserve(length)) throw std::runtime_error("Could not reserve the snapshot budget fixture");
        return memory;
    }
    static void failFrame(Terminal& terminal) { terminal.frames_.failNextFrame(); }
    static void failResize(Terminal& terminal, unsigned attempts = 1) {
        terminal.runtime_.failResizeAttempts_ = attempts;
    }
    static bool resizeFailed(Terminal& terminal) { return terminal.resizeFailed(); }
    static void failRead(Terminal& terminal) { terminal.runtime_.failNextRead_ = true; }
    static void useRcFile(Terminal& terminal, const std::filesystem::path& path) {
        terminal.runtime_.smokeRcPath_ = path.generic_wstring();
    }
    static void holdOutputWriter(Terminal& terminal) { terminal.runtime_.holdOutputWriter_ = true; }
    static void expireHoldWithFailure(Terminal& terminal) {
        terminal.frames_.expireHoldWithFailure();
    }
    struct InputView {
        const std::deque<InputQueue::Input>& queue;
        bool empty() const { return queue.empty(); }
        size_t size() const { return queue.size(); }
        const auto& front() const { return queue.front().bytes; }
        const auto& back() const { return queue.back().bytes; }
        const auto& operator[](size_t index) const { return queue[index].bytes; }
    };
    static InputView input(Terminal& terminal) { return {terminal.inputQueue_.itemsForTest()}; }
    static std::string takeInput(Terminal& terminal) {
        if (terminal.inputQueue_.itemsForTest().empty()) return {};
        return std::move(terminal.inputQueue_.waitNext().bytes);
    }
    static size_t pendingInputBytes(Terminal& terminal) {
        return terminal.inputQueue_.pendingBytes();
    }
    static PasteResult bulkInput(Terminal& terminal, std::string text) {
        return terminal.queueInput(std::move(text), Terminal::InputPriority::Bulk);
    }
    static void setClipboardReadFixture(Terminal& terminal, std::wstring text) {
        terminal.clipboard_.fixture = std::move(text);
    }
    static void recordOutput(Terminal& terminal, std::string& output) {
        terminal.outputFixture_ = &output;
    }
    static void useDesktop(Terminal& terminal, std::wstring desktop) {
        terminal.runtime_.smokeDesktop_ = std::move(desktop);
    }
    static bool resizeGrid(Terminal& terminal, uint16_t columns, uint16_t rows, uint32_t width = 8, uint32_t height = 16) {
        return terminal.resizeGrid({columns, rows, width, height});
    }
    static bool atPrompt(Terminal& terminal) {
        std::lock_guard lock(terminal.core_.mutex());
        bool atPrompt = false;
        return ghostty_terminal_get(terminal.core_.vt(), GHOSTTY_TERMINAL_DATA_CURSOR_AT_PROMPT, &atPrompt) ==
            GHOSTTY_SUCCESS && atPrompt;
    }
};

namespace {
constexpr std::wstring_view ProbeEnd = L"STILL-INPUT-PROBE-END";
constexpr std::wstring_view PasteBegin = L"\x1b[200~";
constexpr DWORD PowerShellStartupTimeout = STILL_POWERSHELL_STARTUP_SECONDS * 1000;

class SmokeDeadline {
public:
    explicit SmokeDeadline(int seconds) : timeout_(seconds) {}

private:
    std::chrono::seconds timeout_;
    std::mutex mutex_;
    std::condition_variable_any wake_;
    std::jthread worker_{[this](std::stop_token stop) {
        std::unique_lock lock(mutex_);
        wake_.wait_for(lock, stop, timeout_, [] { return false; });
        if (stop.stop_requested()) return;
        std::fputs("Still smoke watchdog expired. See the last checkpoint above.\n", stderr);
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

template <typename Predicate> void waitUntil(Predicate condition, const char* reason, DWORD timeout = 6000) {
    std::cerr << "Checking: " << reason << std::endl;
    const auto deadline = GetTickCount64() + timeout;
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

template <typename Predicate>
void waitForShellPrompt(Terminal& term, Shell shell, Predicate ready, const char* reason) {
    const auto start = GetTickCount64();
    const bool powerShell = shell == Shell::PowerShell || shell == Shell::PowerShell7;
    try {
        waitUntil([&] { return term.finished() || ready(); }, reason, powerShell ? PowerShellStartupTimeout : 6000);
    } catch (...) {
        std::cerr << narrow(shellName(shell)) << " after " << GetTickCount64() - start << " ms: "
                  << (term.finished() ? "finished" : "pending") << ", status: " << narrow(term.status())
                  << ", semantic prompt: " << TerminalTestAccess::atPrompt(term)
                  << ", cursor: " << static_cast<int>(term.frame().cursor.visual_style)
                  << '\n' << narrow(screen(term)) << std::endl;
        throw;
    }
    if (term.finished()) std::cerr << narrow(term.status()) << '\n';
    else std::cerr << narrow(shellName(shell)) << " prompt ready after " << GetTickCount64() - start << " ms\n";
}

void key(Terminal& term, GhosttyKey key, GhosttyMods mods = 0) {
    term.key(key, mods, GHOSTTY_KEY_ACTION_PRESS);
}

void command(Terminal& term, std::wstring_view text) {
    require(term.paste(text, false) == PasteResult::Queued, "Safe command paste");
    key(term, GHOSTTY_KEY_ENTER);
}

std::wstring testPowerShell7(const Config& config) {
    if (auto fixture = environment(L"STILL_TEST_PWSH"); !fixture.empty()) {
        require(isProfileExecutable(fixture), "STILL_TEST_PWSH must point to a PowerShell 7 executable or alias");
        return fixture;
    }
    auto path = shellPath(Shell::PowerShell7, config);
    if (path.empty()) std::cerr << "Skipping optional PowerShell 7 path (set STILL_TEST_PWSH to exercise an alias)\n";
    return path;
}

#include "shell_integration.inl"
#include "terminal_state.inl"
#include "child_probes.inl"
#include "media_transport.inl"
#include "snapshot_graphics.inl"
#include "cli_profiles.inl"
#include "private_clipboard.inl"
#include "input_transport.inl"
#include "terminal_protocols.inl"

#include "components.inl"

void testInputQueueCapacity(HWND window, const Config& config) {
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
    require(input.size() == 4 && input[0] == "\x1b[0n" && input[2] == "1234" && input[3] == "\r",
            "A protocol reply can pass pending paste while the remaining input keeps its order");
    require(buffered.key(GHOSTTY_KEY_UNIDENTIFIED, 0, GHOSTTY_KEY_ACTION_PRESS, std::string(65537, 'a'))
        == PasteResult::QueueFull && buffered.warning() != nullptr,
        "Full interactive queue explicitly rejects input and produces a visible warning");
}

void testSessionOutputFailure(HWND window, const Config& config, const std::filesystem::path& shellRc) {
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

void testGitBashSession(HWND window, const Config& config, const std::filesystem::path& scratch,
                        const std::filesystem::path& shellRc, const std::filesystem::path& gridReport) {
    const auto clockPath = std::filesystem::path(still::applicationFilePath(L"still-smoke.exe")).generic_wstring();
    require(!clockPath.empty() && SetEnvironmentVariableW(L"STILL_RESIZE_CLOCK", clockPath.c_str()),
            "Expose the resize clock to Git Bash");
    Config fallback = config;
    fallback.directory = scratch.root_path().wstring();
    Terminal term(window, 1, fallback, config.directory);
    TerminalTestAccess::useRcFile(term, shellRc);
    TerminalTestAccess::holdOutputWriter(term);
    require(term.valid(), "Terminal creation");
    require(term.inheritedDirectory(true).resolve() == scratch.wstring(), "Retry retains explicit directory before OSC 7");
    term.start();
    waitUntil([&] { return screen(term).find(L"STILL-SMOKE>") != std::wstring::npos; },
              "Git Bash prompt via ConPTY");
    SetEnvironmentVariableW(L"STILL_RESIZE_CLOCK", nullptr);
    command(term, L"printf '\\033[38;2;1;2;3m%s\\033[0m\\n' '中'; pwd; git --version; "
                  L"vim --version | head -1; less --version | head -1; printf 'SMOKE_%s %s\\n' 'READY' \"$KITTY_WINDOW_ID\"");
    waitUntil([&] { return screen(term).find(L"SMOKE_READY 0") != std::wstring::npos; },
              "Git Bash receives the preview setting through ConPTY");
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

    command(term, L"printf '\\033]9;4;1;61\\a'");
    waitUntil([&] { return term.progress() == TerminalProgress{TerminalProgress::Normal, 61}; },
              "OSC 9;4 from Git Bash reaches the progress callback through ConPTY");
    command(term, L"printf '\\033]9;4;4;0\\a'");
    waitUntil([&] { return term.progress() == TerminalProgress{TerminalProgress::Paused, 61}; },
              "A paused report with zero preserves progress through ConPTY");
    command(term, L"printf '\\033]9;4;0\\033\\\\'");
    waitUntil([&] { return term.progress() == TerminalProgress{}; }, "OSC 9;4 clears progress through ConPTY");
    command(term, L"printf '\\033]9;Build complete\\a\\033]777;notify;Still test;Tests complete\\a'");
    std::vector<Terminal::DesktopNotification> shellNotices;
    waitUntil([&] {
        for (auto& notice : term.takeDesktopNotifications()) shellNotices.push_back(std::move(notice));
        return shellNotices.size() >= 2;
    }, "OSC 9 and OSC 777 from Git Bash reach the notification callback through ConPTY");
    require(shellNotices[0].body == L"Build complete" && shellNotices[1].title == L"Still test" &&
            shellNotices[1].body == L"Tests complete", "ConPTY preserves desktop notification payloads");

    command(term, L"printf '\\033]7;file:///C:/Windows\\a'; "
                  L"printf '%s%s\\n' 'FIND_' 'HISTORY'; seq 1 15000; printf '%s%s\\n' 'HISTORY_' 'DONE'");
    waitUntil([&] { return screen(term).find(L"HISTORY_DONE") != std::wstring::npos; }, "Scrollback output");
    require(_wcsicmp(term.directory().c_str(), L"C:\\Windows") == 0, "OSC 7 directory");
    require(_wcsicmp(term.inheritedDirectory(true).resolve().c_str(), L"C:\\Windows") == 0, "Retry prefers valid OSC 7");
    auto match = term.find(L"FIND_HISTORY", false);
    waitUntil([&] {
        if (!match) match = term.advanceSearch();
        return match.has_value();
    }, "Incremental history search");
    require(match == L"1 / 1", "Find older content");
    const auto found = term.frame().scrollbar;
    require(found.offset < found.total - found.len, "Finding older output also updates the scrollbar");
    require(term.copy() == L"FIND_HISTORY", "Copy mapped search selection");
    require(term.find(L"", false) == L"" && term.copy().empty(), "Empty query clears search highlight");
    for (int y = 0; const auto& row : term.frame().rows) {
        if (!row.empty() && row[0].text == L"F") {
            term.select(8, y * 16, true, true);
            require(term.copy() == L"FIND_HISTORY", "Double-click still selects the word");
            term.select(0, y * 16, true);
            require(term.copy().empty(), "Pressing a cell does not select it");
            term.select(4 * 8 - 1, y * 16, false);
            break;
        }
        ++y;
    }
    require(term.copy() == L"FIND", "Pointer selection and copying");
    term.clearSearch();
    require(term.copy() == L"FIND", "Clearing search preserves pointer selection");
    TerminalTestAccess::failResize(term, 3);
    term.resize(95, 30, 10, 19);
    waitUntil([&] { return TerminalTestAccess::resizeFailed(term); }, "Report persistent ConPTY resize failure");
    require(term.frame().rows.size() != 30 && term.copy() == L"FIND",
            "A failed resize preserves the grid and selection");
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

    // Pace Bash via a pipe. Timed reads on the resizing console can stall under
    // MSYS, and starting a separate sleep process per frame is slow on CI.
    command(term, L"printf '\\033[?1049h'; i=0; while read -r tick; do "
                  L"printf '\\033[H\\033[2J%04d %s%s\\r\\n' \"$i\" 'RESIZE_' 'STREAM'; "
                  L"printf '正在输出 中文 🔒 | %.0s' {1..20}; ((++i)); done < <(\"$STILL_RESIZE_CLOCK\" --resize-clock); "
                  L"printf '\\033[?1049l'; ((i == 65)) && printf 'RESIZE_%s\\n' 'DONE'");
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
    try {
        waitUntil([&] { return screen(term).find(L"RESIZE_DONE") != std::wstring::npos; },
                  "Fullscreen output exits and restores the shell after repeated resizing");
    } catch (...) {
        std::cerr << "Last resize screen (first row contains the frame number), status: "
                  << narrow(term.status()) << '\n' << narrow(screen(term)) << std::endl;
        throw;
    }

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
    constexpr std::wstring_view prompt = L"STILL-SMOKE> ";
    const auto promptAfter = [&](std::wstring_view marker) {
        const auto text = screen(term);
        const auto output = text.rfind(marker);
        return output != text.npos && text.find(prompt, output + marker.size()) != text.npos &&
               term.frame().cursor.viewport_x == prompt.size();
    };
    waitUntil([&] { return promptAfter(L"PASTE_CONTINUED"); },
              "The CRLF continuation runs and Readline returns to its prompt");

    auto longLine = L"xprintf '%s%s\\n' " + std::wstring(160, L' ') + L"'PASTE_' 'EDITED'";
    const auto columns = term.frame().rows.front().size();
    // End two columns into a wrapped row so a short arrow sequence crosses its boundary.
    longLine.append((columns - (prompt.size() + longLine.size()) % columns) % columns + 2, L' ');
    require(term.paste(longLine, false) == PasteResult::Queued, "Paste a long command without line breaks");
    waitUntil([&] {
        return screen(term).find(L"'PASTE_' 'EDITED'") != std::wstring::npos &&
               term.frame().cursor.viewport_x == 2;
    }, "Readline renders the complete paste across a wrap");
    const auto wrappedRow = term.frame().cursor.viewport_y;
    for (int step = 0; step < 3; ++step) key(term, GHOSTTY_KEY_ARROW_LEFT);
    waitUntil([&] {
        const auto cursor = term.frame().cursor;
        return cursor.viewport_y + 1 == wrappedRow && cursor.viewport_x == columns - 1;
    }, "Left Arrow crosses to the previous visual row");
    key(term, GHOSTTY_KEY_A, GHOSTTY_MODS_CTRL);
    waitUntil([&] { return term.frame().cursor.viewport_x == prompt.size(); },
              "Readline returns to the start of the wrapped command");
    key(term, GHOSTTY_KEY_DELETE);
    waitUntil([&] {
        const auto& frame = term.frame();
        return frame.rows.at(frame.cursor.viewport_y).at(prompt.size()).text == L"p";
    }, "Delete removes the first character of the wrapped command");
    key(term, GHOSTTY_KEY_ARROW_RIGHT);
    waitUntil([&] { return term.frame().cursor.viewport_x == prompt.size() + 1; },
              "Right Arrow moves the cursor inside the edited command");
    key(term, GHOSTTY_KEY_ENTER);
    waitUntil([&] { return promptAfter(L"PASTE_EDITED"); },
              "Entering the edited command with the cursor in the middle runs it and returns to the prompt");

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
    command(term, L"printf '\\033]9;4;3\\a'; sleep 30 & printf 'CHILD_%s\\n' \"$!\"; wait");
    waitUntil([&] {
        const auto text = screen(term);
        auto marker = text.find(L"CHILD_");
        while (marker != text.npos) {
            if (marker + 6 < text.size() && iswdigit(text[marker + 6])) return true;
            marker = text.find(L"CHILD_", marker + 6);
        }
        return false;
    }, "Child process started before closing");
    require(term.progress().state == TerminalProgress::Indeterminate, "Active work publishes indeterminate progress");
    const auto closing = GetTickCount64();
    term.stop();
    waitUntil([&] { return term.finished(); }, "Close ConPTY with an active child and delayed output EOF");
    require(term.progress() == TerminalProgress{}, "Finished sessions clear progress left by the child");
    require(GetTickCount64() - closing < 5000, "Shutdown with delayed output EOF meets the five-second deadline");
}
}

static int testResourceCatalog() {
    namespace fs = std::filesystem;
    const auto root = fs::current_path() / (L"catalog-" + std::to_wstring(GetCurrentProcessId()));
    const auto dir = root / L"examples";
    if (!fs::create_directories(dir)) return 1;
    const auto write = [&](const char* name, const char* fields) {
        std::ofstream(dir / name) << "[example]\nversion=1\n" << fields;
    };
    write("a.ini", "id=child\nextends=BASE");
    write("b.ini", "id=base");
    write("c.ini", "id=BASE");
    write("d.ini", "id=loop\nextends=loop");
    write("e.ini", "id=missing\nextends=absent");
    const auto catalog = still::loadResources(L"example", root);
    fs::create_directory(root / L"themes");
    std::ofstream(root / L"themes/ocean.ini") << "[theme]\nversion=1\nid=ocean\nextends=still-light\n"
        "[terminal]\nbackground=#112233\n[semantic]\nwarning=#123456";
    const auto themes = loadThemes(root);
    const auto* ocean = themes->find(L"ocean");
    fs::remove_all(root / L"themes");
    if (!ocean || ocean->colors.foreground != 0x26343d || ocean->colors.background != 0x112233 ||
        still::ChromePalette(ocean->colors, false).semantic.warning != 0x123456) return 1;
    fs::create_directory(root / L"keymaps");
    std::ofstream(root / L"keymaps/custom.ini") << "[keymap]\nversion=1\nid=personal\nextends=mac\n"
        "[bindings]\nterminal.copy=Ctrl+Shift+C, F8\nterminal.paste=none";
    std::ofstream(root / L"keymaps/invalid.ini") << "[keymap]\nversion=1\nid=bad\n[bindings]\nterminal.copy=F9\nterminal.paste=F9";
    const auto maps = still::loadKeymaps(root);
    const auto* custom = maps->find(L"personal");
    fs::remove_all(root / L"keymaps");
    if (!custom || maps->errors.size() != 1 || !custom->leftAlt ||
        still::shortcutFor(*custom, VK_F8, 0) != still::ShortcutAction::Copy ||
        still::shortcutFor(*custom, 'V', GHOSTTY_MODS_ALT) ||
        still::shortcutFor(*custom, 'C', GHOSTTY_MODS_ALT)) return 1;
    fs::create_directory(root / L"fonts");
    std::ofstream(root / L"fonts/dev.ini") << "[font]\nversion=1\nid=dev\nfamily=Consolas\nsize=15\n"
        "fallback=Courier New, JetBrains Mono\nligatures=off";
    std::wstring error;
    const auto document = decodeConfigDocument("version=2\n[font]\nfont-profile='dev'\nfont-size=17", error);
    const auto config = document ? parseConfig(*document, error, true, root) : std::nullopt;
    fs::remove_all(root / L"fonts");
    if (!config || config->font != L"Consolas" || config->points != 17 || config->fontLigatures ||
        config->fontFallback.front() != L"Courier New") return 1;
    fs::remove_all(dir);
    fs::remove(root);
    if (catalog.entries.size() == 2 && catalog.find(L"Child") && catalog.entries.front().id == L"base" &&
        catalog.errors.size() == 3) return 0;
    std::puts("Resource discovery must order parents and reject duplicates, cycles and missing parents.");
    return 1;
}

int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && std::wstring_view(argv[1]) == L"--resize-clock") {
        for (int i = 0; i < 65; ++i) {
            if (std::puts(".") == EOF || std::fflush(stdout) != 0) return 1;
            Sleep(40);
        }
        return 0;
    }
    if (argc == 3 && std::wstring_view(argv[1]) == L"--image-worker") return still::runImageWorker(argv[2]);
    if (argc == 2 && std::wstring_view(argv[1]) == L"--download-probe") {
        const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
        constexpr std::string_view download = "\x1b]1337;File=inline=0:QQ==\x07";
        DWORD written{};
        return SetConsoleMode(output, ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING) &&
            WriteFile(output, download.data(), static_cast<DWORD>(download.size()), &written, nullptr) &&
            written == download.size() ? 0 : 1;
    }
    if (argc == 2 && std::wstring_view(argv[1]) == L"--input-probe") return runInputProbe();
    if (argc == 2 && std::wstring_view(argv[1]) == L"--kitty-paste-probe") return runKittyPasteProbe();
    if (argc == 2 && std::wstring_view(argv[1]) == L"--graphics-probe") return runGraphicsProbe();
    const auto testMode = argc == 2 ? std::wstring_view(argv[1]) : std::wstring_view{};
    SmokeDeadline deadline(argc == 1 ? STILL_NATIVE_WATCHDOG_SECONDS :
        testMode == L"--shell-integration" ? STILL_SHELL_WATCHDOG_SECONDS : STILL_SMOKE_WATCHDOG_SECONDS);
    auto scratch = std::filesystem::current_path() / (L"smoke 空格 & 100% " + std::to_wstring(GetCurrentProcessId()));
    const auto invalidImage = scratch / L"invalid-bash.exe";
    const auto shellRc = scratch / L"smoke.bashrc";
    const auto gridReport = scratch / L"smoke-grid.txt";
    const auto integrationDir = scratch / L"change 中文 % #";
    bool ownsScratch = false;
    HWND window = nullptr;
    int result = 0;
    try {
        require(still::checkVt(), "Verified libghostty-vt features");
        if (argc == 3 && std::wstring_view(argv[1]) == L"--installer-contract") {
            testInstallerContract(argv[2]);
            return 0;
        }
        if (testMode == L"--catalog") return testResourceCatalog();
        if (testMode == L"--components") {
            testInputQueueLeases();
            testTomlDocument();
            testWindowLifecycle();
            testStartingDirectories();
            testGridRequests();
            testGraphicsRecovery();
            testFrameScheduler();
            testWorkspace();
            testTerminalEvents();
            testClipboardProtocol();
            return 0;
        }
        if (testMode == L"--codex-interaction" && environment(L"STILL_TEST_CODEX").empty()) {
            std::cout << "Set STILL_TEST_CODEX to the native Codex CLI executable to run interaction checks.\n";
            return 77;
        }
        ownsScratch = std::filesystem::create_directory(scratch);
        require(ownsScratch, "Create the smoke fixture directory");
        if (testMode == L"--clipboard-paste" || testMode == L"--private-clipboard" ||
            testMode == L"--private-clipboard-preview") {
            testPrivateClipboard(scratch, testMode);
            std::filesystem::remove_all(scratch);
            std::cout << "Passed Win32 clipboard checks.\n";
            return 0;
        }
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
        const auto sized = parse(L"Still.exe --size 160,44 --shell cmd");
        require(sized && sized->windowGrid && sized->windowGrid->columns == 160 && sized->windowGrid->rows == 44 &&
                sized->shell == Shell::Cmd, "Startup grid combines with shell selection");
        for (const auto* badSize : {L"--size", L"--size 0,44", L"--size 160,1001", L"--size 160,44,1",
                                    L"--size 160x44", L"--size 160,44 --size 100,30"})
            require(!parse(std::wstring(L"Still.exe ") + badSize), "Invalid or repeated startup grid is rejected");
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
        const auto inheritedKitty = environment(L"KITTY_WINDOW_ID");
        SetEnvironmentVariableW(L"WT_SESSION", L"parent-terminal-fixture");
        SetEnvironmentVariableW(L"KITTY_WINDOW_ID", L"parent-window");
        const auto childEnvironment = shellEnvironment(Shell::Cmd, config);
        auto disabled = config;
        disabled.kittyImagePreviews = false;
        const auto disabledEnvironment = shellEnvironment(Shell::Cmd, disabled);
        LaunchProfile scoped;
        scoped.environment = {{L"KITTY_WINDOW_ID", L"8"}};
        const auto scopedEnvironment = shellEnvironment(Shell::Cmd, config, &scoped);
        SetEnvironmentVariableW(L"WT_SESSION", inheritedTerminal.empty() ? nullptr : inheritedTerminal.c_str());
        SetEnvironmentVariableW(L"KITTY_WINDOW_ID", inheritedKitty.empty() ? nullptr : inheritedKitty.c_str());
        const auto contains = [](const std::vector<wchar_t>& block, std::wstring_view prefix) {
            for (auto* item = block.data(); *item; item += std::wcslen(item) + 1)
                if (std::wstring_view(item).starts_with(prefix)) return true;
            return false;
        };
        require(contains(childEnvironment, L"TERM_PROGRAM=Still") &&
                !contains(childEnvironment, L"WT_SESSION=") && contains(childEnvironment, L"KITTY_WINDOW_ID=0") &&
                !contains(disabledEnvironment, L"KITTY_WINDOW_ID=") &&
                contains(scopedEnvironment, L"KITTY_WINDOW_ID=8"),
                "New sessions advertise Still and respect the global preview setting and profile override");
        window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!window) throw std::runtime_error("Create the Win32 session message sink");
        if (testMode == L"--codex-interaction") {
            testCodexTranscript(window, config, scratch / L"fullscreen", true);
            testCodexTranscript(window, config, scratch / L"scrollback", false);
            std::filesystem::remove_all(scratch);
            DestroyWindow(window);
            return 0;
        }
        if (testMode == L"--inline-pdf" || testMode == L"--inline-video" || testMode == L"--slow-image-jobs") {
            const bool video = testMode == L"--inline-video";
            const bool skip = video && environment(L"STILL_TEST_INLINE_VIDEO").empty();
            if (testMode == L"--slow-image-jobs") testSlowImageJobs(window, config);
            else if (!skip) testInlineMedia(window, config, video);
            std::filesystem::remove_all(scratch);
            DestroyWindow(window);
            return skip ? 77 : 0;
        }
        if (testMode == L"--snapshots") {
            testTerminalSnapshot(window, config);
            testFragmentedSnapshot(window, config);
            testConcurrentSnapshotEncoding(window, config);
            std::filesystem::remove_all(scratch);
            DestroyWindow(window);
            return 0;
        }
        if (testMode == L"--graphics-transport") {
            testKittyGraphics(window, config);
            testKittyExtensions(window, config, scratch);
            testInlineGraphics(window, config);
            testLargeDownload(window, config);
            testFinishedDownload(window, config);
            testGraphicsTransport(window, config, scratch);
            std::filesystem::remove_all(scratch);
            DestroyWindow(window);
            return 0;
        }
        if (testMode == L"--cli-profiles") {
            testCliProfiles(window, config, scratch);
            checkInstalledCodex(window, config, scratch / L"codex-home");
            std::filesystem::remove_all(scratch);
            DestroyWindow(window);
            return 0;
        }
        if (testMode == L"--shell-integration") {
            if (!environment(L"STILL_TEST_ZOXIDE").empty())
                require(SetEnvironmentVariableW(L"_ZO_DATA_DIR", scratch.c_str()), "Isolate the zoxide database");
            require(std::filesystem::create_directory(integrationDir), "Create the integration directory fixture");
            require(SetEnvironmentVariableW(L"APPDATA", scratch.c_str()) && SetEnvironmentVariableW(L"HOME", scratch.c_str()),
                    "Keep interactive shell history within the integration test directory");
            {
                std::ofstream profile(scratch / L".bash_profile", std::ios::binary);
                profile << "PROMPT_COMMAND=('fixture_status=$?' 'PS1=\"STILL-BASH ($fixture_status)> \"')\n";
                profile.close();
                require(static_cast<bool>(profile), "Create a Bash login profile with an existing prompt hook");
            }
            for (const auto shell : {Shell::PowerShell, Shell::PowerShell7, Shell::Bash}) {
                if (shell == Shell::PowerShell7) {
                    if (auto path = testPowerShell7(config); !path.empty())
                        testShellIntegration(window, config, shell, integrationDir, true, std::move(path));
                } else if (!shellPath(shell, config).empty()) {
                    testShellIntegration(window, config, shell, integrationDir, true);
                }
            }
            testShellIntegration(window, config, Shell::PowerShell, integrationDir, false);
            {
                config.shellIntegration = false;
                Terminal plain(window, 28, config, integrationDir.wstring(), Shell::PowerShell);
                plain.start();
                waitForShellPrompt(plain, Shell::PowerShell,
                                   [&] { return screen(plain).find(L"PS ") != std::wstring::npos; },
                                   "PowerShell prompts normally with automatic integration disabled");
                require(!plain.finished(), "PowerShell stays running with automatic integration disabled");
                require(!TerminalTestAccess::atPrompt(plain) && plain.frame().cursor.visual_style == GHOSTTY_CURSOR_STYLE_BLOCK,
                        "Disabling shell integration leaves the default block cursor and omits semantic markers");
                command(plain, L"exit");
                waitUntil([&] { return plain.finished(); }, "PowerShell exits with integration disabled");
            }
            std::filesystem::remove_all(scratch);
            DestroyWindow(window);
            return 0;
        }
        auto uriPath = narrow(scratch.wstring());
        std::replace(uriPath.begin(), uriPath.end(), '\\', '/');
        uriPath.replace(uriPath.find('%'), 1, "%25");
        uriPath.replace(uriPath.find("\xE7\xA9\xBA"), 3, "%E7%A9%BA");
        require(localDirectory("file://localhost/" + uriPath) == scratch.wstring(),
                "OSC 7 combines raw and escaped UTF-8 in an existing directory");
        checkInstalledCodex(window, config, scratch / L"codex-home");
        testKittyGraphics(window, config);
        testUnicodeSelection(window, config);
        testThemeRegistry();
        testLiveTheme(window, config);
        testTerminalReports(window, config);
        testProgramStatus(window, config);
        testScrollbackLineLimit(window, config);
        testGraphicsOutputChunking(window, config);
        testInputProbes(window, config, scratch);
        testKittyPasteTransport(window, config, scratch);
        testInputInterrupt(window, config, scratch);
        testTerminalClearAndInput(window, config);
        testTerminalReflowAndScroll(window, config);
        testTerminalReportsAndScrollback(window, config);
        testTerminalLinks(window, config);
        testTerminalClipboardAndTitle(window, config);
        testTerminalProtocols(window, config);
        testSessionRecovery(window, config, scratch, invalidImage);
        testInputQueueCapacity(window, config);
        testSessionOutputFailure(window, config, shellRc);
        testGitBashSession(window, config, scratch, shellRc, gridReport);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n' << narrow(diagnosticSummary()) << std::endl;
        result = 1;
    }
    if (window) DestroyWindow(window);
    if (ownsScratch) {
        if (argc == 2 && std::wstring_view(argv[1]) == L"--shell-integration") {
            std::error_code error;
            std::filesystem::remove_all(scratch, error);
            if (error) std::cerr << "Integration fixture cleanup failed: " << error.message() << '\n';
            return result;
        }
        if (!environment(L"STILL_TEST_CODEX").empty()) {
            std::error_code error;
            std::filesystem::remove_all(scratch / L"codex-home", error);
            if (error) {
                std::cerr << "Codex fixture cleanup failed: " << error.message() << '\n';
                result = 1;
            }
        }
        for (const auto& path : {invalidImage, gridReport, shellRc, scratch / L"input-events.txt",
                                 scratch / L"input-read-ready", integrationDir, scratch}) {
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
