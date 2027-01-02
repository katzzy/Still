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

void testShellIntegration(HWND window, Config config, Shell shell, const std::filesystem::path& dir, bool promptCursor,
                          std::optional<std::wstring> executable = std::nullopt) {
    std::cerr << "Shell: " << narrow(shellName(shell)) << (promptCursor ? "\n" : " (prompt cursor off)\n");
    config.shellIntegrationCursor = promptCursor;
    config.pwshZoxide = shell == Shell::PowerShell7 && !environment(L"STILL_TEST_ZOXIDE").empty();
    Terminal term(window, 27, config, dir.parent_path().wstring(), shell, nullptr, std::move(executable));
    term.resize(132, 18, 8, 16);
    term.start();
    const auto style = promptCursor ? GHOSTTY_CURSOR_STYLE_BAR : GHOSTTY_CURSOR_STYLE_BLOCK;
    const auto atPrompt = [&] {
        return TerminalTestAccess::atPrompt(term) && term.frame().cursor.visual_style == style;
    };
    waitForShellPrompt(term, shell, atPrompt,
                       "The interactive shell publishes a semantic prompt and respects the prompt cursor setting");
    require(!term.finished(), "The interactive shell stays running after startup");
    require(!term.needsCloseConfirmation(ConfirmCloseSurface::Running) &&
             term.needsCloseConfirmation(ConfirmCloseSurface::Always),
            "An idle shell skips the default close confirmation and honors always");
    if (shell == Shell::PowerShell7) {
        command(term, L"$o = Get-PSReadLineOption; if ($o.PredictionSource -in 'History','HistoryAndPlugin' -and "
                      L"$o.PredictionViewStyle -eq 'InlineView') { Set-PSReadLineOption -HistorySaveStyle SaveNothing; "
                      L"[Microsoft.PowerShell.PSConsoleReadLine]::AddToHistory('cd .; # STILL_PREDICTION'); "
                      L"'STILL_PREDICTION_READY' } else { 'STILL_PREDICTION_DISABLED' }");
        bool inlinePrediction = false;
        waitUntil([&] {
            const auto text = screen(term);
            inlinePrediction = text.find(L"\nSTILL_PREDICTION_READY") != text.npos;
            return atPrompt() && (inlinePrediction || text.find(L"\nSTILL_PREDICTION_DISABLED") != text.npos);
        }, "Check the native PSReadLine prediction settings and seed history");
        if (inlinePrediction) {
            const auto promptColumn = term.frame().cursor.viewport_x;
            term.key(GHOSTTY_KEY_C, 0, GHOSTTY_KEY_ACTION_PRESS, "c", 'c');
            term.key(GHOSTTY_KEY_D, 0, GHOSTTY_KEY_ACTION_PRESS, "d", 'd');
            waitUntil([&] {
                const auto& frame = term.frame();
                if (!frame.cursor.viewport_has_value) return false;
                const auto& row = frame.rows.at(frame.cursor.viewport_y);
                std::wstring suggestion;
                for (size_t i = frame.cursor.viewport_x; i < row.size(); ++i) suggestion += row[i].text;
                return suggestion.starts_with(L" .; # STILL_PREDICTION");
            }, "PowerShell 7 displays a history suggestion after typed cd");
            key(term, GHOSTTY_KEY_BACKSPACE);
            key(term, GHOSTTY_KEY_BACKSPACE);
            waitUntil([&] {
                const auto cursor = term.frame().cursor;
                return cursor.viewport_has_value && cursor.viewport_x == promptColumn;
            }, "Erase the two typed characters from the predicted draft");
        }
        command(term, L"Set-PSReadLineOption -HistorySaveStyle SaveNothing; "
                      L"Set-PSReadLineKeyHandler -Key UpArrow -Function HistorySearchBackward; "
                      L"[Microsoft.PowerShell.PSConsoleReadLine]::AddToHistory('cd .'); 'STILL_HISTORY_READY'");
        waitUntil([&] { return atPrompt() && screen(term).find(L"\nSTILL_HISTORY_READY") != std::wstring::npos; },
                  "Seed PowerShell history for prefix search");
        const auto column = term.frame().cursor.viewport_x;
        term.key(GHOSTTY_KEY_C, 0, GHOSTTY_KEY_ACTION_PRESS, "c", 'c');
        key(term, GHOSTTY_KEY_ARROW_UP);
        waitUntil([&] {
            const auto cursor = term.frame().cursor;
            return cursor.viewport_has_value && cursor.viewport_x == column + 4;
        }, "PowerShell history search places the cursor after the recalled command");
        for (int i = 0; i < 4; ++i) key(term, GHOSTTY_KEY_BACKSPACE);
        waitUntil([&] { return term.frame().cursor.viewport_x == column; }, "Clear recalled command");
        term.key(GHOSTTY_KEY_BRACKET_LEFT, 0, GHOSTTY_KEY_ACTION_PRESS, "[", '[');
        waitUntil([&] {
            return term.frame().cursor.viewport_x == column + 1 && screen(term).find(L"[]") != std::wstring::npos;
        }, "Still pairs brackets and places the cursor inside");
        key(term, GHOSTTY_KEY_BACKSPACE);
        waitUntil([&] { return term.frame().cursor.viewport_x == column; }, "Backspace removes an empty pair");
        term.key(GHOSTTY_KEY_C, 0, GHOSTTY_KEY_ACTION_PRESS, "c", 'c');
        key(term, GHOSTTY_KEY_F7);
        waitUntil([&] { return screen(term).find(L"History  c") != std::wstring::npos; }, "Filter F7 history");
        key(term, GHOSTTY_KEY_ENTER);
        waitUntil([&] { return atPrompt() && term.frame().cursor.viewport_x == column + 4; },
                  "F7 inserts the selected command without running it");
        key(term, GHOSTTY_KEY_ESCAPE);
        waitUntil([&] { return term.frame().cursor.viewport_x == column; }, "Escape clears a recalled draft");
        const auto folder = dir.parent_path() / L"StillJumpFixture";
        require(std::filesystem::create_directory(folder), "Create a bare folder name for PowerShell");
        command(term, L"StillJumpFixture");
        waitUntil([&] { return atPrompt() && term.directory() == folder.wstring(); },
                  "A bare directory name changes the working directory");
        command(term, L"..");
        waitUntil([&] { return atPrompt() && term.directory() == dir.parent_path().wstring(); },
                  "Two dots return to the parent directory");
        if (config.pwshZoxide) {
            command(term, L"z StillJumpFixture");
            try {
                waitUntil([&] { return atPrompt() && term.directory() == folder.wstring(); },
                          "Zoxide resolves a previously visited folder");
            } catch (...) {
                std::cerr << narrow(screen(term)) << std::endl;
                throw;
            }
        }
    }
    command(term, shell == Shell::Bash ? L"cd -- '" + dir.generic_wstring() + L"'" :
            L"Set-Location -LiteralPath '" + dir.wstring() + L"'");
    waitUntil([&] { return atPrompt() && _wcsicmp(term.directory().c_str(), dir.c_str()) == 0; },
              "The shell reports a working directory containing spaces, Unicode, percent, and hash characters");
    command(term, shell == Shell::Bash ? L"echo running; sleep 1; seq 1 28; false" :
            L"[Console]::WriteLine('running'); Start-Sleep -Seconds 1; 1..28; Write-Error 'probe' -ErrorAction Ignore");
    try {
        waitUntil([&] {
            return term.needsCloseConfirmation(ConfirmCloseSurface::Running) &&
                !term.needsCloseConfirmation(ConfirmCloseSurface::Never) &&
                term.frame().cursor.visual_style == GHOSTTY_CURSOR_STYLE_BLOCK;
        }, "The shell marks command execution and restores the default block cursor");
    } catch (...) {
        term.scroll(-18);
        std::cerr << narrow(screen(term)) << '\n';
        throw;
    }
    waitUntil([&] { return atPrompt() && screen(term).find(L"28") != std::wstring::npos; },
              "A failed command returns to the prompt and restores the prompt cursor");
    if (shell == Shell::Bash)
        require(screen(term).find(L"STILL-BASH (1)>") != std::wstring::npos,
                "The Bash login profile and its prompt hooks still receive the failed command status");
    term.scroll(-1, true);
    const auto previous = screen(term);
    if (term.frame().cursor.viewport_has_value || previous.find(L"running") == std::wstring::npos)
        std::cerr << "Previous viewport:\n" << narrow(previous);
    require(!term.frame().cursor.viewport_has_value && previous.find(L"running") != std::wstring::npos,
            "Previous prompt jumps across command output");
    term.scroll(1, true);
    require(term.frame().cursor.viewport_has_value, "Next prompt returns to the active prompt");
    if (promptCursor) {
        command(term, shell == Shell::Bash ? L"sleep 1" : L"Start-Sleep -Seconds 1");
        waitUntil([&] { return term.frame().cursor.visual_style == GHOSTTY_CURSOR_STYLE_BLOCK; },
                  "A command that produces no output restores the default cursor while it runs");
        waitUntil(atPrompt, "A silent command also restores the next prompt cursor");
        command(term, shell == Shell::Bash ? L"printf '\\033[4 q'; echo foreground; sleep 1" :
                L"[Console]::WriteLine(\"$([char]27)[4 qforeground\"); Start-Sleep -Seconds 1");
        waitUntil([&] {
            const auto& cursor = term.frame().cursor;
            return cursor.visual_style == GHOSTTY_CURSOR_STYLE_UNDERLINE && !cursor.blinking;
        }, "A foreground application can request a steady underline cursor");
        waitUntil(atPrompt, "The next prompt restores the blinking bar after a foreground application");
    }
    key(term, GHOSTTY_KEY_ENTER);
    constexpr std::wstring_view draft = L"cd STILL_DRAFT";
    require(term.paste(draft, false) == PasteResult::Queued, "Queue an unsubmitted draft");
    waitUntil([&] { return screen(term).find(L"STILL_DRAFT") != std::wstring::npos; },
              "The integrated shell accepts input after empty Enter");
    if (shell != Shell::Bash) {
        const auto end = term.frame().cursor.viewport_x;
        {
            const auto& frame = term.frame();
            const auto& row = frame.rows.at(frame.cursor.viewport_y);
            for (size_t i = end - draft.size(); i < end; ++i)
                require(row[i].background == frame.background, "PowerShell command and arguments match the terminal background");
        }
        for (size_t i = 0; i < draft.size(); ++i) key(term, GHOSTTY_KEY_BACKSPACE);
        waitUntil([&] { return term.frame().cursor.viewport_x + draft.size() == end; }, "Erase the draft with Backspace");
        const auto& frame = term.frame();
        const auto cursor = frame.cursor;
        const auto& row = frame.rows.at(cursor.viewport_y);
        for (size_t i = cursor.viewport_x; i < std::min(row.size(), size_t{end}); ++i)
            require(row[i].background == frame.background, "Erased PowerShell input matches the terminal background");
        require(term.paste(draft, false) == PasteResult::Queued, "Queue the draft again");
        waitUntil([&] { return term.frame().cursor.viewport_x == end; }, "Re-enter the draft after erasing it");
    }
    const auto draftedColumn = term.frame().cursor.viewport_x;
    key(term, GHOSTTY_KEY_C, GHOSTTY_MODS_CTRL);
    waitUntil([&] { return atPrompt() && term.frame().cursor.viewport_x < draftedColumn; },
              "Ctrl+C clears the draft and returns to the prompt");
    command(term, L"exit");
    waitUntil([&] { return term.finished(); }, "The integrated shell accepts input after Ctrl+C");
}

void testKittyGraphics(HWND window, const Config& config) {
    Terminal term(window, 16, config, config.directory);
    require(TerminalTestAccess::resizeGrid(term, 20, 6), "Resize grid for Kitty graphics");
    const auto write = [&](std::string_view bytes) { TerminalTestAccess::output(term, bytes); };
    write("\x1b_Gi=1,a=T,t=d,f=32,s=1,v=1,c=2,r=2,C=1,q=2,m=1;ECAw");
    write("\x1b\\");
    write("\x1b_Gm=0;gA==\x1b\\");
    const auto published = term.frame().imageBatch;
    require(published && published->placements.size() == 1, "Kitty joins chunks and publishes the completed placement");
    const auto& main = published->placements;
    require(main[0].width == 16 && main[0].height == 32, "Kitty sizes the image to the requested cells");
    require(main[0].pixels->bgra == std::vector<uint8_t>{24, 16, 8, 128},
            "Kitty premultiplies RGBA for the renderer");
    const auto first = main[0].generation;
    write("\x1b_Gi=1,a=T,t=d,f=24,s=1,v=1,c=2,r=2,C=1,q=2;AP8A\x1b\\");
    write("\x1b[HREPLACED");
    TerminalTestAccess::failFrame(term);
    require(term.frame().imageBatch == published, "A failed frame keeps the published Kitty placement batch");
    waitUntil([&] { return term.frame().imageBatch != published; }, "Retry publishes the replacement Kitty batch");
    require(term.frame().images().size() == 1 && term.frame().images()[0].generation != first &&
            term.frame().images()[0].pixels->bgra == std::vector<uint8_t>{0, 255, 0, 255},
            "Replacing pixels under the same Kitty image ID invalidates the bitmap cache");
    write("\x1b[?1049h\x1b[H");
    require(term.frame().images().empty(), "Entering the alternate screen hides primary screen placements");
    write("\x1b_Gi=1,a=T,t=d,f=100,C=1,q=2,z=3;"
          "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAAEElEQVR4AQEFAPr/AAD/AIADggGAMsNPhgAAAABJRU5ErkJggg=="
          "\x1b\\");
    require(term.frame().images().size() == 1 && term.frame().images()[0].layer == GHOSTTY_IMAGE_LAYER_ABOVE_TEXT &&
            term.frame().images()[0].pixels->bgra == std::vector<uint8_t>{0, 128, 0, 128},
            "Kitty decodes PNG and preserves the placement's layer");
    write("\x1b_Ga=d,d=I,i=1,q=2;\x1b\\");
    require(term.frame().images().empty(), "Kitty deletes an image and its placements");
    write("\x1b[?1049l");
    require(term.frame().images().size() == 1, "Exiting the alternate screen restores the primary image");
    write("\x1b[?2026h\x1b_Ga=d,d=I,i=1,q=2;\x1b\\");
    require(term.frame().images().size() == 1, "Synchronized output holds the previous image snapshot");
    write("\x1b[?2026l");
    require(term.frame().images().empty(), "Ending synchronized output publishes the updated image snapshot");
    write("\x1b[H\x1b_Gi=2,a=T,t=d,f=24,s=1,v=1,c=2,r=2,C=1,q=2;/wAA\x1b\\");
    require(TerminalTestAccess::resizeGrid(term, 24, 7, 9, 18) && term.frame().images().size() == 1 &&
            term.frame().images()[0].width == 18 && term.frame().images()[0].height == 36,
            "Kitty cell placement follows the resized pane's pixel geometry");
    write("\x1b[7;1H\r\n\r\n\r\n");
    require(term.frame().images().empty(), "Kitty omits placements outside the active viewport");
    term.scroll(-20);
    require(term.frame().images().size() == 1, "Kitty images reappear when scrolling back to their rows");
}

void testUnicodeSelection(HWND window, const Config& config) {
    Terminal term(window, 17, config, config.directory);
    require(TerminalTestAccess::resizeGrid(term, 30, 5), "Resize grid for Unicode selection");
    constexpr std::wstring_view sample = L"中한あe\u0301 👩\u200d💻 🇨🇳 ✈\ufe0f <&>";
    TerminalTestAccess::output(term, "\x1b[38;2;12;34;56;48;2;78;90;12m" +
        narrow(sample.substr(0, sample.size() - 3)) + "\x1b[31m<&>\x1b[0m");
    const auto& row = term.frame().rows.front();
    require(row.at(0).text == L"中" && row.at(0).width == 2 && row.at(1).width == 0 &&
            row.at(2).text == L"한" && row.at(2).width == 2 && row.at(4).text == L"あ" &&
            row.at(6).text == L"e\u0301" && row.at(6).width == 1 &&
            row.at(8).text == L"👩\u200d💻" && row.at(8).width == 2 &&
            row.at(11).text == L"🇨🇳" && row.at(11).width == 2 &&
            row.at(14).text == L"✈\ufe0f" && row.at(14).width == 2,
            "Combining marks, ZWJ emoji, flags and variation selectors occupy complete graphemes");
    require(row.at(0).foreground == 0x0c2238 && row.at(0).background == 0x4e5a0c,
            "A Unicode grapheme retains its explicit RGB foreground and background");
    term.select(0, 0, true);
    term.select(20 * 8 - 1, 0, false);
    std::string html;
    const auto plain = term.copy(&html);
    require(plain == sample, "Plain copy preserves whole Unicode graphemes");
    require(term.keyboardSelection({0, 0}, CopyShape::Character, true) &&
            term.keyboardSelection({8, 0}, CopyShape::Character) && term.copy() == sample.substr(0, 11),
            "Keyboard copy preserves wide text and the full emoji at the endpoint");
    char ansiRed[16]{};
    std::snprintf(ansiRed, sizeof(ansiRed), "color: #%06x", config.ansi[1]);
    require(html.find("&lt;&amp;&gt;") != html.npos && html.find("&#128105;&#8205;&#128187;") != html.npos &&
            html.find("color: rgb(12, 34, 56)") != html.npos && html.find(ansiRed) != html.npos,
            "Rich copy escapes HTML and supplies Unicode and inline RGB and palette colors");
    term.endSelectionGesture();
    term.select(20 * 8 - 1, 0, true);
    term.select(0, 0, false);
    require(term.copy() == sample, "A right-to-left drag selects the same complete graphemes");
    term.endSelectionGesture();

    TerminalTestAccess::output(term, "\r\nline 1\r\nline 2\r\nline 3\r\nline 4\r\nline 5\r\nline 6");
    const auto bottom = term.frame().scrollbar.offset;
    term.select(6 * 8 - 1, 16, true);
    term.select(0, -16, false, false, -1);
    require(term.frame().scrollbar.offset + 1 == bottom && term.copy() == L"line 1\nline 2\nline 3",
            "Dragging above the pane scrolls one row and extends the selection into history");
    term.endSelectionGesture();
    term.selectAll();
    require(term.copy().find(sample) != std::wstring::npos && term.copy().find(L"line 6") != std::wstring::npos,
            "Select All reaches the retained history and current output");
    const auto exported = term.exportOutput(OutputRange::Selection, GHOSTTY_FORMATTER_FORMAT_HTML);
    require(exported.find("&lt;&amp;&gt;") != std::string::npos && exported.find("line 6") != std::string::npos,
            "Export formats the selected history as escaped HTML");
    Terminal grid(window, 19, config, config.directory);
    require(TerminalTestAccess::resizeGrid(grid, 10, 5), "Resize grid for selection shape checks");
    TerminalTestAccess::output(grid, "abcdefgh\r\nABCDEFGH");
    grid.select(0, 0, true);
    grid.select(4 * 8 - 1, 16, false, false, 0, false, true);
    require(grid.copy() == L"abcd\nABCD", "Rectangular drag copies matching columns from each row");
    grid.endSelectionGesture();
    grid.select(2 * 8, 16, true, false, 0, true);
    require(grid.copy() == L"ABCDEFGH", "A line gesture selects the full row");
    Terminal command(window, 25, config, config.directory);
    require(TerminalTestAccess::resizeGrid(command, 30, 6), "Resize grid for semantic command selection");
    TerminalTestAccess::output(command, "\x1b]133;P;k=i\x07prompt> \x1b]133;B\x07test-command\r\n"
        "\x1b]133;C\x07" "first output\r\nsecond output\r\n"
        "\x1b]133;D;0\x07\x1b]133;P;k=i\x07prompt> \x1b]133;B\x07");
    require(command.keyboardSelection({4, 1}, CopyShape::Character, true) &&
            command.keyboardSelection({0, 1}, CopyShape::Character) && command.copy() == L"first",
            "Keyboard selection includes both endpoints when moving backwards");
    require(command.keyboardSelection({0, 1}, CopyShape::Rectangle, true) &&
            command.keyboardSelection({2, 2}, CopyShape::Rectangle) && command.copy() == L"fir\nsec",
            "Keyboard rectangle covers matching columns across rows");
    require(command.lastOutput(true) && command.commandInput() == L"test-command" &&
            command.copy() == L"first output\nsecond output", "Keyboard selection uses the previous completed output");
    require(command.trackCommandOutput({1, 1}), "The clicked cell resolves to a command's output");
    require(command.commandInput() == L"test-command", "Command input omits the shell prompt and output");
    const auto output = narrow(command.copy(nullptr, true));
    require(output == "first output\nsecond output",
            ("Copy This Command's Output omits command text and adjacent prompts. Actual bytes: [" + output + "]").c_str());
}

void testThemeRegistry() {
    Config config;
    for (const auto& preset : loadThemes()->entries) {
        applyAppearance(config, {{L"theme", preset.key}});
        require(&config.preset() == &preset && static_cast<const ThemeColors&>(config) == preset.colors,
                "Each theme key resolves to its own preset without stale overrides");
        Settings values{{L"theme", preset.key}};
        for (size_t i = 0; i < ThemeColorCount; ++i) values.emplace_back(themeColorKey(i), L"#123456");
        applyAppearance(config, values);
        for (size_t i = 0; i < ThemeColorCount; ++i)
            require(themeColorAt(config, i) == 0x123456, "Every settings color role accepts an override");
    }
    applyAppearance(config, {{L"theme", L"STILL-LIGHT"}, {L"ANSI-15", L"invalid"},
                             {L"ansi-15", L"000000"}, {L"ansi-15", L"123456"}});
    require(config.ansi[15] == 0 && config.background == 0xf8f5ef && !isThemeColorKey(L"ansi-16") &&
            !isThemeColorKey(L"ansi-00"), "Theme keys ignore case and the first valid color override wins");
    applyAppearance(config, {{L"theme", L"unknown"}});
    require(config.colorOverrides.empty() && static_cast<const ThemeColors&>(config) == ThemeColors{},
            "Unknown themes restore the default colors");
}

void testLiveTheme(HWND window, Config config) {
    Terminal term(window, 17, config, config.directory);
    require(TerminalTestAccess::resizeGrid(term, 12, 4), "Resize terminal for theme regression");
    const auto feed = [&](std::string_view value) { TerminalTestAccess::output(term, value); };
    feed("\x1b[31mR\x1b[32mG\x1b[38;2;10;20;30mT\x1b[0m");
    const auto& dark = term.frame();
    require(dark.background == config.background && dark.cursorColor == config.cursor &&
            dark.rows[0][0].foreground == config.ansi[1] && dark.rows[0][1].foreground == config.ansi[2],
            "A new terminal starts with the dark preset cursor and ANSI palette");
    feed("\x1b]4;1;#123456\x07");
    require(term.frame().rows[0][0].foreground == 0x123456, "OSC 4 changes an existing indexed cell");
    applyAppearance(config, {{L"theme", L"still-light"}, {L"foreground", L"#223344"}});
    term.applyLiveConfig(config, true);
    const auto& light = term.frame();
    require(light.background == config.background && light.foreground == 0x223344 &&
            light.cursorColor == config.cursor && light.cursorText == config.cursorText &&
            light.rows[0][0].foreground == 0x123456 && light.rows[0][1].foreground == config.ansi[2] &&
            light.rows[0][2].foreground == 0x0a141e,
            "Live themes recolor indexed output while preserving OSC and truecolor");
    feed("\x1b]104;1\x07");
    require(term.frame().rows[0][0].foreground == config.ansi[1], "OSC 104 restores the active preset ANSI color");
    term.select(0, 0, true);
    term.select(16, 0, false);
    const auto& selected = term.frame().rows[0][0];
    require(selected.selected && selected.background == config.selectionBackground &&
            selected.foreground == config.selectionForeground, "Selection uses the active theme's color pair");
}

void testTerminalReports(HWND window, Config config) {
    config.background = 0x15171b;
    config.answerback = "Still test";
    config.allowWindowResize = true;
    Terminal term(window, 18, config, config.directory);
    const auto feed = [&](std::string_view value) { TerminalTestAccess::output(term, value); };
    const auto reply = [&] { return TerminalTestAccess::takeInput(term); };
    feed("\x1b[?996n\x1b[>q\x05");
    require(reply() == "\x1b[?997;1n", "The terminal reports its dark background");
    require(reply().find("Still Terminal ") != std::string::npos, "XTVERSION reports the host application");
    require(reply() == "Still test", "ENQ returns the configured printable answerback");
    config.background = 0xffffff;
    term.applyLiveConfig(config, true);
    require(reply().empty(), "Unsubscribed terminals receive no unsolicited scheme reports");
    feed("\x1b[?2031h");
    static_cast<void>(reply());
    config.background = 0;
    term.applyLiveConfig(config, true);
    require(reply() == "\x1b[?997;1n", "Subscribed applications receive the changed scheme");
    term.applyLiveConfig(config, true);
    require(reply().empty(), "Repeated settings do not duplicate a scheme report");
    feed("\x1b[8;36;100t");
    require(!term.takeWindowResizeRequest(), "An unfocused pane cannot request a window resize");
    term.focus(true);
    feed("\x1b[8;36;100t");
    const auto resize = term.takeWindowResizeRequest();
    require(resize && resize->rows == 36 && resize->columns == 100 && !term.takeWindowResizeRequest(),
            "A focused pane delivers one typed resize request");
}

void testProgramStatus(HWND window, const Config& config) {
    Terminal term(window, 20, config, config.directory);
    const auto feed = [&](std::string_view value) { TerminalTestAccess::output(term, value); };
    feed("\x1b]133;P;k=i\x07\x1b]133;B\x07\x1b]133;C\x07");
    require(term.programSummary().label == L"Command running", "Shell output marks a command as running");
    feed("\x1b]7501;state=working:id=build:progress=40\x07"
         "\x1b]7501;state=blocked:kind=question:id=build/test:msg=QXBwbHk/\x07");
    require(term.programSummary().label.find(L"Question pending") == 0, "A blocked task outranks working tasks");
    feed("\x1b]7501;state=clear:id=build\x07");
    require(term.programSummary().label == L"Command running", "Clearing a task also clears its descendants");
    feed("\x1b]133;D;7\x07\x1b]133;P;k=i\x07");
    require(term.programSummary().label == L"Command exited 7", "A new prompt preserves the last command failure");
    feed("\x1b]133;B\x07\x1b]133;C\x07\x1b]133;D;0\x07\x1b]133;P;k=i\x07");
    require(term.programSummary().label == L"Command completed", "A successful command replaces the previous failure");
    ProgramStatus timed;
    GhosttyTerminalSemanticPrompt event{};
    event.kind = GHOSTTY_SEMANTIC_PROMPT_OUTPUT_START;
    const auto start = ProgramStatus::Clock::now();
    timed.updateCommand(event, start);
    event.kind = GHOSTTY_SEMANTIC_PROMPT_COMMAND_END;
    event.has_exit_code = true;
    timed.updateCommand(event, start + std::chrono::seconds(3));
    require(timed.summary(false).label == L"3s · Command completed", "A slow command reports elapsed seconds");
    using State = ProgramStatus::CommandState;
    require(timed.takeLongCommand() == State::None && timed.summary(false).command == State::Succeeded,
            "Short commands update the glyph without a notification");
    for (const auto code : {0, 1}) {
        event.kind = GHOSTTY_SEMANTIC_PROMPT_OUTPUT_START;
        timed.updateCommand(event, start);
        require(timed.summary(false).command == State::Running, "A new command resets the previous glyph");
        event.kind = GHOSTTY_SEMANTIC_PROMPT_COMMAND_END;
        event.exit_code = code;
        timed.updateCommand(event, start + std::chrono::seconds(10));
        const auto expected = code ? State::Failed : State::Succeeded;
        require(timed.summary(false).command == expected && timed.takeLongCommand() == expected &&
                timed.takeLongCommand() == State::None, "A long command signals its result once at ten seconds");
    }
    feed("\x1b" "c");
    require(term.programSummary().label.empty(), "A full reset removes status from the previous terminal state");
}

void testScrollbackLineLimit(HWND window, Config config) {
    config.scrollback = 64 * 1024 * 1024;
    config.scrollbackLines = 0;
    Terminal unlimited(window, 26, config, config.directory);
    config.scrollbackLines = 100;
    Terminal limited(window, 27, config, config.directory);
    const std::string_view line = "The line cap should trim whole pages of terminal history.\r\n";
    std::string stream;
    for (unsigned count = 0; count < 4000; ++count) stream += line;
    TerminalTestAccess::output(unlimited, stream);
    TerminalTestAccess::output(limited, stream);
    require(TerminalTestAccess::historyRows(unlimited) > 3000 &&
            TerminalTestAccess::historyRows(limited) < 2000 &&
            limited.exportOutput(OutputRange::Viewport, GHOSTTY_FORMATTER_FORMAT_PLAIN).find(line.substr(0, 20))
                != std::string::npos,
            "The line limit trims whole historical pages without losing current output");
}

int runInputProbe() {
    const auto input = GetStdHandle(STD_INPUT_HANDLE);
    const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
    const auto requested = environment(L"STILL_PROBE_VT");
    const bool interrupt = requested == L"interrupt";
    const DWORD mode = requested == L"off" ? 0 : ENABLE_VIRTUAL_TERMINAL_INPUT;
    if (!SetConsoleMode(input, ENABLE_EXTENDED_FLAGS | mode) ||
        !SetConsoleMode(output, ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING) ||
        !SetConsoleOutputCP(CP_UTF8)) return 2;
    std::ofstream events(std::filesystem::path(L"input-events.txt"));
    if (!events || environment(L"STILL_PROBE_PROFILE") != L"active") return 3;
    constexpr char query[] = "\x1b]52;c;?\x07\x1b_Gi=125,a=q,t=d,f=24,s=1,v=1;/wAA\x1b\\";
    constexpr char ready[] = "\x1b[?2004h\x1b[?1002h\x1b[?1006h\x1b]52;c;5Lit5paH\x07"
                             "\x1b_Gi=126,a=T,t=d,f=24,s=1,v=1,q=2,C=1;/wAA\x1b\\"
                             "\x1b[38;2;12;34;56;48;2;78;90;12mSTILL_INPUT_READY\x1b[0m\r\n"
                             "中e\u0301👩\u200d💻!\r\n";
    DWORD count = 0;
    constexpr char kitty[] = "\x1b[>1u";
    constexpr char interruptReady[] = "\x1b[?2004hSTILL_INPUT_READY\r\n";
    if (requested == L"kitty" && !WriteFile(output, kitty, sizeof(kitty) - 1, &count, nullptr)) return 4;
    if (mode && !interrupt && !WriteFile(output, query, sizeof(query) - 1, &count, nullptr)) return 4;
    const std::string_view greeting = interrupt ? interruptReady : ready;
    if (!WriteFile(output, greeting.data(), static_cast<DWORD>(greeting.size()), &count, nullptr)) return 4;
    size_t matched = 0;
    size_t pasteBegin = 0;
    INPUT_RECORD records[128];
    while (ReadConsoleInputW(input, records, static_cast<DWORD>(std::size(records)), &count)) {
        for (const auto& record : std::span(records, count)) {
            if (record.EventType != KEY_EVENT) continue;
            const auto& key = record.Event.KeyEvent;
            const auto character = key.uChar.UnicodeChar;
            // A console input record can represent more than one press of the same key.
            for (WORD repeat = 0; key.bKeyDown && repeat < key.wRepeatCount; ++repeat) {
                if (interrupt && pasteBegin < PasteBegin.size()) {
                    if (character == PasteBegin[pasteBegin]) {
                        if (++pasteBegin == PasteBegin.size()) {
                            constexpr char opened[] = "STILL_PASTE_OPEN\r\n";
                            DWORD written = 0;
                            if (!WriteFile(output, opened, sizeof(opened) - 1, &written, nullptr)) return 4;
                            while (!std::filesystem::exists(L"input-read-ready")) Sleep(10);
                        }
                    } else if (character) {
                        pasteBegin = character == PasteBegin.front() ? 1 : 0;
                    }
                }
                if (character == ProbeEnd[matched]) {
                    if (++matched == ProbeEnd.size()) return events.good() ? 0 : 5;
                } else if (character) {
                    matched = character == ProbeEnd.front() ? 1 : 0;
                }
            }
            events << key.wVirtualKeyCode << ' ' << key.dwControlKeyState << ' '
                   << static_cast<unsigned>(character) << ' ' << (key.bKeyDown != FALSE) << ' ' << key.wRepeatCount << '\n';
        }
    }
    return 6;
}

int runKittyPasteProbe() {
    const auto input = GetStdHandle(STD_INPUT_HANDLE);
    const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!SetConsoleMode(input, ENABLE_EXTENDED_FLAGS | ENABLE_VIRTUAL_TERMINAL_INPUT) ||
        !SetConsoleMode(output, ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) return 2;
    constexpr std::string_view ready = "\x1b[?5522hSTILL_KITTY_PASTE_READY";
    DWORD count = 0;
    if (!WriteFile(output, ready.data(), static_cast<DWORD>(ready.size()), &count, nullptr)) return 3;
    std::string received;
    bool requested = false;
    for (INPUT_RECORD record{}; ReadConsoleInputW(input, &record, 1, &count);) {
        if (!count || record.EventType != KEY_EVENT || !record.Event.KeyEvent.bKeyDown) continue;
        const auto character = record.Event.KeyEvent.uChar.UnicodeChar;
        if (!character || character > 127) continue;
        received.push_back(static_cast<char>(character));
        if (received.size() > 4096) return 4;
        if (!received.ends_with("\x1b\\")) continue;
        if (!requested) {
            if (received.find("status=DONE") == received.npos) continue;
            const auto begin = received.find("pw=");
            if (begin == received.npos) return 5;
            const auto end = received.find_first_of(":;\x1b", begin + 3);
            if (end == received.npos) return 5;
            const auto request = "\x1b]5522;type=read:name=UGFzdGUgZXZlbnQ=:pw=" +
                received.substr(begin + 3, end - begin - 3) + ";dGV4dC9wbGFpbg==\x1b\\";
            if (!WriteFile(output, request.data(), static_cast<DWORD>(request.size()), &count, nullptr)) return 6;
            requested = true;
            received.clear();
        } else if (received.find("status=DONE") != received.npos) {
            return received.find(";5Lit5paH\x1b\\") != received.npos ? 0 : 7;
        } else if (received.find("status=EPERM") != received.npos) {
            return 8;
        }
    }
    return 9;
}

constexpr std::string_view GraphicsQueries =
    "\x1b_Gi=125,a=q,t=d,f=24,s=1,v=1;/wAA\x1b\\"
    "\x1b_Gi=126,a=q,e=T,U=1,C=1\x1b\\\x1b[c\x1b[?1;1;0S"
    "\x1b]1337;Capabilities\x1b\\\x1b]1337;ReportCellSize\x1b\\";
constexpr std::string_view GraphicsImages =
    "\x1bP0;1q\"1;1;1;1#1;2;100;0;0@\x1b\\"
    "\x1b]1337;File=inline=1;width=1;height=1:"
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVQIHWP4z8DwHwAFgAI/ScLbdwAAAABJRU5ErkJggg==\x07";

int runGraphicsProbe() {
    const auto input = GetStdHandle(STD_INPUT_HANDLE);
    const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!SetConsoleMode(input, ENABLE_EXTENDED_FLAGS | ENABLE_VIRTUAL_TERMINAL_INPUT) ||
        !SetConsoleMode(output, ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) return 2;
    const auto write = [&](std::string_view bytes) {
        DWORD count = 0;
        return WriteFile(output, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) &&
               count == bytes.size();
    };
    std::ofstream replies("graphics-replies.txt", std::ios::binary);
    if (!replies || environment(L"TERM_FEATURES") != L"SxF" || !write(GraphicsQueries)) return 3;
    std::string received;
    bool ready = false;
    size_t matched = 0;
    DWORD count = 0;
    for (INPUT_RECORD record{}; ReadConsoleInputW(input, &record, 1, &count);) {
        if (!count || record.EventType != KEY_EVENT || !record.Event.KeyEvent.bKeyDown) continue;
        const auto c = record.Event.KeyEvent.uChar.UnicodeChar;
        if (!ready && c) {
            received.push_back(static_cast<char>(c));
            if (received.size() > 4096) return 4;
            constexpr std::string_view cell = "\x1b]1337;ReportCellSize=";
            const auto report = received.find(cell);
            if (report == received.npos || received.find("\x1b\\", report + cell.size()) == received.npos) continue;
            const auto kitty = received.find("\x1b_Gi=125;OK\x1b\\");
            const auto sixel = received.find("\x1b[?62;4;22c");
            if (kitty == received.npos || sixel == received.npos || kitty > sixel ||
                received.find("\x1b[?1;0;256S") == received.npos ||
                received.find("\x1b]1337;Capabilities=SxF\x1b\\") == received.npos) return 5;
            if (!write(GraphicsImages)) return 6;
            CONSOLE_SCREEN_BUFFER_INFO info{};
            if (!GetConsoleScreenBufferInfo(output, &info)) return 7;
            replies << info.dwCursorPosition.X << ',' << info.dwCursorPosition.Y << '\n' << received;
            if (!write("STILL_GRAPHICS_READY")) return 8;
            ready = true;
            continue;
        }
        if (c == ProbeEnd[matched]) {
            if (++matched == ProbeEnd.size()) return replies.good() ? 0 : 5;
        } else if (c) {
            matched = c == ProbeEnd.front() ? 1 : 0;
        }
        if (c) replies.put(static_cast<char>(c));
    }
    return 6;
}

void testGraphicsTransport(HWND window, const Config& config, const std::filesystem::path& scratch) {
    std::wstring module(32768, L'\0');
    const auto size = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    require(size && size < module.size(), "Resolve graphics probe executable");
    module.resize(size);
    LaunchProfile profile{L"Graphics probe", module, L"--graphics-probe", scratch.wstring()};
    std::string output;
    Terminal probe(window, 9, config, profile.directory, std::nullopt, &profile);
    TerminalTestAccess::recordOutput(probe, output);
    probe.start();
    waitUntil([&] { return probe.finished() || screen(probe).find(L"STILL_GRAPHICS_READY") != std::wstring::npos; },
              "Graphics probe emits queries and images");
    require(!probe.finished(), "Graphics probe waits for terminal replies");
    waitUntil([&] { return probe.frame().images().size() == 2; }, "Both ConPTY image protocols reach the frame");
    const auto images = probe.frame().images();
    require(images.size() == 2 && images[0].pixels->bgra == std::vector<uint8_t>{0, 0, 255, 255} &&
            images[1].row == 1 && images[1].width == 8 && images[1].height == 8,
            "ConPTY displays both protocols selected after capability queries");
    require(probe.paste(ProbeEnd, false) == PasteResult::Queued, "Send graphics probe completion marker");
    waitUntil([&] { return probe.finished(); }, "Graphics probe reads its replies");
    require(probe.status() == L"Graphics probe exited (0).", "Graphics probe exits successfully");
    std::ifstream file(scratch / L"graphics-replies.txt", std::ios::binary);
    std::string cursor;
    std::getline(file, cursor);
    const std::string replies{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    const auto printWire = [](std::string_view label, std::string_view bytes) {
        std::cerr << label;
        for (unsigned char c : bytes) {
            if (c >= 32 && c < 127) std::cerr << c;
            else std::cerr << '<' << static_cast<unsigned>(c) << '>';
        }
        std::cerr << '\n';
    };
    printWire("ConPTY output: ", output);
    printWire("Child replies: ", replies);
    std::cerr << "Child cursor after images: " << cursor << '\n';
    require(replies.find("\x1b_Gi=126,e=T,C=1,U=1;OK\x1b\\") != replies.npos,
            "Kitty features are reported through ConPTY");
    require(cursor == "1,1", "ConPTY synchronizes its cursor after the Sixel and iTerm2 images");
}

void testSlowImageJobs(HWND window, const Config& config) {
    Terminal one(window, 10, config, L""), two(window, 11, config, L"");
    constexpr std::string_view image = "\x1b]1337;File=inline=1;doNotMoveCursor=1:"
        "R0lGODlhAQABAIAAAAAAAAAA/ywAAAAAAQABAAACAkwBADs=\x07";
    constexpr auto variable = L"STILL_TEST_STALLED_IMAGE_WORKER";
    struct RestoreDelay {
        ~RestoreDelay() { SetEnvironmentVariableW(L"STILL_TEST_STALLED_IMAGE_WORKER", nullptr); }
    } restore;
    require(SetEnvironmentVariableW(variable, L"1") != FALSE, "Enable the stalled decoder fixture");
    const auto start = GetTickCount64();
    TerminalTestAccess::output(one, std::string(image) + "\x1b[2;1HMEDIA_ONE");
    TerminalTestAccess::output(two, std::string(image) + "\x1b[2;1HMEDIA_TWO");
    require(screen(one).find(L"MEDIA_ONE") != std::wstring::npos &&
            screen(two).find(L"MEDIA_TWO") != std::wstring::npos && GetTickCount64() - start < 400,
            "Same-read text appears while both decoder processes are stalled");
    require(one.frame().images().empty() && two.frame().images().empty() &&
            one.frameDelay() && two.frameDelay(), "Stalled images stay pending without blocking either session");
    waitUntil([&] {
        one.frame();
        two.frame();
        return !one.frameDelay() && !two.frameDelay();
    }, "The watchdog retires both stalled decoder processes", 2500);
    require(SetEnvironmentVariableW(variable, nullptr) != FALSE, "Restore normal decoder execution");
    TerminalTestAccess::output(one, "\x1b[H" + std::string(image));
    waitUntil([&] { return !one.frame().images().empty(); }, "A healthy image can decode after both timeouts");
}

void testLargeDownload(HWND window, const Config& config) {
    Terminal term(window, 10, config, L"");
    const std::vector<uint8_t> bytes(still::ImageBytesPerSession, 0x5A);
    const auto encoded = still::graphics_protocol::encodeBase64(bytes);
    TerminalTestAccess::output(term, "\x1b]1337;File=:" + encoded + "\x07");
    TerminalTestAccess::output(term, "\x1b]1337;File=:QQ==\x07");
    auto download = term.takeDownload();
    require(download && download->bytes == bytes && !term.takeDownload(),
            "A full-size iTerm2 download survives a second request while its slot is occupied");
}

void testInlineGraphics(HWND window, const Config& config) {
    Terminal term(window, 10, config, L"");
    require(TerminalTestAccess::resizeGrid(term, 20, 6), "Resize grid for inline graphics");
    const auto write = [&](std::string_view bytes) { TerminalTestAccess::output(term, bytes); };
    write("\x1b[2;2H\x90" "0;1q\"1;1;9;2#2;1;120;50;100!9@\x9c");
    require(term.frame().images().size() == 1 && term.frame().images()[0].column == 1 &&
            term.frame().images()[0].pixels->bgra[2] == 255 && term.frame().images()[0].pixels->bgra[39] == 0,
            "Sixel parses C1 strings, the HLS palette, repeat counts and transparency");
    write("\x1b[2;2H\x1b[X");
    require(term.frame().images().size() == 1 && term.frame().images()[0].column == 2 &&
            term.frame().images()[0].sourceX == 8,
            "Erasing a Sixel cell leaves the part in the next cell");
    write("\x1b[2;2H\x1b[@");
    require(term.frame().images().size() == 1 && term.frame().images()[0].column == 3 &&
            term.frame().images()[0].sourceX == 8, "Inserting a character moves Sixel pixels without recropping");
    write("\x1b[P");
    require(term.frame().images().size() == 1 && term.frame().images()[0].column == 2,
            "Deleting a character shifts Sixel pixels back");
    write("\x1b[?1049h");
    require(term.frame().images().empty(), "The alternate screen starts without primary-screen Sixel images");
    write("\x1b[?1049l");
    require(term.frame().images().size() == 1, "Leaving the alternate screen restores primary-screen images");
    write("\x1b[H\x1b[2J\x1b]1337;MultipartFile=inline=1;width=1;height=1;doNotMoveCursor=1\x07");
    write("\x1b]1337;FilePart=R0lGODlhAQABAIAAAP8AAAAA/yH/C05FVFNDQVBFMi4wAwEAAAAh+QQEDwAAACwA\x1b\\");
    require(term.frame().images().empty(), "No iTerm2 image is shown before the end of a multipart transfer");
    write("\x1b]1337;FilePart=AAAAAQABAAACAkQBACH5BAQPAAAALAAAAAABAAEAAAICTAEAOw==\x07"
          "\x1b]1337;FileEnd\x1b");
    write("\\");
    waitUntil([&] { return !term.frame().images().empty(); }, "The multipart GIF finishes decoding");
    require(term.frame().images().size() == 1 && term.frame().images()[0].pixels->bgra[2] == 255 &&
            term.frameDelay() > 0, "iTerm2 joins multipart data and schedules animated GIF frames");
    waitUntil([&] {
        const auto images = term.frame().images();
        return !images.empty() && images[0].pixels->bgra[0] == 255;
    }, "The GIF advances without additional terminal output");
    write("\x1b]1337;File=name=Li5cY2hlY2sudHh0:QQ==\x07");
    const auto download = term.takeDownload();
    require(download && download->name == L".._check.txt" && download->bytes == std::vector<uint8_t>{'A'},
            "iTerm2 downloads preserve contents and strip path separators from the proposed name");
    write("\x1b]1337;MultipartFile=inline=0\x07\x1b]1337;FilePart=QQ==\x07"
          "\x1b]1337;FilePart=Qg==\x07\x1b]1337;FileEnd\x07");
    const auto parts = term.takeDownload();
    require(parts && parts->bytes == std::vector<uint8_t>{'A', 'B'},
            "iTerm2 can join independently encoded FilePart chunks");
    term.clearScreen();
    require(term.frame().images().empty(), "The clear-screen command removes the inline image");
    write("\x1bPtmux;\x1b\x1b]1337;File=inline=1;doNotMoveCursor=1:"
          "R0lGODlhAQABAIAAAAAAAAAA/ywAAAAAAQABAAACAkwBADs=\x07\x1b\\");
    waitUntil([&] { return !term.frame().images().empty(); }, "The tmux inline image finishes decoding");
    require(term.frame().images().size() == 1 && term.frame().images()[0].pixels->bgra[0] == 255,
            "The OSC 1337 payload inside tmux DCS passthrough is decoded");
    {
        Terminal wrap(window, 11, config, L"");
        require(TerminalTestAccess::resizeGrid(wrap, 4, 1), "Resize to one row for inline overwrite");
        TerminalTestAccess::output(wrap,
            "\x1b]1337;File=inline=1;width=4;height=1;preserveAspectRatio=0;doNotMoveCursor=1:"
            "R0lGODlhAQABAIAAAAAAAAAA/ywAAAAAAQABAAACAkwBADs=\x07");
        waitUntil([&] { return wrap.frame().images().size() == 1; }, "The inline image covers the one-row grid");
        TerminalTestAccess::output(wrap, "abcde");
        require(wrap.frame().images().empty(), "Text wrapping on the bottom row clears overwritten pixels");
        wrap.scroll(-1);
        require(screen(wrap).starts_with(L"abcd") && wrap.frame().images().empty(),
                "Scrollback cannot resurrect the overwritten image");
    }
    write("\x1b[H\x1b[2J\x1b]1337;File=inline=1:invalid\x18ok");
    require(term.frame().images().empty() && screen(term).starts_with(L"ok"),
            "Cancelling an OSC 1337 transfer leaves subsequent output intact");
    write("\x1b]7400;unhandled\x1b");
    write("]1337;File=:Qg==\x1b");
    write("\\");
    const auto following = term.takeDownload();
    require(following && following->bytes == std::vector<uint8_t>{'B'},
            "A custom OSC reaches Still after interrupting a delegated OSC across reads");
}

std::string encodeImageFixture(std::string_view bytes) {
    DWORD size = 0;
    constexpr auto flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    const auto* data = reinterpret_cast<const BYTE*>(bytes.data());
    require(CryptBinaryToStringA(data, static_cast<DWORD>(bytes.size()), flags, nullptr, &size) != FALSE,
            "Measure encoded image fixture");
    std::string result(size, '\0');
    require(CryptBinaryToStringA(data, static_cast<DWORD>(bytes.size()), flags, result.data(), &size) != FALSE,
            "Encode image fixture");
    result.resize(size);
    return result;
}

std::string makePdfFixture() {
    std::string pdf = "%PDF-1.4\n";
    const std::array<std::string_view, 4> objects{
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 32 32] /Resources << >> /Contents 4 0 R >>",
        "<< /Length 24 >>\nstream\n1 0 0 rg\n0 0 32 32 re\nf\nendstream"};
    std::string xref = "xref\n0 5\n0000000000 65535 f \n";
    for (size_t i = 0; i < objects.size(); ++i) {
        const auto offset = std::to_string(pdf.size());
        xref += std::string(10 - offset.size(), '0') + offset + " 00000 n \n";
        pdf += std::to_string(i + 1) + " 0 obj\n" + std::string(objects[i]) + "\nendobj\n";
    }
    return pdf + xref + "trailer\n<< /Size 5 /Root 1 0 R >>\nstartxref\n" +
           std::to_string(pdf.size()) + "\n%%EOF\n";
}

void testInlineMedia(HWND window, const Config& config, bool videoOnly) {
    Terminal session(window, 12, config, L"");
    const auto show = [&](std::string_view encoded) {
        TerminalTestAccess::output(session, "\x1b[H\x1b]1337;File=inline=1;doNotMoveCursor=1:" +
                                           std::string(encoded) + "\x07");
    };
    // Allow the worker its full watchdog interval plus process startup and frame publication.
    const auto waitForMedia = [&](const char* timeout, const char* missing) {
        waitUntil([&] {
            if (!session.frame().images().empty()) return true;
            require(session.frameDelay() != 0, missing);
            return false;
        }, timeout, still::MediaDecodeTimeoutMs + 1000);
    };
    if (!videoOnly) {
        show(encodeImageFixture(makePdfFixture()));
        waitForMedia("The PDF finishes decoding", "PDF decoding ended without publishing an image");
        const auto pdf = session.frame().images();
        require(!pdf.empty() && pdf[0].pixels->width >= 32 && pdf[0].pixels->bgra[2] == 255,
                "iTerm2 rasterizes the first PDF page in the terminal");
        return;
    }
    const auto reference = environment(L"STILL_TEST_INLINE_VIDEO");
    if (reference.empty()) return;
    std::ifstream input(std::filesystem::path(reference), std::ios::binary);
    require(static_cast<bool>(input), "Open the reference video");
    show(encodeImageFixture(std::string(std::istreambuf_iterator<char>(input), {})));
    waitForMedia("The video finishes decoding", "Video decoding ended without publishing an image");
    const auto video = session.frame().images();
    require(!video.empty() && session.frameDelay() > 0, "The reference video produces timed inline frames");
    const auto first = video[0].pixels;
    waitUntil([&] {
        const auto images = session.frame().images();
        return !images.empty() && images[0].pixels != first;
    }, "The inline video plays without additional terminal output");
}

void testFragmentedSnapshot(HWND window, const Config& config) {
    if (!Terminal::snapshotsAvailable()) return;
    Terminal source(window, 31, config, config.directory);
    auto bytes = source.saveSnapshot();
    require(bytes.size() > 4, "Create a snapshot without images");
    bytes.resize(bytes.size() - 4); // Replace the empty image table with one fragmented placement.
    const auto append = [&](uint32_t value) {
        for (unsigned shift = 0; shift < 32; shift += 8) bytes.push_back(static_cast<uint8_t>(value >> shift));
    };
    constexpr uint32_t strips = 16384;
    for (auto n : {1u, 8u, strips, 8u, 16u, 1u, 1u, 1u, 0xffffffffu, strips}) append(n);
    for (uint32_t y = 0; y < strips; ++y) {
        for (auto n : {0u, 0u, y, 1u, 4u}) append(n);
        for (uint32_t x = 0; x < 8; x += 2) {
            append(x);
            append(x + 1);
            append(x);
        }
    }
    Terminal restored(window, 32, config, config.directory);
    require(restored.openSnapshot(bytes, L"fragmented"), "Open a fragmented snapshot");
    using Clock = std::chrono::steady_clock;
    Clock::duration longest{};
    unsigned steps = 0;
    while (restored.snapshotLoading()) {
        const auto start = Clock::now();
        restored.loadSnapshotStep();
        longest = std::max(longest, Clock::now() - start);
        ++steps;
    }
    require(steps > 1 && !restored.snapshotIncomplete(), "Fragmented images decode across multiple steps");
    {
        Terminal cancelled(window, 33, config, config.directory);
        require(cancelled.openSnapshot(bytes, L"cancel") && cancelled.loadSnapshotStep() &&
                cancelled.frame().images().empty(), "Closing a partial restore never publishes its image table");
    }
    bytes.pop_back();
    Terminal broken(window, 34, config, config.directory);
    require(broken.openSnapshot(std::move(bytes), L"broken"), "Open an image with a truncated final span");
    while (broken.loadSnapshotStep()) {}
    require(broken.snapshotIncomplete() && broken.frame().images().empty(), "A bad final span discards all pending pins");
    std::cout << "Fragmented snapshot: " << steps << " steps, longest "
              << std::chrono::duration<double, std::milli>(longest).count() << " ms\n";
}

void testTerminalSnapshot(HWND window, const Config& config) {
    if (!Terminal::snapshotsAvailable()) return;
    Terminal source(window, 21, config, config.directory);
    require(TerminalTestAccess::resizeGrid(source, 24, 5), "Resize grid for snapshot fixture");
    TerminalTestAccess::output(source, "history marker\r\nline one\r\nline two\r\nline three\r\nline four\r\n"
        "\x1b[2;2H\x90" "0;1q\"1;1;9;2#2;1;120;50;100!9@\x9c"
        "\x1b[5;1H\x1b[31mvisible marker\x1b[0m");
    const auto before = source.frame().images();
    require(before.size() == 1 && before.front().inlineImage, "The snapshot fixture has a Still-owned Sixel image");
    auto bytes = source.saveSnapshot();
    require(!bytes.empty(), "A stable terminal produces a bounded snapshot");
    {
        auto existing = TerminalTestAccess::reserveSnapshotMemory(Terminal::SnapshotProcessLimit - bytes.size());
        auto pending = Terminal::allocateSnapshotBuffer(bytes.size());
        require(pending && !Terminal::allocateSnapshotBuffer(1),
                "A pending file and the existing snapshots share the process budget");
        std::ranges::copy(bytes, pending->bytes.begin());
        HRESULT status = S_OK;
        require(!Terminal::prepareSnapshot(std::move(*pending), config.scrollbackCompression, status) &&
                status == E_OUTOFMEMORY, "The decoder reports a full shared budget");
        require(Terminal::allocateSnapshotBuffer(bytes.size()).has_value(),
                "A failed restore releases its file reservation");
    }
    Terminal restored(window, 22, config, config.directory);
    const auto liveReservation = TerminalTestAccess::extraScrollback(restored);
    require(liveReservation > 0, "The snapshot fixture initially reserves live scrollback");
    require(restored.openSnapshot(bytes, L"test.stillsnapshot") && restored.readOnly(),
            "Opening a snapshot publishes a read-only terminal");
    require(!restored.canRecover() && TerminalTestAccess::extraScrollback(restored) == 0,
            "A snapshot cannot restart or retain a live scrollback reservation");
    require(restored.exportOutput(OutputRange::Viewport, GHOSTTY_FORMATTER_FORMAT_PLAIN).find("visible marker")
            != std::string::npos, "The screen is available before loading historical pages");
    while (restored.loadSnapshotStep()) {}
    require(!restored.snapshotIncomplete() &&
            restored.exportOutput(OutputRange::History, GHOSTTY_FORMATTER_FORMAT_PLAIN).find("history marker")
                != std::string::npos, "Incremental restore completes and preserves scrollback");
    const auto after = restored.frame().images();
    require(after.size() == before.size() && after.front().column == before.front().column &&
            after.front().row == before.front().row && after.front().pixels->bgra == before.front().pixels->bgra,
            "Snapshot restore preserves Sixel placement and pixels");
    require(restored.paste(L"text", true) == PasteResult::Unavailable, "A restored snapshot accepts no process input");
    bytes.pop_back();
    Terminal incomplete(window, 23, config, config.directory);
    require(incomplete.openSnapshot(bytes, L"incomplete.stillsnapshot"), "An intact screen can open with a damaged tail");
    while (incomplete.loadSnapshotStep()) {}
    require(incomplete.snapshotIncomplete() && incomplete.saveSnapshot().empty(),
            "A malformed image tail leaves a visible incomplete snapshot");
    bytes[0] = 0;
    Terminal invalid(window, 24, config, config.directory);
    require(!invalid.openSnapshot(std::move(bytes), L"invalid.stillsnapshot") &&
            TerminalTestAccess::extraScrollback(invalid) == liveReservation,
            "Invalid signatures are rejected without changing the live session's reservation");
}

void testConcurrentSnapshotEncoding(HWND window, Config config) {
    if (!Terminal::snapshotsAvailable()) return;
    config.scrollback = 96 * 1024 * 1024;
    config.scrollbackLines = 0;
    Terminal first(window, 24, config, config.directory), second(window, 25, config, config.directory);
    std::string history;
    for (unsigned row = 0; row < 50000; ++row)
        history += std::to_string(row) + " snapshot history with a full row of content to encode\r\n";
    for (auto* session : {&first, &second}) {
        require(TerminalTestAccess::resizeGrid(*session, 100, 24), "Size the concurrent snapshot fixture");
        TerminalTestAccess::output(*session, history);
        for (int image = 0; image < 4; ++image) {
            TerminalTestAccess::output(*session,
                "\x1b[2;3H\x1b[?80h\x1bP0;1q\"1;1;1024;512#2;2;100;30;10!1024~\x1b\\");
        }
        const auto images = session->frame().images();
        require(TerminalTestAccess::historyRows(*session) > 40000 && !images.empty() &&
                images.front().pixels->bgra.size() == 1024 * 512 * 4,
                "Each concurrent snapshot has substantial history and large inline images");
    }

    const auto privateBytes = [] {
        PROCESS_MEMORY_COUNTERS_EX memory{};
        K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));
        return memory.PrivateUsage;
    };
    const auto baseline = privateBytes();
    auto peak = baseline;
    const auto encode = [](Terminal& session) -> std::unique_ptr<Terminal::SnapshotBuffer> {
        auto snapshot = session.encodeSnapshot();
        return snapshot ? std::make_unique<Terminal::SnapshotBuffer>(std::move(*snapshot)) : nullptr;
    };
    // A short encode can finish between scheduler ticks, especially on a single CPU.
    std::promise<void> resume;
    const auto gate = resume.get_future().share();
    TerminalTestAccess::pauseSnapshot(first, gate);
    TerminalTestAccess::pauseSnapshot(second, gate);
    auto firstJob = std::async(std::launch::async, encode, std::ref(first));
    auto secondJob = std::async(std::launch::async, encode, std::ref(second));
    constexpr auto noWait = std::chrono::seconds(0);
    waitUntil([&] { return first.encodingSnapshot() && second.encodingSnapshot(); },
              "Both snapshot encoders hold their VT locks");
    const auto started = std::chrono::steady_clock::now();
    const auto& firstFrame = first.frame();
    const auto& secondFrame = second.frame();
    auto longest = std::chrono::steady_clock::now() - started;
    resume.set_value();
    require(!firstFrame.images().empty() && !secondFrame.images().empty(),
            "Both terminals return their published images while the encoders hold their VT locks");
    while (firstJob.wait_for(noWait) != std::future_status::ready ||
           secondJob.wait_for(noWait) != std::future_status::ready) {
        const auto start = std::chrono::steady_clock::now();
        first.frame();
        second.frame();
        longest = std::max(longest, std::chrono::steady_clock::now() - start);
        peak = std::max(peak, privateBytes());
        Sleep(1);
    }
    auto one = firstJob.get(), two = secondJob.get();
    require(one && two && one->bytes.size() > 8 * 1024 * 1024 && two->bytes.size() > 8 * 1024 * 1024,
            "Two large snapshots encode concurrently");
    peak = std::max(peak, privateBytes());
    std::cout << "Concurrent snapshots: " << one->bytes.size() << " + " << two->bytes.size()
              << " bytes, peak private bytes increase " << peak - baseline
              << ", longest frame pair "
              << std::chrono::duration<double, std::milli>(longest).count() << " ms.\n";
    require(longest < std::chrono::milliseconds(150),
            "A frame pair takes less than 150 ms during concurrent snapshot encoding");
    const auto capacity = one->bytes.capacity() + two->bytes.capacity();
    auto reservation = TerminalTestAccess::reserveSnapshotMemory(Terminal::SnapshotProcessLimit - capacity);
    require(!Terminal::allocateSnapshotBuffer(1), "Both save buffers count against the process snapshot budget");
    one.reset();
    two.reset();
    require(Terminal::allocateSnapshotBuffer(capacity).has_value(),
            "Finished saves release their budget back to snapshot readers");
}

void testGraphicsOutputChunking(HWND window, const Config& config) {
    constexpr std::string_view sequence =
        "\x1b]2;chunk 中\x1b\\"
        "\x1b[2;3H\x1bP0;1q\"1;1;9;2#2;1;120;50;100!9@\x1b\\"
        "\x1b[4;1Hafter 語";
    Terminal whole(window, 25, config, config.directory);
    TerminalTestAccess::output(whole, sequence);
    const auto expectedText = screen(whole);
    const auto expectedImages = whole.frame().images();
    require(whole.title() == L"chunk 中" && expectedText.find(L"after 語") != std::wstring::npos &&
            expectedImages.size() == 1, "The chunking fixture produces title, text, and a Sixel image");
    const auto verify = [&](Terminal& term) {
        require(term.title() == whole.title() && screen(term) == expectedText,
                "Chunking output preserves title, UTF-8 and text after the image");
        const auto images = term.frame().images();
        require(images.size() == 1 && images.front().column == expectedImages.front().column &&
                images.front().row == expectedImages.front().row &&
                images.front().pixels->bgra == expectedImages.front().pixels->bgra,
                "Chunking output preserves Sixel placement and pixels");
    };
    {
        Terminal bytewise(window, 26, config, config.directory);
        for (size_t offset = 0; offset < sequence.size(); ++offset)
            TerminalTestAccess::output(bytewise, sequence.substr(offset, 1));
        verify(bytewise);
    }
    for (size_t offset = 1; offset < sequence.size(); ++offset) {
        Terminal split(window, 27, config, config.directory);
        TerminalTestAccess::output(split, sequence.substr(0, offset));
        TerminalTestAccess::output(split, sequence.substr(offset));
        verify(split);
    }
}

void testKittyExtensions(HWND window, const Config& config, const std::filesystem::path& scratch) {
    Terminal term(window, 11, config, L"");
    require(TerminalTestAccess::resizeGrid(term, 20, 6), "Resize grid for Kitty extensions");
    const auto write = [&](std::string_view bytes) { TerminalTestAccess::output(term, bytes); };
    const auto expectPixel = [&](const std::vector<uint8_t>& bgra, const char* message) {
        const auto images = term.frame().images();
        require(images.size() == 1 && images[0].pixels->bgra == bgra, message);
    };
    write("\x1b]4;1;#00ff00\x07\x1b_Ga=T,i=15,f=8,s=1,v=1,o=z,C=1,q=2,m=1;eAEBAQD+\x1b\\");
    write("\x1b_Gm=0;/wEAAgAC\x1b\\");
    expectPixel({0, 255, 0, 255}, "Kitty inflates and joins indexed image chunks");
    write("\x1b]4;1;#ff0000\x07");
    expectPixel({0, 0, 255, 255}, "Changing a terminal palette entry recolors Kitty pixels");
    write("\x1b_Ga=d,d=I,i=15,q=2\x1b\\");
    write("\x1b_Ga=T,I=16,f=16,s=1,v=1,C=1,q=2;AYA=\x1b\\");
    expectPixel({0, 0, 128, 128}, "Kitty preserves alpha and an automatically allocated image ID");
    write("\x1b_Ga=d,d=N,I=16,q=2\x1b\\");

    write("\x1b_Ga=q,i=17,t=s,f=24,s=1,v=1;Zml4dHVyZQ==\x1b\\");
    const auto& replies = TerminalTestAccess::input(term);
    require(!replies.empty() && replies.back().find("EINVAL:") != std::string::npos &&
            term.frame().images().empty(), "Kitty reports Windows shared-memory transfers as unsupported");

    const auto path = scratch / L"kitty-image.dat";
    {
        std::ofstream file(path, std::ios::binary);
        require(static_cast<bool>(file.write("\x09\x0c\x22\x38", 4)), "Write Kitty file transfer fixture");
    }
    write("\x1b_Ga=T,i=18,t=f,f=24,s=1,v=1,C=1,q=2,O=1,S=3;" +
          encodeImageFixture(narrow(path.wstring())) + "\x1b\\");
    expectPixel({56, 34, 12, 255}, "Kitty reads a local file without deleting it");
    require(std::filesystem::exists(path), "Kitty leaves an ordinary file in place");
    write("\x1b_Ga=d,d=I,i=18,q=2\x1b\\");
    const auto formerTmp = environment(L"TMP");
    struct RestoreTmp {
        const std::wstring& value;
        ~RestoreTmp() { SetEnvironmentVariableW(L"TMP", value.empty() ? nullptr : value.c_str()); }
    } restore{formerTmp};
    require(SetEnvironmentVariableW(L"TMP", scratch.c_str()) != FALSE, "Set the Kitty temporary-file test directory");
    const auto temporary = scratch / L"tty-graphics-protocol-smoke.dat";
    {
        std::ofstream file(temporary, std::ios::binary);
        require(static_cast<bool>(file.write("\x0c\x22\x38", 3)), "Write Kitty temporary file fixture");
    }
    write("\x1b_Ga=T,i=21,t=t,f=24,s=1,v=1,C=1,q=2;" + encodeImageFixture(narrow(temporary.wstring())) +
          "\x1b\\");
    expectPixel({56, 34, 12, 255}, "Kitty reads a file from the local temporary directory");
    require(!std::filesystem::exists(temporary), "Kitty removes the completed temporary transfer");
    write("\x1b_Ga=d,d=I,i=21,q=2\x1b\\");

    write("\x1b[H\x1b_Ga=T,U=1,f=32,i=19,s=1,v=1,c=2,r=1,q=2;AP8A/w==\x1b\\"
          "\x1b[38;5;19m\xf4\x8e\xbb\xae\xcc\x85\xcc\x85\xf4\x8e\xbb\xae\xcc\x85\xcc\x8d\x1b[39m");
    expectPixel({0, 255, 0, 255}, "Kitty renders Unicode placeholder runs");
    require(term.frame().rows[0][0].text.empty(), "Kitty placeholders do not draw a fallback glyph over the image");
    write("\x1b[H  ");
    require(term.frame().images().empty(), "Replacing placeholder cells removes their image");
    write("\x1b[H\x1b_Ga=T,f=32,i=20,s=1,v=1,C=1,q=2;/wAA/w==\x1b\\"
          "\x1b_Ga=f,i=20,s=1,v=1,z=150,q=2;AAD//w==\x1b\\"
          "\x1b_Ga=a,i=20,r=1,z=150,s=3,q=2\x1b\\");
    expectPixel({0, 0, 255, 255}, "Kitty animation starts with the root frame");
    require(term.frameDelay() > 0, "A running Kitty animation schedules a paint");
    waitUntil([&] {
        const auto images = term.frame().images();
        return !images.empty() && images[0].pixels->bgra[0] == 255;
    }, "The Kitty animation advances without additional output");
}

void testCliProfiles(HWND window, const Config& config, const std::filesystem::path& scratch) {
    std::wstring error;
    auto document = decodeConfigDocument("version=2\n[profiles.Work]\nexecutable='shell:cmd'\n"
        "arguments='/d /c echo STILL-PROFILE-%MARKER%'\n[profiles.Work.environment]\nMARKER='OK'\n", error);
    const auto parsed = document ? parseConfig(*document, error) : std::nullopt;
    require(parsed && parsed->profiles.size() == 1, "Shell-backed profiles parse like executable profiles");
    const auto builtIn = resolveLaunchProfile(*parsed, L"cmd");
    const auto work = resolveLaunchProfile(*parsed, L"Work");
    require(builtIn && work && builtIn->shell == Shell::Cmd && work->shell == Shell::Cmd &&
            launchExecutable(*work, *parsed) == shellPath(Shell::Cmd, config),
            "A copied shell profile resolves the same trusted executable as the built-in");
    Terminal session(window, 32, *parsed, scratch.wstring(), std::nullopt, &*work);
    session.start();
    waitUntil([&] { return session.finished(); }, "Run a configured shell profile inside ConPTY");
    require(screen(session).find(L"STILL-PROFILE-OK") != std::wstring::npos,
            "A shell-backed profile preserves its arguments and environment");
    const auto bin = scratch / L"CLI (%TEMP%) & !";
    std::filesystem::create_directory(bin);
    const auto codexExe = bin / L"codex.exe";
    const auto claudeScript = bin / L"claude.cmd";
    std::filesystem::copy_file(shellPath(Shell::Cmd, config), codexExe);
    {
        std::ofstream script(claudeScript, std::ios::binary);
        script << "@echo off\r\n"
                  "if not \"%~1\"==\"two words\" exit /b 1\r\n"
                  "if not exist launch-folder.marker exit /b 2\r\n"
                  "echo STILL-CLI-LAUNCH-OK\r\n";
        require(static_cast<bool>(script), "Write npm-style launcher fixture");
    }
    std::ofstream(scratch / L"launch-folder.marker").close();
    const auto originalPath = environment(L"PATH");
    require(SetEnvironmentVariableW(L"PATH", bin.c_str()), "Set PATH to the CLI fixture directory");
    auto codex = detectLaunchProfile(CodexProfileName);
    auto claude = detectLaunchProfile(ClaudeProfileName);
    Config customized;
    customized.profiles.push_back({.name = L"Codex", .executable = L"custom-codex.exe"});
    const auto custom = resolveLaunchProfile(customized, CodexProfileName);
    SetEnvironmentVariableW(L"PATH", originalPath.empty() ? nullptr : originalPath.c_str());
    require(codex && codex->executable == codexExe.wstring() &&
            claude && claude->executable == claudeScript.wstring() &&
            custom && custom->executable == L"custom-codex.exe",
            "Discover a native executable and a command shim, and prefer a configured Codex profile");

    claude->arguments = L"\"two words\"";
    Terminal cli(window, 31, config, scratch.wstring(), std::nullopt, &*claude);
    cli.start();
    waitUntil([&] { return cli.finished(); }, "Run a discovered command shim inside ConPTY");
    require(screen(cli).find(L"STILL-CLI-LAUNCH-OK") != std::wstring::npos,
            "The command shim preserves spaces, percent signs, arguments, and the starting directory");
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
        tui.shortcutStyle = still::builtinKeymap(L"tui");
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

struct FixtureSocket {
    SOCKET value = INVALID_SOCKET;
    ~FixtureSocket() { if (value != INVALID_SOCKET) closesocket(value); }
};

class CodexResponsesFixture {
    struct Winsock {
        Winsock() {
            WSADATA details{};
            require(WSAStartup(MAKEWORD(2, 2), &details) == 0, "Initialize the local Codex model fixture");
        }
        ~Winsock() { WSACleanup(); }
    } winsock_;
    FixtureSocket listener_{socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
    std::atomic_uint turns_{0};
    std::jthread worker_;
    unsigned short port_ = 0;

    static std::string requestBody(SOCKET connection) {
        std::string request;
        size_t body = 0, length = 0;
        for (std::array<char, 4096> buffer{}; request.size() < 2 * 1024 * 1024;) {
            const auto count = recv(connection, buffer.data(), static_cast<int>(buffer.size()), 0);
            if (count <= 0) break;
            request.append(buffer.data(), count);
            if (!body) {
                const auto end = request.find("\r\n\r\n");
                if (end == request.npos) continue;
                if (!request.starts_with("POST /v1/responses ")) return {};
                auto headers = request.substr(0, end + 2);
                std::ranges::transform(headers, headers.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                constexpr std::string_view name = "\r\ncontent-length:";
                const auto field = headers.find(name);
                if (field == headers.npos) return {};
                const auto start = headers.find_first_not_of(" \t", field + name.size());
                if (start == headers.npos ||
                    std::from_chars(headers.data() + start, headers.data() + headers.size(), length).ec != std::errc{})
                    return {};
                body = end + 4;
            }
            if (request.size() - body >= length) return request.substr(body, length);
        }
        return {};
    }

    void serve(std::stop_token stop) {
        while (!stop.stop_requested()) {
            fd_set readable{};
            FD_SET(listener_.value, &readable);
            timeval timeout{0, 100000};
            if (select(0, &readable, nullptr, nullptr, &timeout) <= 0) continue;
            const FixtureSocket client{accept(listener_.value, nullptr, nullptr)};
            if (client.value == INVALID_SOCKET) continue;
            const DWORD deadline = 1000;
            const auto timeoutValue = reinterpret_cast<const char*>(&deadline);
            setsockopt(client.value, SOL_SOCKET, SO_RCVTIMEO, timeoutValue, sizeof(deadline));
            setsockopt(client.value, SOL_SOCKET, SO_SNDTIMEO, timeoutValue, sizeof(deadline));
            const auto prompt = requestBody(client.value);
            if (prompt.empty()) continue;
            ++turns_;
            const std::string message = prompt.find("first fixture line") != prompt.npos &&
                prompt.find("second fixture line") != prompt.npos
                ? "STILL_TRANSCRIPT_TOP\\n\\nFirst paragraph.\\n\\nSecond paragraph.\\n\\nThird paragraph.\\n\\n"
                  "STILL_TRANSCRIPT_BOTTOM\\n\\n![Still fixture image](preview.png)"
                : "STILL_INCOMPLETE_PROMPT";
            const auto item = R"({"id":"msg_fixture","type":"message","role":"assistant","phase":"final_answer","status":"completed","content":[{"type":"output_text","annotations":[],"text":")" + message + R"("}]})";
            const auto events = "data: {\"type\":\"response.output_item.done\",\"item\":" + item + "}\n\n" +
                "data: {\"type\":\"response.completed\",\"response\":{\"id\":\"resp_fixture\",\"end_turn\":true}}\n\n";
            const auto response = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n"
                "Content-Length: " + std::to_string(events.size()) + "\r\n\r\n" + events;
            for (size_t sent = 0; sent < response.size();) {
                const auto count = send(client.value, response.data() + sent, static_cast<int>(response.size() - sent), 0);
                if (count <= 0) break;
                sent += count;
            }
        }
    }

public:
    CodexResponsesFixture() {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int size = sizeof(address);
        auto* socketAddress = reinterpret_cast<sockaddr*>(&address);
        require(listener_.value != INVALID_SOCKET && bind(listener_.value, socketAddress, size) == 0 &&
                getsockname(listener_.value, socketAddress, &size) == 0 && listen(listener_.value, 2) == 0,
                "Listen on a private loopback port for Codex Responses requests");
        port_ = ntohs(address.sin_port);
        worker_ = std::jthread([this](std::stop_token stop) { serve(stop); });
    }

    unsigned short port() const { return port_; }
    unsigned turns() const { return turns_; }
};

void testCodexTranscript(HWND window, const Config& config, const std::filesystem::path& scratch, bool fullscreen) {
    CodexResponsesFixture fixture;
    const auto home = scratch / L"codex-home", work = scratch / L"workspace";
    std::filesystem::create_directories(home);
    std::filesystem::create_directory(work);
    std::ofstream(work / L".still-test-root").close();
    constexpr auto encodedPng =
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAAEElEQVR4AQEFAPr/AAD/AIADggGAMsNPhgAAAABJRU5ErkJggg==";
    std::array<BYTE, 96> image{};
    DWORD imageSize = static_cast<DWORD>(image.size());
    require(CryptStringToBinaryA(encodedPng, 0, CRYPT_STRING_BASE64, image.data(), &imageSize, nullptr, nullptr),
            "Decode the Codex reply image fixture");
    require(static_cast<bool>(std::ofstream(work / L"preview.png", std::ios::binary)
        .write(reinterpret_cast<const char*>(image.data()), imageSize)), "Write the Codex reply image fixture");
    std::ofstream(home / L"config.toml") <<
        "check_for_update_on_startup = false\nmodel_provider = 'fixture'\nmodel = 'gpt-5.4'\n"
        "project_root_markers = ['.still-test-root']\n"
        "[projects." << std::quoted(narrow(work.wstring())) << "]\ntrust_level = 'trusted'\n"
        "[model_providers.fixture]\nname = 'Still Responses fixture'\nbase_url = 'http://127.0.0.1:"
        << fixture.port() << "/v1'\nwire_api = 'responses'\nenv_key = 'STILL_CODEX_FIXTURE_KEY'\n"
        "[tui]\nnotification_method = 'osc777'\nnotification_condition = 'always'\n";
    const auto script = scratch / L"codex.ps1";
    std::ofstream(script) << "& $env:STILL_TEST_CODEX --no-daemon -s read-only -a never"
                          << (fullscreen ? "" : " --no-alt-screen")
                          << "\nWrite-Output 'STILL_CODEX_EXITED'\n";
    const LaunchProfile profile{L"Codex transcript fixture", shellPath(Shell::PowerShell, config),
        L"-NoLogo -NoProfile -NoExit -ExecutionPolicy Bypass -File \"" + script.wstring() + L"\"", work.wstring(),
        {{L"CODEX_HOME", home.wstring()}, {L"OPENAI_API_KEY", L""}, {L"STILL_CODEX_FIXTURE_KEY", L"local-fixture"},
         {L"NO_PROXY", L"127.0.0.1"}}};
    auto tui = config;
    tui.shortcutStyle = still::builtinKeymap(L"tui");
    Terminal codex(window, 21, tui, work.wstring(), std::nullopt, &profile);
    codex.resize(110, 30, 8, 16);
    codex.start();
    try {
        const auto contains = [&](std::wstring_view text) { return screen(codex).find(text) != std::wstring::npos; };
        waitUntil([&] { return contains(L"gpt-5.4"); }, "Open the Codex composer through Still's ConPTY");
        constexpr std::wstring_view draft = L"第一行 first fixture line\r\n第二行 second fixture line\r\n";
        require(codex.paste(draft, false) == PasteResult::NeedsConfirmation &&
                codex.paste(draft, true) == PasteResult::Queued &&
                codex.commitText("输入验证") == PasteResult::Queued,
                "Send confirmed multiline CJK paste and committed Unicode to Codex");
        waitUntil([&] { return contains(L"first fixture line") && contains(L"second fixture line") &&
                               contains(L"输入验证"); },
                  "Codex keeps both pasted lines and committed text in the draft");
        require(fixture.turns() == 0, "Codex has not submitted a partial multiline draft");
        key(codex, GHOSTTY_KEY_ENTER);
        waitUntil([&] {
            return contains(L"STILL_TRANSCRIPT_BOTTOM") && (!codex.frame().images().empty() ||
                   (!fullscreen && contains(L"Still fixture image")));
        }, fullscreen ? "Codex renders a local Markdown image in its fullscreen reply" :
                        "Codex shows the image or its label in native scrollback", 10000);
        waitUntil([&] { return !codex.takeDesktopNotifications().empty(); }, "Codex sends its completed-turn OSC 777 notification");
        codex.resize(72, 18, 8, 16);
        waitUntil([&] {
            return codex.frame().rows.size() == 18 && contains(L"STILL_TRANSCRIPT_BOTTOM") &&
                   (!fullscreen || !codex.frame().images().empty());
        }, "Codex retains its reply after a split-sized resize");
        if (fullscreen) {
            require(codex.mouseReporting(), "Codex owns mouse reporting in its fullscreen transcript");
            for (int i = 0; i < 18; ++i) codex.wheel(true, 0, 80, 80, false);
            waitUntil([&] { return contains(L"STILL_TRANSCRIPT_TOP"); }, "The wheel scrolls the fullscreen Codex transcript");
        }
        std::wistringstream lines(screen(codex));
        const auto marker = fullscreen ? L"STILL_TRANSCRIPT_TOP" : L"STILL_TRANSCRIPT_BOTTOM";
        std::wstring line;
        int row = 0;
        for (; std::getline(lines, line) && line.find(marker) == line.npos; ++row) { }
        const auto column = line.find(marker);
        require(column != line.npos, "Find a visible Codex reply line to copy");
        codex.select(static_cast<int>(column) * 8, row * 16, true, false, 0, true);
        codex.endSelectionGesture();
        require(codex.copy().find(marker) != std::wstring::npos,
                "Still can select and copy output from the real Codex transcript");
        command(codex, L"/exit");
        waitUntil([&] { return contains(L"STILL_CODEX_EXITED"); }, "Codex exits back to the same PowerShell session");
        command(codex, L"[Console]::WriteLine(6 * 7)");
        waitUntil([&] { return contains(L"\n42 "); }, "PowerShell accepts input after Codex restores console modes");
        command(codex, L"exit");
        waitUntil([&] { return codex.finished(); }, "PowerShell exits after the Codex interaction check");
    } catch (...) {
        std::cerr << narrow(codex.status()) << '\n' << narrow(screen(codex)) << '\n';
        throw;
    }
}

constexpr wchar_t DelayedClipboardText[] = L"延迟渲染";

LRESULT CALLBACK clipboardProbeWindow(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message != WM_RENDERFORMAT || wparam != CF_UNICODETEXT)
        return DefWindowProcW(hwnd, message, wparam, lparam);
    Sleep(150);
    const auto memory = GlobalAlloc(GMEM_MOVEABLE, sizeof(DelayedClipboardText));
    if (!memory) return 0;
    if (auto* text = static_cast<wchar_t*>(GlobalLock(memory))) {
        std::copy(std::begin(DelayedClipboardText), std::end(DelayedClipboardText), text);
        GlobalUnlock(memory);
        if (SetClipboardData(CF_UNICODETEXT, memory)) return 0;
    }
    GlobalFree(memory);
    return 0;
}

void testPrivateClipboard(const std::filesystem::path& scratch, std::wstring_view mode) {
    const auto originalStation = GetProcessWindowStation();
    const auto originalDesktop = GetThreadDesktop(GetCurrentThreadId());
    std::array<wchar_t, 256> originalName{};
    require(GetUserObjectInformationW(originalStation, UOI_NAME, originalName.data(),
                                      sizeof(originalName), nullptr), "Identify the original window station");
    constexpr ACCESS_MASK access = GENERIC_READ | WINSTA_CREATEDESKTOP |
                                   WINSTA_ACCESSCLIPBOARD | WINSTA_ACCESSGLOBALATOMS;
    const auto stationName = L"StillClipboard-" + std::to_wstring(GetCurrentProcessId()) +
                             L"-" + std::to_wstring(GetTickCount64());
    auto station = CreateWindowStationW(stationName.c_str(), CWF_CREATE_ONLY, access, nullptr);
    if (!station && GetLastError() == ERROR_ACCESS_DENIED)
        station = CreateWindowStationW(nullptr, 0, access, nullptr);
    if (!station) std::cerr << "Creating isolated window station returned Windows error " << GetLastError() << '\n';
    require(station && station != originalStation && SetProcessWindowStation(station),
            "Create an isolated station for clipboard fixtures");
    struct RestoreStation {
        HWINSTA station, original;
        HDESK desktop = nullptr, originalDesktop;
        HWND window = nullptr;
        bool ownsClipboard = false;
        ~RestoreStation() {
            if (ownsClipboard && OpenClipboard(window)) {
                if (GetClipboardOwner() == window) EmptyClipboard();
                CloseClipboard();
            }
            if (window) DestroyWindow(window);
            SetProcessWindowStation(original);
            if (desktop) SetThreadDesktop(originalDesktop);
            if (desktop) CloseDesktop(desktop);
            CloseWindowStation(station);
        }
    } restore{station, originalStation, nullptr, originalDesktop};
    restore.desktop = CreateDesktopW(L"Default", nullptr, nullptr, 0, DESKTOP_CREATEWINDOW |
                                     DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS, nullptr);
    require(restore.desktop && SetThreadDesktop(restore.desktop), "Use the isolated clipboard desktop");
    USEROBJECTFLAGS flags{};
    std::array<wchar_t, 256> name{};
    require(GetUserObjectInformationW(station, UOI_FLAGS, &flags, sizeof(flags), nullptr) &&
            !(flags.dwFlags & WSF_VISIBLE) &&
            GetUserObjectInformationW(station, UOI_NAME, name.data(), sizeof(name), nullptr) &&
            _wcsicmp(name.data(), originalName.data()) != 0,
            "Verify the test window station is private");
    constexpr wchar_t windowClass[] = L"StillClipboardProbe";
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW description{};
    description.hInstance = instance;
    description.lpfnWndProc = clipboardProbeWindow;
    description.lpszClassName = windowClass;
    require(RegisterClassW(&description) != 0, "Register the clipboard fixture window class");
    restore.window = CreateWindowExW(0, windowClass, L"Still clipboard probe", WS_POPUP,
                                     0, 0, 100, 100, nullptr, nullptr, instance, nullptr);
    require(restore.window != nullptr, "Create the clipboard fixture window");
    const auto window = restore.window;

    const Config pasteConfig;
    Terminal pasteTarget(window, 1, pasteConfig, L"", Shell::Cmd);
    std::wstring text;
    const auto readClipboard = [](size_t limit, bool includePng = false) {
        std::shared_ptr<still::ClipboardReadRequest> request;
        waitUntil([&] { return (request = still::readClipboardAsync(limit, includePng)) != nullptr; },
                  "Start the private clipboard read on a worker");
        waitUntil([&] { return request->completedAt.load() != 0; }, "Complete the asynchronous clipboard read");
        return request;
    };
    const auto paste = [&](size_t limit) {
        const auto request = readClipboard(limit);
        return pasteTarget.pasteClipboard(*request);
    };
    const bool opened = OpenClipboard(window);
    const DWORD clipboardError = opened ? ERROR_SUCCESS : GetLastError();
    const bool empty = opened && CountClipboardFormats() == 0;
    if (opened) CloseClipboard();
    if (!opened) std::cerr << "Opening isolated clipboard returned Windows error " << clipboardError << '\n';
    require(opened, "Open the isolated clipboard");
    require(empty, "The private clipboard starts empty");
    restore.ownsClipboard = true;
    require(paste(32) == PasteResult::ClipboardUnavailable,
            "An empty clipboard reports that paste data is unavailable");
    require(still::writeClipboard(window, L"中文", "<b>&#20013;&#25991;</b>"), "Write plain text and CF_HTML together");
    require(paste(1) == PasteResult::ClipboardTooLarge,
            "Clipboard text that exceeds its size limit is reported separately from a full terminal queue");
    const auto unicode = readClipboard(32);
    require(unicode->result == still::ClipboardRead::Success && unicode->text == L"中文",
            "Read back Unicode text from the Win32 clipboard");
    require(OpenClipboard(window), "Open the private clipboard to inspect and hold the HTML data");
    const auto html = GetClipboardData(RegisterClipboardFormatW(L"HTML Format"));
    const auto* bytes = html ? static_cast<const char*>(GlobalLock(html)) : nullptr;
    std::string payload = bytes ? bytes : "";
    if (bytes) GlobalUnlock(html);
    const auto busyResult = paste(32);
    CloseClipboard();
    require(busyResult == PasteResult::ClipboardBusy, "A clipboard held open by another thread reports that it is busy");
    const auto fragment = payload.find("<b>");
    const auto fragmentEnd = payload.find("<!--EndFragment-->");
    char offsets[96];
    std::snprintf(offsets, sizeof(offsets), "StartFragment:%010zu\r\nEndFragment:%010zu",
                  fragment, fragmentEnd);
    require(fragment != payload.npos && fragmentEnd != payload.npos &&
            payload.find(offsets) != payload.npos, "CF_HTML offsets designate the formatted fragment");

    if (mode == L"--clipboard-paste") {
        constexpr std::string_view pngBase64 =
            "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVQIHWP4z8DwHwAFgAI/ScLbdwAAAABJRU5ErkJggg==";
        DWORD pngSize = 0;
        require(CryptStringToBinaryA(pngBase64.data(), static_cast<DWORD>(pngBase64.size()),
                                    CRYPT_STRING_BASE64, nullptr, &pngSize, nullptr, nullptr),
                "Measure the clipboard PNG fixture");
        std::string png(pngSize, '\0');
        require(CryptStringToBinaryA(pngBase64.data(), static_cast<DWORD>(pngBase64.size()),
                                    CRYPT_STRING_BASE64, reinterpret_cast<BYTE*>(png.data()),
                                    &pngSize, nullptr, nullptr), "Decode the clipboard PNG fixture");
        const auto image = GlobalAlloc(GMEM_MOVEABLE, png.size() + 8);
        require(image != nullptr, "Allocate the clipboard PNG fixture with padding");
        auto* imageBytes = static_cast<char*>(GlobalLock(image));
        require(imageBytes != nullptr, "Lock the clipboard PNG fixture");
        std::memcpy(imageBytes, png.data(), png.size());
        std::memset(imageBytes + png.size(), 0xff, 8);
        GlobalUnlock(image);
        const UINT pngFormat = RegisterClipboardFormatW(L"PNG");
        require(pngFormat && OpenClipboard(window), "Open the private clipboard for the PNG fixture");
        const bool stored = SetClipboardData(pngFormat, image) != nullptr;
        CloseClipboard();
        if (!stored) GlobalFree(image);
        require(stored, "Add a PNG representation to the Unicode clipboard fixture");

        pasteTarget.focus(true);
        TerminalTestAccess::output(pasteTarget, "\x1b[?5522h");
        const auto clipboard = readClipboard(32, pasteTarget.usesKittyPasteEvents());
        require(clipboard->png == png && clipboard->text == L"中文", "Read PNG and Unicode without PNG padding");
        constexpr std::string_view readTypes = "dGV4dC9wbGFpbiBpbWFnZS9wbmc=";
        TerminalTestAccess::output(pasteTarget, "\x1b]5522;type=read;" + std::string(readTypes) + "\x1b\\");
        require(TerminalTestAccess::takeInput(pasteTarget).find("status=EPERM") != std::string::npos,
                "Reject ungranted Kitty clipboard data reads");
        const auto pastePassword = [&] {
            require(pasteTarget.pasteClipboard(*clipboard) == PasteResult::Queued, "Queue the Kitty paste event");
            const auto event = TerminalTestAccess::takeInput(pasteTarget);
            const auto password = event.find("pw=");
            require(event.starts_with("\x1b]5522;") && password != event.npos &&
                    event.find(pngBase64) == event.npos && event.find("5Lit5paH") == event.npos,
                    "Send a paste authorization and MIME types without clipboard data");
            return event.substr(password + 3, event.find_first_of(":;\x1b", password + 3) - password - 3);
        };
        const auto requestData = [&](std::string_view password) {
            TerminalTestAccess::output(pasteTarget, "\x1b]5522;type=read:name=UGFzdGUgZXZlbnQ=:pw=" +
                std::string(password) + ";" + std::string(readTypes) + "\x1b\\");
            return TerminalTestAccess::takeInput(pasteTarget);
        };
        const auto password = pastePassword();
        const auto reply = requestData(password);
        require(reply.find("status=DONE") != std::string::npos &&
                reply.find(pngBase64) != std::string::npos &&
                reply.find("5Lit5paH") != std::string::npos,
                "The authorized Kitty read returns PNG and Unicode in one queued reply");
        require(requestData(password).find("status=EPERM") != std::string::npos,
                "Reject a replay of the paste password");
        const auto unfocusedPassword = pastePassword();
        pasteTarget.focus(false);
        require(requestData(unfocusedPassword).find("status=EPERM") != std::string::npos,
                "Reject the paste authorization after the pane loses focus");
        pasteTarget.focus(true);
        const auto stalePassword = pastePassword();
        require(still::writeClipboard(window, L"changed"), "Change the clipboard after the paste event");
        require(requestData(stalePassword).find("status=EPERM") != std::string::npos,
                "Reject a stale Kitty paste authorization");

        std::shared_ptr<still::ClipboardReadRequest> request;
        require(OpenClipboard(window), "Open the private clipboard for delayed rendering");
        const bool cleared = EmptyClipboard() != FALSE;
        if (cleared) SetClipboardData(CF_UNICODETEXT, nullptr);
        const bool available = cleared && IsClipboardFormatAvailable(CF_UNICODETEXT);
        CloseClipboard();
        require(available, "Register text for delayed rendering");
        waitUntil([&] {
            request = still::readClipboardAsync(32);
            return request != nullptr;
        }, "Start a delayed clipboard read");
        require(!request->completedAt && !still::readClipboardAsync(32),
                "A delayed owner leaves the caller free and a second clipboard read is bounded");
        waitUntil([&] {
            MSG message{};
            PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
            return request->completedAt.load() != 0;
        }, "Render delayed text and finish reading on the worker");
        require(request->result == still::ClipboardRead::Success && request->text == DelayedClipboardText &&
                request->sequence == GetClipboardSequenceNumber(),
                "Delayed rendering returns the text and its current clipboard sequence");
        const auto previousSequence = request->sequence;
        require(still::writeClipboard(window, L"new clipboard text"), "Replace the delayed clipboard contents");
        waitUntil([&] {
            request = still::readClipboardAsync(32, false, previousSequence);
            return request != nullptr;
        }, "Reclaim the worker after delayed rendering");
        waitUntil([&] { return request->completedAt.load() != 0; }, "Finish the read for the earlier clipboard sequence");
        require(request->result == still::ClipboardRead::Unavailable && request->text.empty(),
                "A paste waiting for a worker cannot read from a newer clipboard sequence");
        require(readClipboard(32)->text == L"new clipboard text",
                "A fresh paste can read the new clipboard contents after the delayed owner");
        return;
    }
    const auto executable = environment(L"STILL_TEST_CODEX");
    require(!executable.empty(), "Set STILL_TEST_CODEX to run the Codex image paste probe");
    const bool expectPreview = mode == L"--private-clipboard-preview";

    struct Bitmap {
        BITMAPINFOHEADER header;
        std::array<uint32_t, 16 * 16> pixels;
    } image{{sizeof(BITMAPINFOHEADER), 16, 16, 1, 32, BI_RGB, 16 * 16 * sizeof(uint32_t)}, {}};
    image.pixels.fill(0x00ff6633);
    const auto bitmap = GlobalAlloc(GMEM_MOVEABLE, sizeof(image));
    if (!bitmap) throw std::runtime_error("Could not allocate the private screenshot fixture.");
    auto* buffer = static_cast<Bitmap*>(GlobalLock(bitmap));
    if (!buffer) {
        GlobalFree(bitmap);
        throw std::runtime_error("Could not lock the private screenshot fixture.");
    }
    *buffer = image;
    GlobalUnlock(bitmap);
    require(OpenClipboard(window), "Open the private clipboard for the image fixture");
    const bool written = EmptyClipboard() && SetClipboardData(CF_DIB, bitmap);
    CloseClipboard();
    if (!written) GlobalFree(bitmap);
    require(written, "Store a bitmap in the private Windows clipboard");

    const auto home = scratch / L"codex-image-home";
    const auto temp = scratch / L"codex-image-temp";
    const auto work = scratch / L"codex-image-workspace";
    std::filesystem::create_directory(home);
    std::filesystem::create_directory(temp);
    std::filesystem::create_directory(work);
    std::ofstream(work / L".still-test-root").close();
    std::ofstream(home / L"config.toml") <<
        "check_for_update_on_startup = false\nmodel_provider = 'fixture'\nmodel = 'gpt-5.4'\n"
        "project_root_markers = ['.still-test-root']\n"
        "[projects." << std::quoted(narrow(work.wstring())) << "]\ntrust_level = 'trusted'\n"
        "[model_providers.fixture]\nname = 'Clipboard fixture'\nbase_url = 'http://127.0.0.1:9/v1'\n"
        "wire_api = 'responses'\nenv_key = 'STILL_CODEX_FIXTURE_KEY'\n";
    const LaunchProfile profile{L"Codex image probe", executable, L"--no-daemon -s read-only -a never",
                                work.wstring(), {{L"CODEX_HOME", home.wstring()}, {L"TMP", temp.wstring()},
                                {L"TEMP", temp.wstring()}, {L"OPENAI_API_KEY", L""},
                                {L"STILL_CODEX_FIXTURE_KEY", L"local-fixture"}}};
    Config config;
    config.shortcutStyle = still::builtinKeymap(L"tui");
    Terminal codex(window, 19, config, work.wstring(), std::nullopt, &profile);
    const auto readPaste = [&](size_t limit) {
        auto request = still::readClipboardAsync(limit);
        require(request != nullptr, "Start the clipboard read for the Codex Paste action");
        waitUntil([&] { return request->completedAt.load() != 0; }, "Complete the clipboard read for Codex");
        text = request->text;
        return codex.pasteClipboard(*request);
    };
    TerminalTestAccess::useDesktop(codex, std::wstring(name.data()) + L"\\Default");
    codex.resize(110, 28, 8, 16);
    codex.start();
    try {
        waitUntil([&] {
            const auto display = screen(codex);
            return display.find(L"gpt-5.4") != display.npos || codex.finished();
        }, "Codex opens the composer with its local test profile");
        require(!codex.finished(), "Codex stays in its local test composer");
        key(codex, GHOSTTY_KEY_V, GHOSTTY_MODS_CTRL | GHOSTTY_MODS_ALT);
        codex.key(GHOSTTY_KEY_V, GHOSTTY_MODS_CTRL | GHOSTTY_MODS_ALT, GHOSTTY_KEY_ACTION_RELEASE);
        waitUntil([&] { return screen(codex).find(L"[Image #1]") != std::wstring::npos; },
                  "Codex attaches the Win32 clipboard image through the TUI shortcut");
        if (expectPreview) {
            waitUntil([&] {
                const auto& images = codex.frame().images();
                return std::any_of(images.begin(), images.end(), [](const Frame::Image& image) {
                    return image.pixels && !image.pixels->bgra.empty();
                });
            }, "Codex sends a thumbnail under the default Still configuration");
        }
        text.clear();
        require(readPaste(32) == PasteResult::Queued && text.empty(),
                "The normal Paste action delegates an image-only clipboard to the application");
        waitUntil([&] { return screen(codex).find(L"[Image #2]") != std::wstring::npos; },
                  "The image-only Paste action attaches a second image in Codex");
        bool png = false;
        for (const auto& entry : std::filesystem::directory_iterator(temp)) {
            if (!entry.is_regular_file() || entry.path().extension() != L".png") continue;
            std::ifstream file(entry.path(), std::ios::binary);
            std::array<uint8_t, 8> signature{};
            file.read(reinterpret_cast<char*>(signature.data()), signature.size());
            png |= signature == std::array<uint8_t, 8>{137, 80, 78, 71, 13, 10, 26, 10};
        }
        require(png, "Codex stages the clipboard attachment in a temporary PNG");
        constexpr std::wstring_view draft = L"first clipboard line\r\nsecond clipboard line\r\n";
        require(still::writeClipboard(window, draft) &&
                readPaste(128) == PasteResult::NeedsConfirmation && text == draft &&
                codex.paste(text, true) == PasteResult::Queued,
                "A multiline paste is reviewed before reaching the Codex composer");
        waitUntil([&] {
            const auto display = screen(codex);
            return display.find(L"first clipboard line") != display.npos &&
                   display.find(L"second clipboard line") != display.npos &&
                   display.find(L"[Image #1]") != display.npos;
        }, "Codex retains the pasted text and image in the composer without submitting");
    } catch (...) {
        std::cerr << narrow(codex.status()) << '\n' << narrow(screen(codex)) << '\n';
        throw;
    }
}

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

void testTerminalClearAndInput(HWND window, const Config& config) {
    {
        Terminal term(window, 95, config, config.directory);
        TerminalTestAccess::output(term, "before\xe4\xb8");
        term.clearScreen();
        require(screen(term).starts_with(L"before"), "Clear waits for the incomplete UTF-8 scalar");
        TerminalTestAccess::output(term, "\xad" "after");
        require(screen(term).starts_with(L"after"), "Clear is applied between the completed scalar and later text");
        TerminalTestAccess::output(term, "\x1b]2;split");
        term.clearScreen();
        TerminalTestAccess::output(term, " title\x07next");
        require(term.title() == L"split title" && screen(term).starts_with(L"next"),
                "Clear waits for a delegated control string and preserves its effect");
    }
    {
        Terminal input(window, 94, config, config.directory, Shell::Cmd);
        TerminalTestAccess::output(input, "\x1b[?9001h");
        constexpr std::string_view backTab = "\x1b[9;15;9;1;16;1_";
        require(input.key(GHOSTTY_KEY_TAB, GHOSTTY_MODS_SHIFT, GHOSTTY_KEY_ACTION_PRESS, {}, 0, 3) ==
                    PasteResult::Queued && TerminalTestAccess::input(input).back() ==
                    std::string(backTab) + std::string(backTab) + std::string(backTab),
                "Mode 9001 encodes each repetition as an upstream Win32 key record");
        TerminalTestAccess::output(input, "\x1b[?9001l");
        require(input.key(GHOSTTY_KEY_A, 0, GHOSTTY_KEY_ACTION_PRESS, "a", 0, 3) == PasteResult::Queued &&
                    TerminalTestAccess::input(input).back() == "aaa", "VT key repeats arrive as consecutive text");
        require(input.key(GHOSTTY_KEY_A, 0, GHOSTTY_KEY_ACTION_REPEAT, "a", 0, 3) == PasteResult::Queued &&
                    TerminalTestAccess::input(input).back() == "aaa", "A coalesced VT repeat reuses the encoded key");
        for (unsigned index = 3; index < 8192; ++index)
            require(TerminalTestAccess::bulkInput(input, "x") == PasteResult::Queued, "Fill the bulk item allowance");
        require(TerminalTestAccess::bulkInput(input, "y") == PasteResult::QueueFull, "Bulk input is item-bounded");
        require(input.key(GHOSTTY_KEY_C, GHOSTTY_MODS_CTRL, GHOSTTY_KEY_ACTION_PRESS) == PasteResult::Queued,
                "Ctrl+C can enter a queue whose bulk item allowance is full");
        require(TerminalTestAccess::input(input).size() == 4, "Ctrl+C discards queued paste and preserves earlier keys");
        const auto beforeReply = TerminalTestAccess::input(input).size();
        TerminalTestAccess::output(input, "\x1b[6n");
        require(TerminalTestAccess::input(input).size() == beforeReply + 1,
                "A terminal reply is queued after the interrupted paste");
        input.stop();
        require(TerminalTestAccess::input(input).empty(), "Stopping immediately discards pending input");
    }
}

void testTerminalReflowAndScroll(HWND window, const Config& config) {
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
        Terminal scrolled(window, 7, config, config.directory);
        require(TerminalTestAccess::resizeGrid(scrolled, 30, 12), "Create a grid for short scrolling");
        for (int row = 1; row <= 12; ++row) {
            TerminalTestAccess::output(scrolled, "\x1b[" + std::to_string(row) + ";1HRow " + std::to_string(row));
        }
        const auto before = scrolled.frame();
        TerminalTestAccess::output(scrolled, "\x1b[2;12r\x1b[3S\x1b[5;1H\x1b[48;2;1;2;3mR");
        const auto& after = scrolled.frame();
        require(after.rows[1] == before.rows[4] && after.rowStates[1].revision == before.rowStates[4].revision &&
                after.rowStates[0].revision == before.rowStates[0].revision &&
                after.rowStates[4].revision != before.rowStates[7].revision,
                "A short scroll preserves unchanged rows and invalidates a recolored row");
    }
}

void testTerminalReportsAndScrollback(HWND window, const Config& config) {
    {
        Terminal progress(window, 7, config, config.directory);
        const auto report = [&](std::string_view value, TerminalProgress expected, const char* message) {
            TerminalTestAccess::output(progress, value);
            require(progress.progress() == expected, message);
        };
        report("\x1b]9;4;1;", {}, "An unterminated OSC leaves progress alone");
        report("45\a", {TerminalProgress::Normal, 45}, "OSC 9;4 accepts a report split across reads and terminated by BEL");
        report("\x1b]9;4;4\x1b\\", {TerminalProgress::Paused, 45}, "A paused report without a value retains the percentage");
        report("\x1b]9;4;3;99\a", {TerminalProgress::Indeterminate, 45}, "Indeterminate progress ignores the percentage");
        report("\x1b]9;4;2;75\a", {TerminalProgress::Error, 75}, "OSC 9;4 can report an error and percentage");
        report("\x1b]9;4;4;0\a", {TerminalProgress::Paused, 75}, "A paused report with zero retains the percentage");
        report("\x1b]9;4;2;0\a", {TerminalProgress::Error, 75}, "An error report with zero retains the percentage");
        report("\x1b]9;4;1;255\a", {TerminalProgress::Normal, 100}, "Progress above 100 is clamped");
        require(progress.takeDesktopNotifications().empty(), "Valid OSC 9;4 reports do not raise a desktop notification");
        report("\x1b]9;4;9;5\a", {TerminalProgress::Normal, 100}, "An unknown progress state is ignored");
        const auto fallback = progress.takeDesktopNotifications();
        require(fallback.size() == 1 && fallback.front().body == L"4;9;5",
                "An invalid ConEmu OSC 9 follows libghostty-vt's notification fallback");
        report("\x1b]9;4;0\x1b\\", {}, "OSC 9;4 clears progress with ST");
        report("\x1b]9;4;2;0\a", {TerminalProgress::Error, 10}, "An initial error with zero has a visible minimum");
        report("\x1b]9;4;1;0\a", {TerminalProgress::Normal, 0}, "Normal progress can be reset to zero");
        report("\x1b]9;4;4\a", {TerminalProgress::Paused, 10}, "A pause at zero has a visible minimum");
        require(progress.takeDesktopNotifications().empty(), "OSC 9;4 does not raise a desktop notification");
        TerminalTestAccess::output(progress, "\x1b]9;Build ");
        require(progress.takeDesktopNotifications().empty(), "Incomplete OSC 9 does not raise a desktop notification");
        TerminalTestAccess::output(progress, "done\a\x1b]777;notify;Tests;\xe5\xae\x8c\xe6\x88\x90\x1b\\");
        const auto notices = progress.takeDesktopNotifications();
        require(notices.size() == 2 && notices[0].title.empty() && notices[0].body == L"Build done" &&
                notices[1].title == L"Tests" && notices[1].body == L"\u5b8c\u6210" &&
                progress.takeDesktopNotifications().empty(),
                "OSC 9 and OSC 777 queue separate notifications with UTF-8 text and accept BEL and ST");
    }
    {
        auto scrollConfig = config;
        scrollConfig.scrollOnInput = false;
        Terminal scroll(window, 7, scrollConfig, config.directory);
        std::string lines;
        for (int line = 0; line < 100; ++line) lines += "line " + std::to_string(line) + "\r\n";
        TerminalTestAccess::output(scroll, lines);
        const auto live = scroll.frame().scrollbar;
        require(live.total > live.len && live.offset == live.total - live.len, "Scrollbar starts at the live viewport");
        scroll.scrollTo(0.);
        require(scroll.frame().scrollbar.offset == 0 && screen(scroll).starts_with(L"line 0"),
                "Scrollbar can navigate to the first history row");
        scroll.scrollPage(1);
        require(scroll.frame().scrollbar.offset == live.len, "Scrollbar page movements use the visible row count");
        scroll.scrollTo(1.);
        require(scroll.frame().scrollbar.offset == live.offset, "Scrollbar can restore live following");
        scroll.scroll(-30);
        const auto reading = screen(scroll);
        require(reading.find(L"line 99") == reading.npos, "Scrolled viewport is in history");
        TerminalTestAccess::output(scroll, "more output\r\n");
        key(scroll, GHOSTTY_KEY_ENTER);
        require(screen(scroll) == reading, "Streaming output and input preserve the reading position");
        TerminalTestAccess::output(scroll, "\x1b[?1049h\x1b[HALTERNATE");
        require(screen(scroll).starts_with(L"ALTERNATE"), "Fullscreen TUI can draw in an alternate screen");
        const auto alternate = scroll.frame().scrollbar;
        require(alternate.total == alternate.len && alternate.offset == 0,
                "Alternate screen does not expose primary history for scrolling");
        TerminalTestAccess::output(scroll, "\x1b[?1049l");
        require(screen(scroll).find(L"ALTERNATE") == std::wstring::npos, "Exiting fullscreen restores the main grid");
        scroll.select(2 * 8, 0, true, true);
        require(scroll.hasSelection(), "Text in scrollback can be selected before clearing the screen");
        scroll.clearScreen();
        require(screen(scroll).find(L"line ") == std::wstring::npos && !scroll.hasSelection(),
                "Clear Screen returns to the live viewport and clears the grid and selection");
        scroll.scroll(-1000);
        require(screen(scroll).find(L"line 0") != std::wstring::npos, "Clear Screen preserves scrollback");
    }
}

void testTerminalLinks(HWND window, const Config& config) {
    Terminal links(window, 7, config, config.directory);
    require(TerminalTestAccess::resizeGrid(links, 24, 4), "Create a grid for link hit testing");
    TerminalTestAccess::output(links, "(https://example.test/path).\r\n"
        "https://\r\nexample.test");
    require(links.linkAt(1, 0) == L"https://example.test/path" &&
            links.linkAt(0, 1) == L"https://example.test/path" &&
            links.linkAt(2, 1).empty() && links.linkAt(3, 1).empty() &&
            links.linkAt(0, 2).empty() && links.linkAt(0, 3).empty(),
            "Plain web links span soft wraps, exclude punctuation, and stop at hard line breaks");
    require(links.frame(POINT{0, 1}).hoveredLink == LinkRange{1, 25} &&
            !links.frame(POINT{2, 1}).hoveredLink && !links.frame().hoveredLink,
            "Hover spans the wrapped URL and excludes surrounding punctuation");
    TerminalTestAccess::output(links, "\r\n\x1b]8;;https://example.test/target\x1b\\"
        "label\x1b]8;;\x1b\\ \x1b]8;;file://remote/C:/test\x1b\\http://a\x1b]8;;\x1b\\");
    require(links.linkAt(2, 3) == L"https://example.test/target" &&
            links.linkAt(3, 4).empty() && links.linkAt(24, 0).empty(),
            "OSC 8 links resolve to their web target and hit testing stays inside the viewport");
    const auto hints = links.visibleHints();
    require(hints.size() == 2 && hints[0].target == L"https://example.test/path" &&
            hints[1].target == L"https://example.test/target", "Hints deduplicate wrapped links and respect OSC 8");
    require(links.linkAt(6, 3).empty(), "Unsupported OSC 8 targets override printed web URLs");
    require(links.frame(POINT{2, 3}).hoveredLink == LinkRange{72, 76} &&
            !links.frame(POINT{6, 3}).hoveredLink,
            "Hover spans an OSC 8 label and ignores unsupported targets");
    require(links.linkAt(0, 0) == L"https://example.test/path", "A link can start above the viewport");
    links.scroll(-20);
    require(links.linkAt(1, 0) == L"https://example.test/path", "Web links resolve in scrollback");
    TerminalTestAccess::output(links, "\x1b[?1049h\x1b[1;23H\x1b]8;;https://example.test/wide\a"
        "\xe4\xb8\xad" "ab\x1b]8;;\a");
    require(links.frame(POINT{23, 0}).hoveredLink == LinkRange{22, 25} &&
            links.frame(POINT{0, 1}).hoveredLink == LinkRange{22, 25},
            "A wrapped OSC 8 label highlights from either row, including the trailing half of a wide glyph");

    TerminalTestAccess::output(links, "\x1b[H\x1b[2J\x1b]8;;file:///D:/My%20Project/a.cpp#L12C5\a"
        "a.cpp:12\x1b]8;;\a\r\n(D:\\src\\a.cpp:23:4)");
    const auto uri = localFileLink(links.linkAt(2, 0));
    const auto plain = localFileLink(links.linkAt(2, 1));
    const auto relative = localFileLink(L"src/window.cpp:42");
    const auto unicode = localFileLink(L"file:///D:/%E4%B8%AD%E6%96%87/a.cpp#L1");
    require(uri && uri->path == L"D:\\My Project\\a.cpp" && uri->location == L":12:5" &&
            plain && plain->path == L"D:\\src\\a.cpp" && plain->location == L":23:4" &&
            relative && relative->path == L"src\\window.cpp" && relative->location == L":42" &&
            unicode && unicode->path == L"D:\\中文\\a.cpp" && unicode->location == L":1",
            "OSC 8 and printed Windows file links retain their paths and source positions");
    require(!localFileLink(L"file://remote/D:/a.cpp") && !localFileLink(L"file:///D:/%00a.cpp") &&
            !localFileLink(L"vscode://extension/action") && !localFileLink(L"D:/a.cpp:0"),
            "File links reject unsupported authorities, invalid paths and invalid positions");
}

void testTerminalClipboardAndTitle(HWND window, const Config& config) {
    {
        LaunchProfile profile;
        profile.name = L"Clipboard probe";
        profile.clipboardWrite = ClipboardPolicy::Deny;
        Terminal denied(window, 11, config, config.directory, std::nullopt, &profile);
        profile.clipboardWrite = ClipboardPolicy::Allow;
        Terminal permitted(window, 12, config, config.directory, std::nullopt, &profile);
        constexpr std::string_view copyRequest = "\x1b]52;c;5Lit5paH\x07";
        denied.focus(true);
        TerminalTestAccess::output(denied, copyRequest);
        TerminalTestAccess::output(permitted, copyRequest);
        require(!denied.takeClipboardWrite(), "Clipboard writes respect an explicit deny");
        const auto allowed = permitted.takeClipboardWrite();
        require(allowed && allowed->text == L"中文", "Allowed clipboard writes work from an unfocused pane");
        permitted.focus(true);
        TerminalTestAccess::output(permitted, copyRequest);
        TerminalTestAccess::output(permitted, "\x1b]52;c;dHdv\x07");
        const auto pending = permitted.takeClipboardWrite();
        require(pending && pending->text == L"two", "The newest allowed write takes precedence");
        TerminalTestAccess::output(permitted, "\x1b]52;c;?\x07");
        require(!permitted.takeClipboardWrite(), "OSC 52 clipboard reads do not write to the clipboard");
        Terminal prompted(window, 17, config, config.directory);
        TerminalTestAccess::output(prompted, copyRequest);
        require(!prompted.takeClipboardWrite(), "Default clipboard policy discards OSC 52 writes from unfocused panes");
        prompted.focus(true);
        TerminalTestAccess::output(prompted, copyRequest);
        const auto defaultWrite = prompted.takeClipboardWrite();
        require(defaultWrite && defaultWrite->policy == ClipboardPolicy::Ask && defaultWrite->text == L"中文",
                "Default clipboard policy requires approval for OSC 52 writes from the focused pane");
        TerminalTestAccess::output(prompted, copyRequest);
        prompted.focus(false);
        require(!prompted.takeClipboardWrite(), "Losing focus cancels a pending OSC 52 write that requires approval");
        prompted.focus(true);
        TerminalTestAccess::output(prompted, "\x1b]52;c;");
        TerminalTestAccess::output(prompted, "?\x1b\\");
        require(prompted.takeClipboardRead() == ClipboardPolicy::Ask &&
                TerminalTestAccess::input(prompted).empty(), "OSC 52 waits for approval by default");
        prompted.replyClipboardRead(L"中文");
        require(TerminalTestAccess::input(prompted).back() == "\x1b]52;c;5Lit5paH\x07",
                "The clipboard reply is sent to the terminal that requested it");
        TerminalTestAccess::output(prompted, "\x1b]52;c;?\x07");
        require(prompted.takeClipboardRead() == ClipboardPolicy::Ask, "OSC 52 asks for each read");
        prompted.replyClipboardRead();
        require(TerminalTestAccess::input(prompted).back() == "\x1b]52;c;\x07",
                "A denied read sends no clipboard data");
        profile.clipboardRead = ClipboardPolicy::Allow;
        Terminal reader(window, 18, config, config.directory, std::nullopt, &profile);
        TerminalTestAccess::setClipboardReadFixture(reader, L"中文");
        TerminalTestAccess::output(reader, "\x1b]52;c;?\x07");
        const auto& replies = TerminalTestAccess::input(reader);
        require(!replies.empty() && replies.back() == "\x1b]52;c;5Lit5paH\x07",
                "An explicit clipboard read allow applies to an unfocused pane");
        reader.focus(true);
        TerminalTestAccess::output(reader, "\x1b]52;c;?\x07");
        require(!replies.empty() && replies.back() == "\x1b]52;c;5Lit5paH\x07",
                "OSC 52 replies with base64 Unicode text for an opted-in pane");
        TerminalTestAccess::output(reader, "\x1b[?5522h");
        require(reader.paste(L"unicode 中文", false) == PasteResult::Queued && replies.back() == "unicode 中文",
                "Direct text insertion still sends text in Kitty paste-event mode");
    }
    {
        auto titleConfig = config;
        titleConfig.titleReport = false;
        Terminal title(window, 17, titleConfig, config.directory);
        TerminalTestAccess::output(title, "\x1b]2;Fixture title\x07\x1b[21t");
        const auto& replies = TerminalTestAccess::input(title);
        require(replies.empty(), "Terminal title reporting is disabled by default");
        titleConfig.titleReport = true;
        title.applyLiveConfig(titleConfig, false);
        TerminalTestAccess::output(title, "\x1b[21t");
        require(!replies.empty() && replies.back().find("Fixture title") != std::string::npos,
                "An explicit title-report setting permits terminal title queries");
    }
}

void testTerminalProtocols(HWND window, const Config& config) {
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
        TerminalTestAccess::output(input, "\x1b[?9001h\x1b[>1u");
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
        const std::string styled = "A\x1b[38;2;1;2;3mB\x1b[0me\u0301中\x1b[48;2;4;5;6m \x1b[mZ";
        for (size_t split = 1; split < styled.size(); ++split) {
            TerminalTestAccess::output(rendering, "\x1b[H\x1b[2K");
            TerminalTestAccess::output(rendering, std::string_view(styled).substr(0, split));
            TerminalTestAccess::output(rendering, std::string_view(styled).substr(split));
            const auto& frame = rendering.frame();
            const auto& row = frame.rows.at(0);
            require(row.at(0).text == L"A" && row.at(1).text == L"B" && row.at(1).foreground == 0x010203 &&
                    row.at(2).text == L"e\u0301" && row.at(2).foreground == frame.foreground &&
                    row.at(3).text == L"中" && row.at(3).width == 2 && row.at(4).width == 0 &&
                    row.at(5).background == 0x040506 && row.at(6).text == L"Z" &&
                    row.at(6).background == frame.background,
                    "Styled text, combining marks and wide cells survive every output split");
        }
        TerminalTestAccess::output(rendering, "\x1b[H\x1b[2K");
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
        const std::string chunk(4096, 'x');
        for (int i = 0; i < 8; ++i) TerminalTestAccess::output(rendering, chunk);
        rendering.frame();
        require(rendering.bulkOutput(), "Multiple reads in a frame accumulate toward the bulk output budget");
        TerminalTestAccess::output(rendering, "y");
        rendering.frame();
        require(!rendering.bulkOutput(), "A small follow-up frame restores the interactive frame budget");
    }
}

void testSessionRecovery(HWND window, const Config& config, const std::filesystem::path& scratch,
                         const std::filesystem::path& invalidImage) {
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
