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
