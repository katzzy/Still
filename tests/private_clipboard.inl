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
