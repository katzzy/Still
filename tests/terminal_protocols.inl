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
