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
