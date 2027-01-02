bool testShellMenuAppearance(HWND owner) {
    const Config config;
    PopupMenu popup(96, config, ShellChosen);
    const std::wstring label = L"Build & Test";
    popup.append(label, 0, true);
    POINT anchor{};
    ClientToScreen(owner, &anchor);
    if (!popup.show(owner, anchor, L"Choose Shell")) return false;
    wchar_t listText[32]{};
    const bool hasLabel = SendMessageW(popup.list, LB_GETTEXT, 0, reinterpret_cast<LPARAM>(listText)) ==
                          static_cast<LRESULT>(label.size()) && listText == label;
    const bool borderless = !(GetWindowLongPtrW(popup.window, GWL_STYLE) & (WS_BORDER | WS_DLGFRAME));
    SendMessageW(popup.list, WM_KEYDOWN, VK_ESCAPE, 0);
    if (!borderless || !hasLabel || popup.window) return false;
    popup.append(L"Windows PowerShell", 2);
    if (!popup.show(owner, anchor, L"Choose Shell")) return false;
    SendMessageW(popup.list, LB_SETCURSEL, 1, 0);
    if (const auto previews = environment(L"STILL_TEST_HEADER_SCREENSHOTS"); !previews.empty()) {
        RedrawWindow(popup.window, nullptr, nullptr, RDW_UPDATENOW | RDW_INVALIDATE | RDW_ALLCHILDREN);
        if (!captureDialog(popup.window, std::filesystem::path(previews) / L"shell-menu.bmp")) return false;
    }
    SendMessageW(popup.list, WM_KEYDOWN, VK_RETURN, 0);
    MSG choice{};
    if (popup.window || !PeekMessageW(&choice, owner, ShellChosen, ShellChosen, PM_REMOVE) || choice.wParam != 2)
        return false;

    const int width = popup.width(owner), height = popup.scale(28);
    const auto windowDc = GetDC(owner);
    if (!windowDc) return false;
    const auto dc = CreateCompatibleDC(windowDc);
    const auto bitmap = CreateCompatibleBitmap(windowDc, width, height);
    ReleaseDC(owner, windowDc);
    bool matched = false;
    if (dc && bitmap) {
        const auto previous = SelectObject(dc, bitmap);
        const auto area = sizeRect(0, 0, width, height);
        popup.paintFrame(dc, area);
        const bool frameMatches = GetPixel(dc, 0, 0) == popup.edge && GetPixel(dc, 5, 14) == popup.surface;
        DRAWITEMSTRUCT draw{ODT_LISTBOX, 0, 0, ODA_DRAWENTIRE, 0, nullptr, dc, area, 0};
        // The check mark's exact pixels depend on font rasterization.
        const auto hasMark = [&](UINT item) {
            draw.itemID = item;
            popup.draw(draw);
            for (int y = 1; y < height - 1; ++y)
                for (int x = popup.scale(8); x < popup.scale(26); ++x)
                    if (GetPixel(dc, x, y) != popup.surface) return true;
            return false;
        };
        const bool ordinaryMarked = hasMark(1);
        const bool defaultMarked = hasMark(0);
        const auto background = GetPixel(dc, 5, 14);
        draw.itemState = ODS_SELECTED;
        popup.draw(draw);
        const auto hover = GetPixel(dc, 5, 14), margin = GetPixel(dc, 0, 0);
        matched = frameMatches && background == popup.surface && defaultMarked && !ordinaryMarked &&
                  hover == popup.highlight && margin == popup.surface;
        if (!matched) std::fprintf(stderr, "Menu marks default=%d ordinary=%d, background=%08lX hover=%08lX margin=%08lX.\n",
                                   defaultMarked, ordinaryMarked, background, hover, margin);
        SelectObject(dc, previous);
    }
    if (bitmap) DeleteObject(bitmap);
    if (dc) DeleteDC(dc);
    if (!matched) return false;
    for (int index = 0; index < 512; ++index) popup.append(label, index + 3);
    if (!popup.show(owner, anchor, L"Long menu")) return false;
    const bool tracked = testScrollTracking(popup.list, LB_GETTOPINDEX);
    SendMessageW(popup.list, WM_KEYDOWN, VK_ESCAPE, 0);
    return tracked && !popup.window;
}

bool testPasteReview(HWND owner) {
    struct Scenario {
        bool accept;
        bool enterEdits = false;
        bool scrolls = false;
        bool frameless = false;
    };
    static constexpr wchar_t property[] = L"Still.Test.PasteReview";
    std::wstring original = L"echo 一\n  echo 二\recho 三\r\n";
    std::wstring edited = L"\r\necho 已编辑\r\necho 一\r\n  echo 二\r\necho 三\r\n";
    for (int line = 0; line < 32; ++line) {
        original += L"echo line\r\n";
        edited += L"echo line\r\n";
    }

    for (bool accept : {false, true}) {
        Scenario scenario{accept};
        if (!SetPropW(owner, property, &scenario)) return false;
        const auto timer = SetTimer(owner, 0x4242, USER_TIMER_MINIMUM, [](HWND owner, UINT, UINT_PTR id, DWORD) {
            const auto dialog = GetWindow(owner, GW_ENABLEDPOPUP);
            const auto edit = dialog && dialog != owner ? GetDlgItem(dialog, IDC_PASTE_TEXT) : nullptr;
            if (!edit) return;
            KillTimer(owner, id);
            auto& scenario = *static_cast<Scenario*>(GetPropW(owner, property));
            RECT window{}, client{};
            GetWindowRect(dialog, &window);
            GetClientRect(dialog, &client);
            MapWindowPoints(dialog, nullptr, reinterpret_cast<POINT*>(&client), 2);
            scenario.frameless = EqualRect(&window, &client) && !(GetWindowLongPtrW(dialog, GWL_STYLE) & WS_CAPTION);
            MSG enter{edit, WM_KEYDOWN, VK_RETURN, 1};
            scenario.enterEdits = (SendMessageW(edit, WM_GETDLGCODE, VK_RETURN, reinterpret_cast<LPARAM>(&enter)) &
                                  DLGC_WANTMESSAGE) != 0;
            const auto firstLine = SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0);
            RECT area{};
            GetWindowRect(edit, &area);
            SendMessageW(edit, WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(-WHEEL_DELTA)),
                         MAKELPARAM(area.left + 5, area.top + 5));
            UINT lines = 3;
            SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
            scenario.scrolls = !lines || SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0) > firstLine;
            SendMessageW(edit, EM_LINESCROLL, 0, -100);
            scenario.scrolls &= testScrollTracking(edit, EM_GETFIRSTVISIBLELINE);
            SendMessageW(edit, EM_SETSEL, 0, 0);
            SendMessageW(edit, WM_CHAR, L'\r', 1);
            SendMessageW(edit, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L"echo 已编辑\r\n"));
            SendMessageW(dialog, WM_COMMAND, scenario.accept ? IDC_REVIEW_ACCEPT : IDCANCEL, 0);
        });
        std::wstring draft(original);
        const Config config;
        const bool accepted = timer && reviewPaste(owner, draft, config, config.points);
        if (timer) KillTimer(owner, timer);
        RemovePropW(owner, property);
        if (!scenario.frameless || !scenario.enterEdits || !scenario.scrolls ||
            accepted != accept || draft != (accept ? edited : original)) return false;
    }
    return true;
}

bool testFileWriteSlots(HWND owner);
bool testDownloadCommit();

bool testEditMenu(HWND editor, bool readOnly) {
    SendMessageW(editor, EM_SETSEL, 0, 1);
    SendMessageW(editor, WM_CONTEXTMENU, reinterpret_cast<WPARAM>(editor), -1);
    const auto list = GetFocus();
    const auto root = GetAncestor(list, GA_ROOT);
    wchar_t name[64]{};
    GetClassNameW(root, name, static_cast<int>(std::size(name)));
    if (std::wstring_view(name) != L"StillTerminal.PopupMenu") return false;
    const auto* menu = reinterpret_cast<PopupMenu*>(GetWindowLongPtrW(root, 0));
    const auto enabled = [&](WPARAM command) {
        const auto row = std::ranges::find(menu->items, command, &PopupMenu::Item::command);
        return row != menu->items.end() && row->enabled;
    };
    const bool actions = menu && menu->owner == editor && enabled(WM_COPY) &&
                         enabled(WM_CUT) == !readOnly && enabled(WM_CLEAR) == !readOnly &&
                         (!readOnly || (!enabled(WM_PASTE) && !enabled(WM_UNDO)));
    SendMessageW(list, WM_KEYDOWN, VK_END, 0);
    SendMessageW(list, WM_KEYDOWN, VK_RETURN, 0);
    MSG choice{};
    if (!PeekMessageW(&choice, editor, EditMenuChosen, EditMenuChosen, PM_REMOVE) || choice.wParam != EM_SETSEL)
        return false;
    DispatchMessageW(&choice);
    DWORD start{}, end{};
    SendMessageW(editor, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    return actions && GetFocus() == editor && start == 0 && end == static_cast<DWORD>(GetWindowTextLengthW(editor));
}

bool testClipboardReview(HWND owner, std::wstring_view title, const auto& review,
                         const std::wstring& screenshot = {}) {
    struct Scenario {
        const std::wstring& text;
        std::wstring_view title;
        const std::wstring& screenshot;
        bool inspected = false;
    };
    static constexpr wchar_t property[] = L"Still.Test.ClipboardReview";
    std::wstring text = L"Sample clipboard text from a terminal program.\r\n"
                        L"This is a multiline clipboard request.\r\n\r\n";
    text.resize(8191, L'a');
    text += L"\U0001f642\r\n";
    for (int line = 0; line < 100; ++line) text += L"clipboard line\r\n";
    text += L"End of clipboard \U0001f642";
    Scenario scenario{text, title, screenshot};
    if (!SetPropW(owner, property, &scenario)) return false;
    const auto timer = SetTimer(owner, 0x4244, USER_TIMER_MINIMUM, [](HWND parent, UINT, UINT_PTR id, DWORD) {
        const auto dialog = GetWindow(parent, GW_ENABLEDPOPUP);
        const auto edit = dialog && dialog != parent ? GetDlgItem(dialog, IDC_PASTE_TEXT) : nullptr;
        if (!edit) return;
        KillTimer(parent, id);
        auto& state = *static_cast<Scenario*>(GetPropW(parent, property));
        wchar_t title[64]{};
        GetWindowTextW(dialog, title, ARRAYSIZE(title));
        const bool captured = state.screenshot.empty() || captureDialog(dialog, state.screenshot);
        const auto length = GetWindowTextLengthW(edit);
        std::wstring displayed(static_cast<size_t>(length) + 1, L'\0');
        GetWindowTextW(edit, displayed.data(), length + 1);
        displayed.resize(length);
        SendMessageW(edit, EM_SETSEL, length, length);
        SendMessageW(edit, EM_SCROLLCARET, 0, 0);
        state.inspected = captured && title == state.title && displayed == state.text &&
                          (GetWindowLongPtrW(edit, GWL_STYLE) & ES_READONLY) &&
                          SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0) > 0 && testEditMenu(edit, true);
        SendMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
    });
    const bool denied = timer && !review(text);
    if (timer) KillTimer(owner, timer);
    RemovePropW(owner, property);
    return denied && scenario.inspected;
}

bool testPasteEditor(HWND owner, const Config& config) {
    constexpr auto property = L"Still.Test.PasteEditor";
    constexpr UINT_PTR timerId = 0x4245;
    bool edited = false;
    if (!SetPropW(owner, property, &edited)) return false;
    const auto timer = SetTimer(owner, timerId, USER_TIMER_MINIMUM, [](HWND parent, UINT, UINT_PTR id, DWORD) {
        const auto dialog = GetWindow(parent, GW_ENABLEDPOPUP);
        const auto editor = dialog && dialog != parent ? GetDlgItem(dialog, IDC_PASTE_TEXT) : nullptr;
        if (!editor) return;
        KillTimer(parent, id);
        auto& inspected = *static_cast<bool*>(GetPropW(parent, L"Still.Test.PasteEditor"));
        inspected = GetFocus() == editor && !(GetWindowLongPtrW(editor, GWL_STYLE) & ES_READONLY) &&
                    testEditMenu(editor, false);
        const auto length = GetWindowTextLengthW(editor);
        SendMessageW(editor, EM_SETSEL, static_cast<WPARAM>(length), length);
        SendMessageW(editor, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L"\r\nthird line"));
        BYTE keys[256]{};
        if (!GetKeyboardState(keys)) {
            inspected = false;
            SendMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
            return;
        }
        const auto previous = keys[VK_CONTROL];
        keys[VK_CONTROL] = 0x80;
        if (SetKeyboardState(keys)) {
            SendMessageW(editor, WM_KEYDOWN, VK_RETURN, 0);
            keys[VK_CONTROL] = previous;
            if (!SetKeyboardState(keys)) inspected = false;
        } else {
            inspected = false;
        }
        if (IsWindowVisible(dialog)) {
            inspected = false;
            SendMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
        }
    });
    std::wstring text = L"first line\nsecond line";
    const bool accepted = timer && reviewPaste(owner, text, config, config.points);
    if (timer) KillTimer(owner, timer);
    RemovePropW(owner, property);
    return accepted && edited && text == L"first line\r\nsecond line\r\nthird line";
}

bool testCloseReview(HWND owner, const wchar_t* heading, bool accept, const auto& requestClose) {
    struct Scenario {
        const wchar_t* heading;
        bool accept;
        bool valid = false;
    } scenario{heading, accept};
    static constexpr wchar_t property[] = L"Still.Test.CloseReview";
    if (!SetPropW(owner, property, &scenario)) return false;
    const auto timer = SetTimer(owner, 0x4243, USER_TIMER_MINIMUM, [](HWND owner, UINT, UINT_PTR id, DWORD) {
        const auto dialog = GetWindow(owner, GW_ENABLEDPOPUP);
        if (!dialog || dialog == owner || !GetDlgItem(dialog, IDC_REVIEW_ACCEPT)) return;
        KillTimer(owner, id);
        auto& scenario = *static_cast<Scenario*>(GetPropW(owner, property));
        wchar_t heading[64]{};
        GetWindowTextW(dialog, heading, static_cast<int>(std::size(heading)));
        const auto cancel = GetDlgItem(dialog, IDCANCEL);
        RECT area{}, bounds{};
        GetClientRect(owner, &area);
        MapWindowPoints(owner, nullptr, reinterpret_cast<POINT*>(&area), 2);
        GetWindowRect(dialog, &bounds);
        const bool centered = std::abs(area.left + area.right - bounds.left - bounds.right) <= 1 &&
                              std::abs(area.top + area.bottom - bounds.top - bounds.bottom) <= 1;
        scenario.valid = std::wstring_view(heading) == scenario.heading &&
            !IsWindowEnabled(owner) && GetFocus() == cancel && centered;
        if (!scenario.valid)
            std::fprintf(stderr, "Close review title '%ls' expected '%ls', owner disabled=%d, Cancel focused=%d, centered=%d\n",
                heading, scenario.heading, !IsWindowEnabled(owner), GetFocus() == cancel, centered);
        SendMessageW(owner, WM_CLOSE, 0, 0);
        const auto button = GetDlgItem(dialog, scenario.accept ? IDC_REVIEW_ACCEPT : IDCANCEL);
        if (scenario.accept) SetFocus(button);
        MSG key{button, WM_KEYDOWN, static_cast<WPARAM>(scenario.accept ? VK_RETURN : VK_ESCAPE), 1};
        if (!IsDialogMessageW(dialog, &key)) DispatchMessageW(&key);
        PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
    });
    if (timer) {
        requestClose();
        KillTimer(owner, timer);
    }
    RemovePropW(owner, property);
    return scenario.valid;
}

bool testNotice(HWND owner, std::wstring_view heading, std::wstring_view message, bool hasAction,
                const std::function<void()>& show, bool confirm = false) {
    struct Scenario {
        std::wstring_view heading, message;
        bool hasAction, confirm;
        bool valid = false;
    } scenario{heading, message, hasAction, confirm};
    static constexpr wchar_t property[] = L"Still.Test.Notice";
    if (!SetPropW(owner, property, &scenario)) return false;
    const auto timer = SetTimer(owner, 0x4244, USER_TIMER_MINIMUM, [](HWND owner, UINT, UINT_PTR id, DWORD) {
        const auto dialog = GetWindow(owner, GW_ENABLEDPOPUP);
        if (!dialog || dialog == owner || !GetDlgItem(dialog, IDC_REVIEW_ACCEPT)) return;
        KillTimer(owner, id);
        auto& scenario = *static_cast<Scenario*>(GetPropW(owner, property));
        const auto accept = GetDlgItem(dialog, IDC_REVIEW_ACCEPT);
        const auto cancel = GetDlgItem(dialog, IDCANCEL);
        const auto focused = scenario.hasAction ? cancel : accept;
        wchar_t actualHeading[64]{};
        std::wstring note(scenario.message.size() + 2, L'\0');
        GetDlgItemTextW(dialog, IDC_REVIEW_HEADING, actualHeading, static_cast<int>(std::size(actualHeading)));
        note.resize(GetDlgItemTextW(dialog, IDC_REVIEW_NOTE, note.data(), static_cast<int>(note.size())));
        scenario.valid = !IsWindowEnabled(owner) && GetFocus() == focused && testButtonBackground(accept) &&
            (IsWindowVisible(cancel) != FALSE) == scenario.hasAction &&
            (GetWindowLongPtrW(accept, GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW &&
            !(GetWindowLongPtrW(dialog, GWL_STYLE) & WS_CAPTION) &&
            actualHeading == scenario.heading && note == scenario.message;
        if (scenario.heading == L"Review legacy settings") {
            const auto dir = environment(L"STILL_TEST_SETTINGS_SCREENSHOTS");
            if (!dir.empty()) {
                const std::filesystem::path folder(dir);
                scenario.valid &= captureDialog(dialog, folder / L"import-preview.bmp");
                SetEnvironmentVariableW(L"STILL_TEST_SYSTEM_COLORS", L"1");
                SendMessageW(dialog, WM_SYSCOLORCHANGE, 0, 0);
                RedrawWindow(dialog, nullptr, nullptr, RDW_UPDATENOW | RDW_INVALIDATE | RDW_ALLCHILDREN);
                scenario.valid &= captureDialog(dialog, folder / L"import-system.bmp");
                SetEnvironmentVariableW(L"STILL_TEST_SYSTEM_COLORS", nullptr);
            }
        }
        if (scenario.heading == L"File still saving") {
            const auto path = environment(L"STILL_TEST_SAVE_SCREENSHOT");
            if (!path.empty()) scenario.valid &= captureDialog(dialog, path);
        }
        if (!scenario.valid)
            std::fprintf(stderr, "Notice '%ls' (%ls), owner disabled=%d, default button focused=%d\n",
                         actualHeading, note.c_str(), !IsWindowEnabled(owner), GetFocus() == focused);
        if (scenario.confirm) {
            SendMessageW(dialog, WM_COMMAND, IDC_REVIEW_ACCEPT, 0);
            return;
        }
        MSG key{focused, WM_KEYDOWN, static_cast<WPARAM>(scenario.hasAction ? VK_ESCAPE : VK_RETURN), 1};
        if (!IsDialogMessageW(dialog, &key)) DispatchMessageW(&key);
        PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
    });
    if (timer) {
        show();
        KillTimer(owner, timer);
    }
    RemovePropW(owner, property);
    return scenario.valid;
}
