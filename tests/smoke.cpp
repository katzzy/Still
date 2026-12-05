#include "terminal.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}

template <typename Predicate> void waitUntil(Predicate condition, const char* reason) {
    const auto deadline = GetTickCount64() + 6000;
    do {
        if (condition()) return;
        Sleep(20);
    } while (GetTickCount64() < deadline);
    throw std::runtime_error(reason);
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
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    auto scratch = std::filesystem::current_path() / (L"smoke 空格 & 100% " + std::to_wstring(GetCurrentProcessId()));
    const auto invalidImage = scratch / L"invalid-bash.exe";
    try {
        require(checkVt(), "Verified libghostty-vt features");
        std::filesystem::create_directory(scratch);
        constexpr wchar_t prefix[] = L"\"C:\\Program Files\\Still Terminal\\Still.exe\" --working-directory \"";
        const auto directory = launchDirectory((prefix + scratch.wstring() + L"\\.\"").c_str());
        require(directory && *directory == scratch.wstring(), "Quoted Explorer folder command");
        const auto root = scratch.root_path().wstring();
        require(launchDirectory((prefix + root + L"\\.\"").c_str()) == root, "Explorer command at drive root");
        require(launchDirectory(L"Still.exe") == L"", "Default startup directory");
        require(!launchDirectory(L"Still.exe --working-directory"), "Missing startup directory argument");
        require(!launchDirectory((prefix + (scratch / L"missing").wstring() + L"\"").c_str()),
                "Nonexistent startup directory");
        Config config;
        config.directory = *directory;
        auto window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1,
                                      nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        require(window != nullptr, "Win32 session message sink");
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
            Terminal invalidBash(window, 4, brokenBash, config.directory);
            invalidBash.start();
            waitUntil([&] { return invalidBash.finished(); }, "Invalid executable is reported");
            require(invalidBash.recovery() == RecoveryAction::LocateBash, "Invalid executable offers the Bash picker");
            std::filesystem::remove(invalidImage);
        }
        {
            Terminal buffered(window, 2, config, config.directory);
            // No writer is running, so queue capacity stays deterministic between pastes.
            constexpr size_t capacity = 8 * 1024 * 1024;
            require(buffered.paste(std::wstring(capacity - 4, L'x'), false) == PasteResult::Queued,
                    "Queue near capacity");
            require(buffered.paste(L"12345", false) == PasteResult::QueueFull, "Reject paste that cannot fit");
            require(buffered.paste(L"1234", false) == PasteResult::Queued, "Rejected paste did not consume capacity");
            require(buffered.paste(L"x", false) == PasteResult::QueueFull, "Full queue reports rejection");
        }
        {
            Config fallback = config;
            fallback.directory = scratch.root_path().wstring();
            Terminal term(window, 1, fallback, config.directory);
            require(term.valid(), "Terminal creation");
            require(term.retryDirectory() == scratch.wstring(), "Retry retains explicit directory before OSC 7");
            term.start();
            waitUntil([&] { return term.status().empty(); }, "Git Bash process creation");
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
            term.resize(95, 30, 10, 19);
            require(term.frame().rows.size() == 30, "Resize VT viewport");

            command(term, L"printf '\\033[?25l\\033[5m%s%s\\033[0m\\n' 'TEXT_' 'BLINK'; sleep 1; printf '\\033[?25h'");
            waitUntil([&] {
                const auto& frame = term.frame();
                return frame.hasBlinkingText && !frame.cursor.visible;
            }, "Blinking text remains tracked with hidden cursor");
            waitUntil([&] { return term.frame().cursor.visible; }, "Cursor restored after blinking output");

            command(term, L"sleep 30");
            Sleep(350);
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
            command(term, L"sleep 30 & wait");
            term.stop();
            waitUntil([&] { return term.finished(); }, "Close ConPTY with active child");
        }
        DestroyWindow(window);
        std::filesystem::remove(scratch);
        std::cout << "Passed Git Bash, Vim, less, true color, wide text, OSC 7, selection, search, resize and shutdown.\n";
        return 0;
    } catch (const std::exception& error) {
        std::error_code ignored;
        std::filesystem::remove(invalidImage, ignored);
        std::filesystem::remove(scratch, ignored);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
