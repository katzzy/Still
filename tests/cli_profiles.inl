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
