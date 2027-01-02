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
