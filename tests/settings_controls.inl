bool testControlPixels(HWND selector, const auto& check) {
    RECT area{};
    if (!selector || !GetClientRect(selector, &area)) return false;
    const auto screen = GetDC(selector);
    if (!screen) return false;
    const auto dc = CreateCompatibleDC(screen);
    const auto bitmap = CreateCompatibleBitmap(screen, area.right, area.bottom);
    ReleaseDC(selector, screen);
    bool themed = false;
    if (dc && bitmap) {
        const auto previous = SelectObject(dc, bitmap);
        SendMessageW(selector, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
        themed = check(dc, area);
        SelectObject(dc, previous);
    }
    if (bitmap) DeleteObject(bitmap);
    if (dc) DeleteDC(dc);
    return themed;
}

bool testSettingsSelector(HWND selector, const Config& config) {
    const bool themed = testControlPixels(selector, [&](HDC dc, RECT area) {
        const auto sample = GetPixel(dc, area.right / 2, area.bottom / 2);
        const ChromePalette colors(config, highContrastEnabled());
        return sample == winColor(colors.field) || sample == winColor(colors.hover);
    });
    return themed && (GetWindowLongPtrW(selector, GWL_STYLE) & CBS_OWNERDRAWFIXED) &&
           SendMessageW(selector, CB_GETCOUNT, 0, 0) == 2 && SendMessageW(selector, CB_GETCURSEL, 0, 0) == 0;
}

bool testSettingsEdit(HWND edit) {
    RECT frame{}, client{};
    if (!edit || !GetWindowRect(edit, &frame) || !GetClientRect(edit, &client)) return false;
    MapWindowPoints(edit, HWND_DESKTOP, reinterpret_cast<POINT*>(&client), 2);
    return !(GetWindowLongPtrW(edit, GWL_STYLE) & WS_BORDER) &&
           client.left - frame.left == 1 && frame.right - client.right == 1 &&
           client.top - frame.top == frame.bottom - client.bottom && client.top > frame.top;
}

bool testSettingsPreview(HWND dialog, const Config& config) {
    constexpr int Width = 360, Height = 110, Ligatures = 202, PreviewControl = 113;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = Width;
    info.bmiHeader.biHeight = -Height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* pixels = nullptr;
    const auto dc = CreateCompatibleDC(nullptr);
    const auto bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    bool passed = false;
    if (dc && bitmap && pixels) {
        const auto previous = SelectObject(dc, bitmap);
        const auto combo = GetDlgItem(dialog, Ligatures);
        const auto original = static_cast<int>(SendMessageW(combo, BM_GETCHECK, 0, 0));
        const DRAWITEMSTRUCT item{ODT_STATIC, PreviewControl, 0, ODA_DRAWENTIRE, 0,
                                  GetDlgItem(dialog, PreviewControl), dc, {0, 0, Width, Height}, 0};
        const auto draw = [&](int enabled) {
            SendMessageW(combo, BM_SETCHECK, enabled, 0);
            SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(Ligatures, BN_CLICKED), reinterpret_cast<LPARAM>(combo));
            SendMessageW(dialog, WM_DRAWITEM, PreviewControl, reinterpret_cast<LPARAM>(&item));
            GdiFlush();
        };
        const auto* sample = static_cast<const uint32_t*>(pixels);
        draw(0);
        const std::vector<uint32_t> ligatures(sample, sample + Width * Height);
        draw(1);
        const auto background = highContrastEnabled() ? GetSysColor(COLOR_WINDOW) : winColor(config.chromeBackground);
        const uint32_t expected = (uint32_t{GetRValue(background)} << 16) |
                                  (uint32_t{GetGValue(background)} << 8) | GetBValue(background);
        passed = (sample[0] & 0xffffff) == expected &&
                 !std::equal(ligatures.begin(), ligatures.end(), sample, [](auto a, auto b) {
                     return (a & 0xffffff) == (b & 0xffffff);
                 });
        const auto margin = MulDiv(12, GetDpiForWindow(dialog), 96);
        const int bottomRow = Height - 2 * margin + margin / 2;
        for (size_t index = 0; index < config.ansi.size(); ++index) {
            const int x = margin + (Width - 2 * margin) * static_cast<int>(2 * index + 1) / 32;
            const auto color = highContrastEnabled() ?
                GetSysColor(index < 8 ? COLOR_WINDOWTEXT : COLOR_HIGHLIGHT) : winColor(config.ansi[index]);
            passed &= GetPixel(dc, x, bottomRow) == color;
        }
        draw(original);
        SelectObject(dc, previous);
    }
    if (bitmap) DeleteObject(bitmap);
    if (dc) DeleteDC(dc);
    return passed;
}

void settingsStage(const char* stage) {
    std::fprintf(stderr, "[settings-reload pid=%lu] %s\n", GetCurrentProcessId(), stage);
    std::fflush(stderr);
}
