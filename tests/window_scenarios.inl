// Compiled into a separate executable so the tests drive the real window procedure.
int runWindowTests() {
    const auto hwnd = createWindow({});
    if (!hwnd) {
        std::fputs("Could not create the test window.\n", stderr);
        return 1;
    }
    auto& window = *reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    const auto require = [](bool success, const char* message) {
        if (!success) std::fprintf(stderr, "%s\n", message);
        return success;
    };
    const auto canceled = [&] {
        return window.tabDrag_ == SIZE_MAX && !window.draggingTab_ && !window.dividerDrag_ &&
               !window.pointerPane_ && !window.selectionDrag_ && !window.selectionStarted_ && !window.appMouseDrag_ &&
               GetCapture() != hwnd;
    };
    const auto mouse = [&](UINT message, RECT area) {
        SendMessageW(hwnd, message, message == WM_LBUTTONUP ? 0 : MK_LBUTTON,
                     MAKELPARAM((area.left + area.right) / 2, (area.top + area.bottom) / 2));
    };
    const auto tests = [&] {
        if (!require(window.graphicsReady_, "Initial DirectWrite resources")) return false;
        const auto dpi = window.graphics_.fontDpi();
        const auto width = window.graphics_.cellWidth(), height = window.graphics_.cellHeight();
        if (!require(!window.graphics_.setFont(0, dpi * 2) && window.graphics_.fontDpi() == dpi &&
                     window.graphics_.cellWidth() == width && window.graphics_.cellHeight() == height,
                     "A failed font update retained DPI and metrics")) return false;
        if (!require(window.graphics_.setFont(window.points_ + 4, dpi) && window.graphics_.cellHeight() > height,
                     "A successful font update committed the new grid")) return false;

        constexpr auto shortcut = GHOSTTY_MODS_CTRL | GHOSTTY_MODS_SHIFT;
        const auto original = window.terminal()->id();
        window.shortcut('T', shortcut);
        const auto second = window.terminal()->id();
        if (!require(window.tabs_.size() == 2 && second != original, "New tab is active")) return false;

        mouse(WM_LBUTTONDOWN, window.tabs_[0].hit);
        if (!require(window.tabDrag_ == 0, "Mouse down starts tab drag")) return false;
        SendMessageW(hwnd, WM_CAPTURECHANGED, 0, 0);
        mouse(WM_MOUSEMOVE, window.tabs_[1].hit);
        if (!require(canceled() && window.tabs_[0].focus->terminal->id() == original,
                     "Capture loss canceled drag and prevented reorder")) return false;

        mouse(WM_LBUTTONDOWN, window.tabs_[0].hit);
        mouse(WM_MOUSEMOVE, window.tabs_[1].hit);
        if (!require(window.active_ == 1 && window.terminal()->id() == original &&
                     window.tabs_[0].focus->terminal->id() == second,
                     "Dragging reorders tabs and keeps the dragged session active")) return false;
        window.shortcut('W', shortcut);
        mouse(WM_MOUSEMOVE, window.tabs_[0].hit);
        if (!require(canceled() && window.tabs_.size() == 1 && window.terminal()->id() == second,
                     "Closing a dragged tab restores focus and cancels capture")) return false;

        window.shortcut('D', shortcut);
        auto& root = *window.tabs_[0].root;
        if (!require(root.second && window.focus() == root.second.get(), "Splitting focuses the new pane")) return false;
        mouse(WM_LBUTTONDOWN, root.divider);
        if (!require(window.dividerDrag_ == &root, "Clicking divider starts pane drag")) return false;
        window.shortcut('W', shortcut);
        mouse(WM_MOUSEMOVE, window.focus()->area);
        if (!require(canceled() && window.focus() == window.tabs_[0].root.get() &&
                     window.terminal()->id() == second,
                     "Closing split cancels divider drag and restores focus to the surviving pane")) return false;

        const auto area = window.focus()->area;
        const int x = area.left + window.padding() + window.graphics_.cellWidth() * 4;
        const int y = area.top + window.padding() + window.graphics_.cellHeight() * 4;
        const RECT cell = sizeRect(x, y, 1, 1);
        const RECT jitter = sizeRect(x + 1, y, 1, 1);
        const auto background = window.terminal()->frame().rows.at(4).at(4).background;
        mouse(WM_LBUTTONDOWN, cell);
        mouse(WM_MOUSEMOVE, jitter);
        mouse(WM_LBUTTONUP, jitter);
        if (!require(canceled() && window.terminal()->frame().rows.at(4).at(4).background == background,
                     "Clicking with small mouse movement leaves the blank cell unselected")) return false;

        const RECT end = sizeRect(x + window.graphics_.cellWidth() * 3, y, 1, 1);
        mouse(WM_LBUTTONDOWN, cell);
        mouse(WM_MOUSEMOVE, end);
        mouse(WM_LBUTTONUP, end);
        return require(canceled() && window.terminal()->frame().rows.at(4).at(4).background != background,
                       "Dragging across cells still highlights the selection");
    };

    const bool passed = tests();
    SendMessageW(hwnd, WM_CLOSE, 0, 0);
    const auto deadline = GetTickCount64() + 10000;
    while (IsWindow(hwnd) && GetTickCount64() < deadline) {
        MSG message{};
        while (IsWindow(hwnd) && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (window.pretranslate(message)) continue;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        Sleep(10);
    }
    const bool closed = require(!IsWindow(hwnd), "Test window and retired sessions shut down");
    return passed && closed ? 0 : 1;
}
