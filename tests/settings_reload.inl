bool testManualConfigImport(HWND window, const std::filesystem::path& root) {
    namespace fs = std::filesystem;
    const auto legacy = root / L"Still Terminal" / L"config.ini";
    const fs::path path(configPath());
    fs::create_directory(legacy.parent_path());
    const auto write = [](const fs::path& file, std::string_view text) {
        return static_cast<bool>(std::ofstream(file, std::ios::binary) << text);
    };
    const auto bytes = [](const fs::path& file) {
        std::ifstream input(file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input), {});
    };
    constexpr auto previous = "version = 2\n[window]\npadding = 7 # keep\n";
    constexpr auto source = "[terminal]\r\npadding=9\r\nunused=skip\r\n[shortcuts]\r\ncopy=F8\r\n"
                            "[profile:Work]\nexecutable=shell:cmd\n[environment:Work]\nEDITOR=notepad.exe\n";
    std::wstring error;
    if (!write(legacy, source) || readStartupConfig(error).padding != Config{}.padding || !error.empty() ||
        fs::exists(path) || !write(path, previous)) return false;
    const auto preview = previewConfigImport(legacy.wstring(), error);
    if (!preview || !preview->ready || !preview->report.contains(L"terminal.copy") ||
        !preview->report.contains(L"unused") || !preview->report.contains(L"will replace")) {
        std::fwprintf(stderr, L"Unexpected INI preview: %ls\n", error.c_str());
        return false;
    }
    bool confirmed = true;
    if (!testNotice(window, L"Review legacy settings", preview->report, true, [&] {
            confirmed = showNotice(window, L"Review legacy settings", preview->report.c_str(), L"&Import");
        }) || confirmed || bytes(path) != previous) return false;
    const auto commit = [&] { return confirmConfigImport(*preview, error, Window::configSaveError); };
    if (!write(legacy, "[shortcuts]\ncopy=F5\nterminal.copy=F7\n") || commit() || bytes(path) != previous)
        return false;
    const auto duplicate = previewConfigImport(legacy.wstring(), error);
    if (!duplicate || duplicate->ready || !duplicate->report.contains(L"duplicate in source")) return false;
    if (!write(legacy, source) || !write(path, "version=2\n") || commit() || bytes(path) != "version=2\n") return false;
    if (!write(path, previous) || previewConfigImport(path.wstring(), error)) return false;
    setConfigReplaceTestHook([](const std::wstring& target) {
        std::ofstream(std::filesystem::path(target), std::ios::binary) << "version=2\n# external\n";
    });
    if (commit() || bytes(path) != "version=2\n# external\n") return false;
    if (!write(path, previous) || confirmConfigImport(*preview, error, [](const Config&) -> std::wstring {
            return L"Simulated preparation failure";
        }) || bytes(path) != previous || !commit()) return false;
    const auto imported = readStartupConfig(error);
    if (!error.empty() || imported.padding != 9 || !bytes(path).contains("9 # keep") ||
        imported.shortcuts != Settings{{L"terminal.copy", L"F8"}} || imported.profiles.size() != 1 ||
        imported.profiles[0].environment != Settings{{L"EDITOR", L"notepad.exe"}} || bytes(legacy) != source)
        return false;
    bool backup = false;
    for (const auto& entry : fs::directory_iterator(path.parent_path())) {
        if (!entry.path().wstring().ends_with(L".import.bak")) continue;
        backup |= bytes(entry.path()) == previous;
        fs::remove(entry.path());
    }
    fs::remove(legacy);
    fs::remove(legacy.parent_path());
    fs::remove(path);
    return backup;
}

bool testConfigurationReload(WindowManager& manager, HWND window, Terminal& terminal, Terminal& peer, Config original) {
    settingsStage("Start monitoring and apply the initial palette to both windows");
    const auto root = std::filesystem::current_path() / (L"settings-" + std::to_wstring(GetCurrentProcessId()));
    const auto folder = root / L"Still";
    const auto path = folder / L"config.toml";
    const auto replacement = folder / L"config.next";
    std::error_code error;
    if (!std::filesystem::create_directories(folder, error)) return false;
    const auto previousLocal = environment(L"LOCALAPPDATA");
    if (!SetEnvironmentVariableW(L"LOCALAPPDATA", root.c_str())) return false;
    if (!testManualConfigImport(window, root)) {
        SetEnvironmentVariableW(L"LOCALAPPDATA", previousLocal.empty() ? nullptr : previousLocal.c_str());
        std::fputs("Legacy settings require preview, confirmation, validation and a recoverable backup.\n", stderr);
        return false;
    }
    struct Probe final : ConfigMonitor {
        Config config;
        int deliveries = 0;
        const Config& current() const override { return config; }
        bool requestReload() override { return false; }
        bool testSupersededReload() override { return false; }
        void dispatch(bool) override { ++deliveries; }
    } first, second;
    {
        AsyncDispatcher dispatcher;
        dispatcher.subscribe(&first);
        if (!dispatcher.postConfig(false)) return false;
        dispatcher.subscribe(&second);
        if (!dispatcher.postConfig(false)) return false;
        MSG message{};
        while (PeekMessageW(&message, dispatcher.testHandle(), 0, 0, PM_REMOVE))
            DispatchMessageW(&message);
        if (first.deliveries || second.deliveries != 1) {
            std::fputs("Dispatcher delivered a stale configuration notification.\n", stderr);
            return false;
        }
    }
    manager.monitor = startConfigMonitor(original, manager.dispatcher, manager.configStatus);
    const auto activeConfig = [window] { return still::activeConfig(window); };
    const bool accepted = manager.monitor->testSupersededReload();
    const auto await = [&](const auto& predicate) {
        const auto deadline = GetTickCount64() + 4500;
        do {
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
            if (predicate()) return true;
            Sleep(10);
        } while (GetTickCount64() < deadline);
        return false;
    };
    const auto write = [](const auto& file, std::string_view bytes) {
        return static_cast<bool>(std::ofstream(file, std::ios::binary) << bytes);
    };
    const UINT_PTR session = terminal.id();
    TerminalTestAccess::output(terminal, "\x1b]11;#202122\x07");
    const bool initial = write(path, "# preserve\r\nversion=2\r\n[font]\r\nfont=''\r\nfont-size=15\r\n[window]\r\npadding=7\r\n"
                                    "confirm-close-surface='always'\r\n[appearance]\r\nbackground='#102030'\r\nforeground='AbCdEf'\r\n"
                                    "[terminal]\r\nupdate-channel='stable'\r\n") &&
        await([&] {
            return activeConfig()->points == 15 && activeConfig()->padding == 7 &&
                   activeConfig()->confirmCloseSurface == ConfirmCloseSurface::Always &&
                   activeConfig()->updateChannel == UpdateChannel::Stable;
        });
    const auto oscColor = terminal.frame().background;
    const bool oscPreserved = oscColor == 0x202122;
    TerminalTestAccess::output(terminal, "\x1b]111\x07");
    const auto defaultColor = terminal.frame().background;
    const bool palette = defaultColor == 0x102030 && peer.frame().background == 0x102030 &&
                         terminal.frame().foreground == 0xabcdef && peer.frame().foreground == 0xabcdef;
    const auto warned = [&] {
        wchar_t title[128]{};
        GetWindowTextW(window, title, static_cast<int>(std::size(title)));
        return std::wstring_view(title).find(L"needs attention") != std::wstring_view::npos;
    };
    settingsStage("Reject invalid settings and encoding");
    std::wstring startupError, writeError;
    const bool invalid = write(path, "version=2\r\n[terminal]\r\nshell='cmd'\r\n[window]\r\npadding=100\r\n") &&
                         readStartupConfig(startupError).shell == Config{}.shell &&
                         startupError.find(L"padding") != startupError.npos &&
                         await(warned) && activeConfig()->points == 15;
    const bool invalidEncoding = write(path, "\xff\xfe" "x") &&
        readStartupConfig(startupError).padding == Config{}.padding && !startupError.empty() &&
        !saveConfigEdits({{L"terminal", L"padding", {}, L"9"}}, writeError) && !writeError.empty();
    settingsStage("Open settings and exercise appearance controls");
    bool effectiveSettings = false;
    if (const auto dialog = openSettings(window, *activeConfig())) {
        const auto navigation = GetDlgItem(dialog, 100);
        bool general = SendMessageW(navigation, LB_GETCOUNT, 0, 0) == 10 &&
            SendDlgItemMessageW(dialog, 200, CB_GETCOUNT, 0, 0) >= 2 &&
            SendDlgItemMessageW(dialog, 202, CB_GETCOUNT, 0, 0) == 3;
        const auto search = GetDlgItem(dialog, 129);
        const auto searchKey = [&](WPARAM key) {
            MSG message{search, WM_KEYDOWN, key};
            return translateSettings(message);
        };
        SetFocus(search);
        SetWindowTextW(search, L"no-such-field");
        general &= SendMessageW(navigation, LB_GETCOUNT, 0, 0) == 0 && searchKey(VK_RETURN) && IsWindow(dialog);
        SetWindowTextW(search, L"font-size");
        general &= SendMessageW(navigation, LB_GETCOUNT, 0, 0) == 1 && searchKey(VK_RETURN) &&
                   GetFocus() == GetDlgItem(dialog, 201) && GetDlgItem(dialog, 122);
        SetFocus(search);
        SetWindowTextW(search, L"legacy ini");
        general &= searchKey(VK_DOWN) && GetFocus() == navigation && GetDlgItem(dialog, 128);
        MSG clear{navigation, WM_KEYDOWN, VK_ESCAPE};
        general &= translateSettings(clear) && SendMessageW(navigation, LB_GETCOUNT, 0, 0) == 10;
        SendMessageW(navigation, LB_SETCURSEL, 8, 0);
        SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(100, LBN_SELCHANGE), reinterpret_cast<LPARAM>(navigation));
        general &= IsWindowEnabled(GetDlgItem(dialog, 128)) != FALSE;
        if (const auto dir = environment(L"STILL_TEST_SETTINGS_SCREENSHOTS"); !dir.empty()) {
            RedrawWindow(dialog, nullptr, nullptr, RDW_UPDATENOW | RDW_INVALIDATE | RDW_ALLCHILDREN);
            general &= captureDialog(dialog, std::filesystem::path(dir) / L"config-file.bmp");
            SetEnvironmentVariableW(L"STILL_TEST_SYSTEM_COLORS", L"1");
            SendMessageW(dialog, WM_SYSCOLORCHANGE, 0, 0);
            SetFocus(GetDlgItem(dialog, 128));
            RedrawWindow(dialog, nullptr, nullptr, RDW_UPDATENOW | RDW_INVALIDATE | RDW_ALLCHILDREN);
            general &= captureDialog(dialog, std::filesystem::path(dir) / L"config-system.bmp");
            SetEnvironmentVariableW(L"STILL_TEST_SYSTEM_COLORS", nullptr);
            SendMessageW(dialog, WM_SYSCOLORCHANGE, 0, 0);
        }
        SendMessageW(navigation, LB_SETCURSEL, 4, 0);
        SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(100, LBN_SELCHANGE), reinterpret_cast<LPARAM>(navigation));
        wchar_t font[64]{}, points[8]{};
        GetDlgItemTextW(dialog, 200, font, static_cast<int>(std::size(font)));
        GetDlgItemTextW(dialog, 201, points, static_cast<int>(std::size(points)));
        const bool editFrame = testSettingsEdit(GetDlgItem(dialog, 201)) && testSettingsEdit(GetDlgItem(dialog, 200));
        if (!editFrame) std::fputs("Settings text fields should reserve space for a single centered custom frame.\n", stderr);
        effectiveSettings = general && std::wstring_view(font) == DefaultTerminalFont && std::wstring_view(points) == L"15" &&
                            SendMessageW(dialog, WM_GETICON, ICON_SMALL, 0) &&
                            editFrame &&
                            testSettingsPreview(dialog, *activeConfig());
        const auto fontField = GetDlgItem(dialog, 200);
        effectiveSettings &= testEditMenu(fontField, false);
        const ChromePalette colors(*activeConfig(), highContrastEnabled());
        effectiveSettings &= testControlPixels(fontField, [&](HDC dc, RECT area) {
            for (int x = 0; x < area.right; ++x)
                if (GetPixel(dc, x, area.bottom / 2) == winColor(colors.editSelection)) return true;
            std::fputs("Selected settings text should use the theme selection color.\n", stderr);
            return false;
        });
        SendMessageW(navigation, LB_SETCURSEL, 6, 0);
        SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(100, LBN_SELCHANGE), reinterpret_cast<LPARAM>(navigation));
        effectiveSettings &= testSettingsEdit(GetDlgItem(dialog, 201)) &&
                             SendDlgItemMessageW(dialog, 200, CB_GETCOUNT, 0, 0) == 4;
        SendMessageW(navigation, LB_SETCURSEL, 1, 0);
        SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(100, LBN_SELCHANGE), reinterpret_cast<LPARAM>(navigation));
        const auto customize = GetDlgItem(dialog, 116);
        effectiveSettings &= testSettingsSelector(GetDlgItem(dialog, 200), *activeConfig()) && testButtonBackground(customize);
        const auto clickPageButton = [&](int id) {
            const auto button = GetDlgItem(dialog, id);
            SendMessageW(button, BM_CLICK, 0, 0);
            MSG pending{};
            if (!button || GetDlgItem(dialog, id) != button ||
                !PeekMessageW(&pending, dialog, SettingsPageCommand, SettingsPageCommand, PM_REMOVE) ||
                pending.lParam != reinterpret_cast<LPARAM>(button)) {
                std::fprintf(stderr, "Settings button %d must survive BM_CLICK and queue its command.\n", id);
                return false;
            }
            DispatchMessageW(&pending);
            return true;
        };
        // A recycled HWND and ID must not authorize a command from a previous page.
        SendMessageW(customize, BM_CLICK, 0, 0);
        MSG stale{};
        if (!PeekMessageW(&stale, dialog, SettingsPageCommand, SettingsPageCommand, PM_REMOVE)) return false;
        for (int index : {3, 1, 2, 1}) {
            SendMessageW(navigation, LB_SETCURSEL, index, 0);
            SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(100, LBN_SELCHANGE), reinterpret_cast<LPARAM>(navigation));
        }
        stale.lParam = reinterpret_cast<LPARAM>(GetDlgItem(dialog, 116));
        DispatchMessageW(&stale);
        effectiveSettings &= !GetDlgItem(dialog, 117);
        effectiveSettings &= clickPageButton(116);
        const auto role = GetDlgItem(dialog, 117);
        COMBOBOXINFO info{sizeof(info)};
        SendMessageW(role, CB_SHOWDROPDOWN, TRUE, 0);
        effectiveSettings &= GetComboBoxInfo(role, &info) && testScrollTracking(info.hwndList, LB_GETTOPINDEX) &&
                             SendMessageW(role, CB_GETDROPPEDSTATE, 0, 0) && SendMessageW(role, CB_GETCURSEL, 0, 0) == 0;
        SendMessageW(role, CB_SHOWDROPDOWN, FALSE, 0);
        const auto overrideEdit = GetDlgItem(dialog, 201);
        effectiveSettings &= role && testSettingsEdit(overrideEdit) && SendMessageW(role, CB_GETCOUNT, 0, 0) ==
            std::size(ThemeColorFields) + std::size(AnsiColorNames);
        const auto selectRole = [&](int index) {
            SendMessageW(role, CB_SETCURSEL, index, 0);
            SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(117, CBN_SELCHANGE), reinterpret_cast<LPARAM>(role));
        };
        const auto selectTheme = [&](int index) {
            const auto theme = GetDlgItem(dialog, 200);
            SendMessageW(theme, CB_SETCURSEL, index, 0);
            SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(200, CBN_SELCHANGE), reinterpret_cast<LPARAM>(theme));
        };
        selectTheme(1);
        selectRole(1);
        selectTheme(0);
        selectRole(0);
        if (IsWindowEnabled(GetDlgItem(dialog, 101))) {
            std::fputs("Reverting a theme across color role changes must discard the pending edit.\n", stderr);
            effectiveSettings = false;
        }
        wchar_t overrideText[16]{};
        GetDlgItemTextW(dialog, 201, overrideText, static_cast<int>(std::size(overrideText)));
        effectiveSettings &= std::wstring_view(overrideText) == L"AbCdEf";
        selectRole(2);
        SetWindowTextW(overrideEdit, L"#876543");
        if (!highContrastEnabled() && !testControlPixels(role, [&](HDC dc, RECT area) {
            return GetPixel(dc, MulDiv(15, GetDpiForWindow(role), 96), area.bottom / 2) == winColor(0x876543);
        })) {
            std::fputs("The color selector must preview the current unsaved override.\n", stderr);
            effectiveSettings = false;
        }
        selectRole(0);
        selectRole(2);
        GetDlgItemTextW(dialog, 201, overrideText, static_cast<int>(std::size(overrideText)));
        effectiveSettings &= std::wstring_view(overrideText) == L"#876543";
        SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(118, BN_CLICKED), 0);
        effectiveSettings &= GetDlgItem(dialog, 201) == overrideEdit && GetDlgItem(dialog, 117) == role &&
                             GetWindowTextLengthW(overrideEdit) == 0;
        settingsStage("Toggle automatic update checks");
        SendMessageW(navigation, LB_SETCURSEL, 9, 0);
        SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(100, LBN_SELCHANGE), reinterpret_cast<LPARAM>(navigation));
        const auto channel = GetDlgItem(dialog, 201);
        const bool channelShown = channel && (GetWindowLongPtrW(channel, GWL_STYLE) & CBS_OWNERDRAWFIXED) &&
            SendMessageW(channel, CB_GETCOUNT, 0, 0) == 3 && SendMessageW(channel, CB_GETCURSEL, 0, 0) == 1;
        if (!channelShown) std::fputs("Updates should show the selected update channel.\n", stderr);
        effectiveSettings &= channelShown;
        const auto checks = GetDlgItem(dialog, 200);
        const auto initialCheck = SendMessageW(checks, BM_GETCHECK, 0, 0);
        SendMessageW(checks, BM_CLICK, 0, 0);
        const bool toggled = SendMessageW(checks, BM_GETCHECK, 0, 0) != initialCheck;
        SendMessageW(checks, BM_CLICK, 0, 0);
        if (!toggled || !testControlPixels(checks, [&](HDC dc, RECT area) {
                return GetPixel(dc, area.right - 1, 0) == winColor(ChromePalette(*activeConfig(), highContrastEnabled()).panel);
            })) {
            std::fputs("Automatic checks should toggle and paint the settings panel background.\n", stderr);
            effectiveSettings = false;
        }
        if (const auto directory = environment(L"STILL_TEST_SETTINGS_SCREENSHOTS"); !directory.empty()) {
            RedrawWindow(dialog, nullptr, nullptr, RDW_UPDATENOW | RDW_INVALIDATE | RDW_ALLCHILDREN);
            effectiveSettings &= captureDialog(dialog, std::filesystem::path(directory) / L"updates.bmp");
        }
        settingsStage("Edit shortcut bindings");
        SendMessageW(navigation, LB_SETCURSEL, 5, 0);
        SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(100, LBN_SELCHANGE), reinterpret_cast<LPARAM>(navigation));
        const auto actions = GetDlgItem(dialog, 111), binding = GetDlgItem(dialog, 201);
        SetFocus(actions);
        const auto selectAction = [&](int index) {
            SendMessageW(actions, LB_SETCURSEL, index, 0);
            SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(111, LBN_SELCHANGE), reinterpret_cast<LPARAM>(actions));
        };
        SetWindowTextW(binding, L"Alt+V");
        selectAction(1);
        const bool switched = actions && binding && GetFocus() == actions && GetWindowTextLengthW(binding) == 0;
        selectAction(0);
        wchar_t restored[32]{};
        GetWindowTextW(binding, restored, static_cast<int>(std::size(restored)));
        if (!switched || GetDlgItem(dialog, 111) != actions || GetDlgItem(dialog, 201) != binding ||
            std::wstring_view(restored) != L"Alt+V") {
            std::fputs("Changing shortcut actions must keep the selector, focus and pending binding.\n", stderr);
            effectiveSettings = false;
        }
        const auto previews = environment(L"STILL_TEST_SETTINGS_SCREENSHOTS");
        const auto captureSettings = [&](const wchar_t* file) {
            if (previews.empty()) return true;
            RedrawWindow(dialog, nullptr, nullptr, RDW_UPDATENOW | RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN);
            return captureDialog(dialog, std::filesystem::path(previews) / file);
        };
        effectiveSettings &= captureSettings(L"bindings.bmp");
        const auto filter = GetDlgItem(dialog, 124);
        SetWindowTextW(filter, L"settings.open");
        if (SendMessageW(actions, LB_GETCOUNT, 0, 0) != 1) {
            std::fputs("Shortcut search must match a hierarchical command ID.\n", stderr);
            effectiveSettings = false;
        }
        SetWindowTextW(filter, L"Open Settings");
        if (!filter || SendMessageW(actions, LB_GETCOUNT, 0, 0) != 1) {
            std::fputs("Filtering shortcuts should select the matching command.\n", stderr);
            effectiveSettings = false;
        }
        SendDlgItemMessageW(dialog, 125, BM_CLICK, 0, 0);
        GetWindowTextW(binding, restored, static_cast<int>(std::size(restored)));
        effectiveSettings &= std::wstring_view(restored) == L"none";
        effectiveSettings &= clickPageButton(301);
        effectiveSettings &= GetWindowTextLengthW(binding) == 0;
        settingsStage("Edit profiles and return to General");
        SendMessageW(navigation, LB_SETCURSEL, 2, 0);
        SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(100, LBN_SELCHANGE), reinterpret_cast<LPARAM>(navigation));
        for (int i = 0; i < 2; ++i) effectiveSettings &= clickPageButton(108);
        effectiveSettings &= clickPageButton(127);
        effectiveSettings &= GetDlgItem(dialog, 204) && !GetDlgItem(dialog, 206);
        effectiveSettings &= clickPageButton(127);
        effectiveSettings &= !GetDlgItem(dialog, 204) && GetDlgItem(dialog, 206);
        const auto profiles = GetDlgItem(dialog, 107), name = GetDlgItem(dialog, 200);
        const auto chooseProfile = [&](int index) {
            SendMessageW(profiles, LB_SETCURSEL, index, 0);
            SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(107, LBN_SELCHANGE), reinterpret_cast<LPARAM>(profiles));
        };
        wchar_t originalName[64]{};
        GetWindowTextW(name, originalName, static_cast<int>(std::size(originalName)));
        SetWindowTextW(name, L"Invalid[");
        chooseProfile(0);
        const bool rejectedProfile = SendMessageW(profiles, LB_GETCURSEL, 0, 0) == 1 &&
                                     GetWindowTextLengthW(GetDlgItem(dialog, 103)) > 0;
        SetWindowTextW(name, originalName);
        chooseProfile(0);
        if (!rejectedProfile || GetDlgItem(dialog, 107) != profiles || GetDlgItem(dialog, 200) != name ||
            SendMessageW(profiles, LB_GETCURSEL, 0, 0) != 0 || GetWindowTextLengthW(GetDlgItem(dialog, 103))) {
            std::fputs("Profile switching must restore invalid selections and clear resolved errors.\n", stderr);
            effectiveSettings = false;
        }
        SetWindowTextW(name, L"Development");
        SetDlgItemTextW(dialog, 201, L"cmd.exe");
        effectiveSettings &= clickPageButton(126);
        effectiveSettings &= captureSettings(L"profiles.bmp");
        SendMessageW(navigation, LB_SETCURSEL, 0, 0);
        SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(100, LBN_SELCHANGE), reinterpret_cast<LPARAM>(navigation));
        wchar_t launchName[64]{};
        GetDlgItemTextW(dialog, 200, launchName, static_cast<int>(std::size(launchName)));
        if (std::wstring_view(launchName) != L"Development") {
            std::fputs("Setting a renamed profile as default must update General before saving.\n", stderr);
            effectiveSettings = false;
        }
        settingsStage("Destroy the settings dialog");
        DestroyWindow(dialog);
    }
    if (!effectiveSettings)
        std::fputs("Settings should show applied values, paint its selector and icon, and preview ligature changes.\n", stderr);
    settingsStage("Replace the configuration and check save conflicts");
    const bool replaced = write(replacement, "\xef\xbb\xbf# preserve\r\nversion=2\r\n[font]\r\nfont-size=18 # keep\r\n"
                                "[profiles.Example]\r\nexecutable='cmd.exe'\nclipboard-write='deny'\n"
                                "arguments='\"C:\\Path With Spaces\\file.txt\"'\r\n"
                                "[profiles.Example.environment]\r\nPROBE='last'\r\n") &&
        MoveFileExW(replacement.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) &&
        await([&] { return activeConfig()->points == 18; }) &&
        activeConfig()->profiles.size() == 1 &&
        activeConfig()->profiles.front().arguments == L"\"C:\\Path With Spaces\\file.txt\"" &&
        activeConfig()->profiles.front().executable == L"cmd.exe" &&
        activeConfig()->profiles.front().clipboardWrite == ClipboardPolicy::Deny &&
        activeConfig()->profiles.front().environment == Settings{{L"PROBE", L"last"}};
    settingsStage("Check page resets, validation locations and external changes while editing");
    const auto testSettingsDraft = [&] {
        const auto dialog = openSettings(window, *activeConfig());
        if (!dialog) return false;
        const auto nav = GetDlgItem(dialog, 100);
        const auto select = [&](int index) {
            SendMessageW(nav, LB_SETCURSEL, index, 0);
            SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(100, LBN_SELCHANGE), reinterpret_cast<LPARAM>(nav));
        };
        const auto text = [&](int id) {
            wchar_t value[512]{};
            GetDlgItemTextW(dialog, id, value, ARRAYSIZE(value));
            return std::wstring(value);
        };
        const auto capture = [&](const wchar_t* file) {
            const auto dir = environment(L"STILL_TEST_SETTINGS_SCREENSHOTS");
            if (dir.empty()) return true;
            RedrawWindow(dialog, nullptr, nullptr, RDW_UPDATENOW | RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
            return captureDialog(dialog, std::filesystem::path(dir) / file);
        };
        select(4);
        SetDlgItemTextW(dialog, 201, L"17");
        select(3);
        select(4);
        SetDlgItemTextW(dialog, 201, L"18");
        bool ok = !text(501).contains(L"•") && !IsWindowEnabled(GetDlgItem(dialog, 101));
        SetDlgItemTextW(dialog, 201, L"999");
        ok &= text(501).contains(L"•") && IsWindowEnabled(GetDlgItem(dialog, 101));
        select(6);
        SetDlgItemTextW(dialog, 201, L"14");
        SendDlgItemMessageW(dialog, 101, BM_CLICK, 0, 0);
        ok &= GetFocus() == GetDlgItem(dialog, 201) && text(103).contains(L"config.toml (4,") &&
              text(103).contains(L"font-size") && activeConfig()->points == 18;
        const auto resetPage = [&] {
            SendDlgItemMessageW(dialog, 131, BM_CLICK, 0, 0);
            MSG pending{};
            if (!PeekMessageW(&pending, dialog, SettingsPageCommand, SettingsPageCommand, PM_REMOVE)) return false;
            DispatchMessageW(&pending);
            return true;
        };
        ok &= resetPage();
        ok &= text(201) == L"12" && activeConfig()->points == 18;
        select(6);
        ok &= text(201) == L"14" && text(501).contains(L"•");
        select(4);
        SetDlgItemTextW(dialog, 201, L"16");
        const auto before = readConfigDocument(configPath(), writeError);
        if (!before) return false;
        auto modified = before->bytes;
        modified.replace(modified.find("font-size=18"), 12, "font-size=19");
        ok &= write(path, modified) && await([&] { return activeConfig()->points == 19 && text(103).contains(L"changed on disk"); });
        RECT hover{};
        SendMessageW(nav, LB_GETITEMRECT, 6, reinterpret_cast<LPARAM>(&hover));
        SendMessageW(nav, WM_MOUSEMOVE, 0, MAKELPARAM(16, (hover.top + hover.bottom) / 2));
        ok &= text(201) == L"16" && capture(L"font-conflict.bmp");
        SendMessageW(nav, WM_MOUSELEAVE, 0, 0);
        select(2);
        ok &= text(200) == L"Example" && !text(202).empty() && resetPage() && text(202).empty() &&
              text(201) == L"cmd.exe" && text(206).contains(L"PROBE=last");
        select(4);
        ok &= testNotice(dialog, L"Discard unsaved settings?", L"Changes since the last save will be lost.", true,
                         [&] { SendMessageW(dialog, WM_CLOSE, 0, 0); });
        ok &= IsWindow(dialog) && text(201) == L"16";
        ok &= testNotice(dialog, L"Discard unsaved settings?", L"Changes since the last save will be lost.", true,
                         [&] { SendMessageW(dialog, WM_CLOSE, 0, 0); }, true);
        const auto after = readConfigDocument(configPath(), writeError);
        ok &= !IsWindow(dialog) && after && after->bytes == modified;
        if (IsWindow(dialog)) DestroyWindow(dialog);
        return write(path, before->bytes) && await([&] { return activeConfig()->points == 18; }) && ok;
    };
    if (!replaced || !testSettingsDraft()) {
        std::fputs("Page reset, error focus, external conflict or draft discard failed.\n", stderr);
        effectiveSettings = false;
    }
    ConfigConflict conflictDetail;
    const bool conflict = !saveConfigEdits({{L"terminal", L"font-size", L"15", L"19"}}, writeError,
                                           ConfigSave::CheckConflicts, &conflictDetail) &&
                          writeError.starts_with(L"Config conflict") && conflictDetail.onDisk == L"18";
    const bool profileConflict = !saveConfigEdits({{L"PROFILE:example", L"clipboard-write", L"allow", L"ask"}},
        writeError, ConfigSave::CheckConflicts, &conflictDetail) && conflictDetail.onDisk == L"deny";
    const bool saved = saveConfigEdits({{L"terminal", L"padding", {}, L"9"},
        {L"terminal", L"update-channel", {}, L"prerelease"},
        {L"profile:Example", L"clipboard-write", L"deny", L"ask"},
        {L"environment:example", L"probe", L"last", L"updated"}}, writeError) &&
        await([&] { return activeConfig()->padding == 9 && activeConfig()->profiles.size() == 1 &&
            activeConfig()->updateChannel == UpdateChannel::Prerelease &&
            activeConfig()->profiles.front().clipboardWrite == ClipboardPolicy::Ask &&
            activeConfig()->profiles.front().environment == Settings{{L"PROBE", L"updated"}}; });
    const auto document = readConfigDocument(configPath(), writeError);
    const bool preserved = document && document->bytes.starts_with("\xef\xbb\xbf# preserve") &&
                           document->bytes.contains("font-size=18 # keep") &&
                           std::filesystem::exists(path.wstring() + L".bak");
    const std::string shortcutBase = "version=2\r\n[window]\r\npadding=9\r\n[keybindings]\r\n";
    const auto rejected = [&](std::string_view invalidChord) {
        const auto content = shortcutBase + std::string(invalidChord);
        if (!write(path, content)) return false;
        ConfigConflict unexpected;
        const bool saved = saveConfigEdits({{L"terminal", L"padding", L"9", L"13"}}, writeError,
                                           ConfigSave::CheckConflicts, &unexpected, Window::configSaveError);
        const auto disk = readConfigDocument(configPath(), writeError);
        return !saved && disk && disk->bytes == content &&
               readStartupConfig(startupError).shortcuts.empty() && !startupError.empty() &&
               await(warned) && activeConfig()->padding == 9;
    };
    settingsStage("Validate shortcut reloads");
    const bool invalidShortcut = rejected("'terminal.copy'='Broken'\r\n");
    const bool duplicateShortcut = rejected("'terminal.copy'='Ctrl+Shift+C'\r\n'terminal.paste'='ctrl+shift+c'\r\n");
    const bool validShortcut = write(path, shortcutBase + "'terminal.copy'='Alt+V'\r\n'terminal.paste'='none'\r\n") &&
        await([&] { return !warned() && activeConfig()->shortcuts.size() == 2; }) &&
        shortcutFor(still::builtinKeymap(L"mac"), readBindings(activeConfig()->shortcuts), 'V', GHOSTTY_MODS_ALT) == ShortcutAction::Copy;
    if (!profileConflict || !invalidShortcut || !duplicateShortcut || !validShortcut)
        std::fputs("Effective profile conflict and merged shortcut validation must agree with hot reload.\n", stderr);
    settingsStage("Reject an unavailable font and recreate the configuration");
    const std::string unavailableFont = "version=2\r\n[window]\r\npadding=9\r\n[font]\r\nfont='Still Test Uninstalled Font'\r\n";
    const bool rejectedFont = write(path, unavailableFont) &&
        !saveConfigEdits({{L"terminal", L"padding", L"9", L"13"}}, writeError, ConfigSave::CheckConflicts,
                         nullptr, Window::configSaveError) && writeError.find(L"monospaced") != std::wstring::npos &&
        readConfigDocument(configPath(), writeError).value_or(ConfigDocument{}).bytes == unavailableFont &&
        await(warned) && activeConfig()->padding == 9;
    if (!rejectedFont) std::fputs("A settings save must preflight the externally changed font before writing.\n", stderr);
    const bool deleted = DeleteFileW(path.c_str()) && await(warned) && activeConfig()->padding == 9;
    const bool recreated = write(path, "version=2\r\n[window]\r\npadding=11\r\n[terminal]\r\nshell='cmd'\r\n") &&
                           await([&] { return !warned() && activeConfig()->padding == 11; });
    const auto restarted = readStartupConfig(startupError);
    const bool startup = invalidEncoding && startupError.empty() && restarted.padding == 11 &&
                         restarted.shell == Shell::Cmd && activeConfig()->shell == restarted.shell;
    if (!startup) std::fputs("Startup must reject invalid encoding and accept the repaired file like hot reload.\n", stderr);
    constexpr std::string_view external = "# external save\r\nversion=2\r\n[window]\r\npadding=15\r\n[terminal]\r\nshell='cmd'\r\n";
    settingsStage("Reload theme files");
    const auto themes = folder / L"themes";
    const auto ocean = themes / L"ocean.ini";
    const std::string header = "[theme]\nversion=1\nid=ocean\nextends=still-dark\n[terminal]\nbackground=";
    const bool resources = std::filesystem::create_directory(themes, error) &&
        write(ocean, header + "#123456") && write(path, "version=2\n[appearance]\ntheme='ocean'\n[window]\npadding=11\n") &&
        await([&] { return activeConfig()->background == 0x123456; }) &&
        write(ocean, header + "#abcdef") && await([&] { return activeConfig()->background == 0xabcdef; }) &&
        write(ocean, header + "broken") && await(warned) && activeConfig()->background == 0xabcdef &&
        write(ocean, header + "#222222") && await([&] { return !warned() && activeConfig()->background == 0x222222; });
    if (!resources) std::fputs("Theme files must reload independently and preserve the last valid palette.\n", stderr);
    settingsStage("Discover font and keymap profiles");
    const auto maps = folder / L"keymaps";
    const auto fonts = folder / L"fonts";
    const auto custom = maps / L"custom.ini";
    const auto dev = fonts / L"dev.ini";
    const bool discovered = std::filesystem::create_directory(maps, error) &&
        std::filesystem::create_directory(fonts, error) &&
        write(custom, "[keymap]\nversion=1\nid=custom\nextends=mac\n[bindings]\nterminal.copy=F8") &&
        write(dev, "[font]\nversion=1\nid=dev\nfamily=Consolas\nsize=16") &&
        await([&] { return activeConfig()->fonts->find(L"dev") && activeConfig()->keymaps->find(L"custom"); });
    if (!discovered) std::fputs("New font and keymap profiles should appear without touching config.toml.\n", stderr);
    std::filesystem::remove(custom, error);
    std::filesystem::remove(dev, error);
    std::filesystem::remove(maps, error);
    std::filesystem::remove(fonts, error);
    std::filesystem::remove(ocean, error);
    std::filesystem::remove(themes, error);
    write(path, "version=2\r\n[window]\r\npadding=11\r\n[terminal]\r\nshell='cmd'\r\n");
    settingsStage("Simulate an external edit during save");
    const bool prepared = write(replacement, external);
    setConfigReplaceTestHook([](const std::wstring& target) {
        const auto next = std::filesystem::path(target).parent_path() / L"config.next";
        MoveFileExW(next.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);
    });
    const bool wrote = prepared && saveConfigEdits({{L"terminal", L"padding", L"11", L"13"}}, writeError);
    setConfigReplaceTestHook(nullptr);
    const auto warning = writeError;
    const auto committed = readConfigDocument(configPath(), writeError);
    bool preservedRace = false;
    for (const auto& entry : std::filesystem::directory_iterator(folder)) {
        const auto backup = entry.path().wstring();
        if (!backup.ends_with(L".conflict.bak")) continue;
        const auto displaced = readConfigDocument(backup, writeError);
        preservedRace |= displaced && displaced->bytes == external && warning.find(backup) != warning.npos;
        std::filesystem::remove(entry.path(), error);
    }
    const bool concurrentSave = wrote && committed && committed->value(L"terminal", L"padding") == L"13" && preservedRace;
    if (!concurrentSave) std::fputs("An editor replacement during commit must be preserved in a reported backup.\n", stderr);
    settingsStage("Stop monitoring and restore the original configuration");
    manager.monitor.reset();
    Window::showConfigStatus(manager.configStatus, L"");
    const bool restored = Window::applyConfig(original);
    SetEnvironmentVariableW(L"LOCALAPPDATA", previousLocal.empty() ? nullptr : previousLocal.c_str());
    std::filesystem::remove(path, error);
    std::filesystem::remove(path.wstring() + L".bak", error);
    std::filesystem::remove(replacement, error);
    std::filesystem::remove(folder, error);
    std::filesystem::remove(root, error);
    if (!oscPreserved || !palette)
        std::fprintf(stderr, "Hot reload reported custom/default colors #%06x and #%06x.\n", oscColor, defaultColor);
    if (!initial || !invalid || !replaced || !conflict || !saved || !preserved || !deleted || !recreated || !restored)
        std::fprintf(stderr, "Config checks (initial, invalid, replaced, conflict, saved, preserved, deleted, recreated, restored): "
                     "%d %d %d %d %d %d %d %d %d\n", initial, invalid, replaced, conflict, saved, preserved,
                     deleted, recreated, restored);
    return accepted && !requestConfigReload(window) && initial && oscPreserved && palette && invalid && effectiveSettings && replaced && conflict && saved && preserved &&
           profileConflict && invalidShortcut && duplicateShortcut && validShortcut && rejectedFont && startup &&
           deleted && recreated && resources && discovered && concurrentSave && restored && terminal.id() == session;
}
