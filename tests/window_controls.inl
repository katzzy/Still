bool saveWindowPreview(const std::filesystem::path& path, std::span<const uint32_t> pixels, LONG width, LONG height) {
    const auto bytes = static_cast<DWORD>(width * height * sizeof(uint32_t));
    constexpr DWORD offset = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    const BITMAPFILEHEADER header{0x4d42, offset + bytes, 0, 0, offset};
    const BITMAPINFOHEADER info{sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB, bytes, 0, 0, 0, 0};
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(&header), sizeof(header));
    file.write(reinterpret_cast<const char*>(&info), sizeof(info));
    file.write(reinterpret_cast<const char*>(pixels.data()), bytes);
    return static_cast<bool>(file);
}

bool captureDialog(HWND dialog, const std::filesystem::path& file) {
    RECT area{};
    if (!GetClientRect(dialog, &area) || IsRectEmpty(&area)) return false;
    const auto desktop = GetDC(nullptr);
    const auto memory = CreateCompatibleDC(desktop);
    const BITMAPINFO info{{sizeof(BITMAPINFOHEADER), area.right, -area.bottom, 1, 32, BI_RGB}};
    void* pixels = nullptr;
    const auto bitmap = CreateDIBSection(desktop, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    bool saved = false;
    if (desktop && memory && bitmap) {
        const auto previous = SelectObject(memory, bitmap);
        if (PrintWindow(dialog, memory, PW_CLIENTONLY | PW_RENDERFULLCONTENT)) {
            if (GetDlgItem(dialog, IDC_REVIEW_HEADING))
                SendMessageW(dialog, WM_PRINT, reinterpret_cast<WPARAM>(memory),
                             PRF_CLIENT | PRF_ERASEBKGND | PRF_CHILDREN);
            const auto count = static_cast<size_t>(area.right) * area.bottom;
            saved = saveWindowPreview(file, {static_cast<uint32_t*>(pixels), count}, area.right, area.bottom);
        }
        SelectObject(memory, previous);
    }
    if (bitmap) DeleteObject(bitmap);
    if (memory) DeleteDC(memory);
    if (desktop) ReleaseDC(nullptr, desktop);
    return saved;
}

bool testButtonBackground(HWND button) {
    // A system background fill cannot preserve both black and white pixels.
    const auto dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    const auto bitmap = CreateBitmap(2, 1, 1, 1, nullptr);
    bool preserved = false;
    if (bitmap) {
        const auto previous = SelectObject(dc, bitmap);
        SetPixel(dc, 0, 0, RGB(0, 0, 0));
        SetPixel(dc, 1, 0, RGB(255, 255, 255));
        preserved = SendMessageW(button, WM_ERASEBKGND, reinterpret_cast<WPARAM>(dc), 0) != 0 &&
                    GetPixel(dc, 0, 0) == RGB(0, 0, 0) && GetPixel(dc, 1, 0) == RGB(255, 255, 255);
        SelectObject(dc, previous);
        DeleteObject(bitmap);
    }
    DeleteDC(dc);
    if (!preserved) std::fputs("Owner-drawn buttons must not flash a system background before WM_DRAWITEM.\n", stderr);
    return preserved;
}

bool testDialogCaption(HWND dialog, HWND content) {
    const auto close = FindWindowExW(dialog, nullptr, L"Button", L"Close window");
    RECT button{}, body{};
    if (!close || !testButtonBackground(close) || !GetWindowRect(close, &button) ||
        !GetWindowRect(content, &body) || body.top < button.bottom)
        return false;
    const int y = (button.top + button.bottom) / 2;
    if (const auto maximize = FindWindowExW(dialog, nullptr, L"Button", L"Maximize")) {
        RECT bounds{};
        if (!GetWindowRect(maximize, &bounds)) return false;
        const auto center = MAKELPARAM((bounds.left + bounds.right) / 2, y);
        if (SendMessageW(maximize, WM_NCHITTEST, 0, center) != HTTRANSPARENT ||
            SendMessageW(dialog, WM_NCHITTEST, 0, center) != HTMAXBUTTON) return false;
    }
    const int drag = button.left - pixels(65, GetDpiForWindow(dialog));
    return SendMessageW(dialog, WM_NCHITTEST, 0, MAKELPARAM(drag, y)) == HTCAPTION &&
           SendMessageW(dialog, WM_NCHITTEST, 0, MAKELPARAM((button.left + button.right) / 2, y)) == HTCLIENT;
}

template<typename Open>
bool testImageViewerDialog(HWND owner, std::wstring_view dimensions, Open open, std::wstring screenshot = {}) {
    struct Probe {
        std::wstring_view dimensions;
        std::wstring screenshot;
        ULONGLONG deadline = GetTickCount64() + 5000;
        int step = 0;
        bool passed = false;
    } probe{dimensions, std::move(screenshot)};
    constexpr UINT_PTR timer = 243;
    constexpr auto property = L"Still.ImageViewerProbe";
    if (!SetPropW(owner, property, &probe)) return false;
    const auto polling = SetTimer(owner, timer, 35, [](HWND hwnd, UINT, UINT_PTR, DWORD) {
        auto* state = static_cast<Probe*>(GetPropW(hwnd, L"Still.ImageViewerProbe"));
        const auto dialog = GetLastActivePopup(hwnd);
        if (!state || dialog == hwnd || !GetDlgItem(dialog, IDC_IMAGE_CANVAS)) return;
        if (GetTickCount64() >= state->deadline) {
            state->passed = false;
            SendMessageW(dialog, WM_CLOSE, 0, 0);
            return;
        }
        wchar_t status[128]{};
        GetDlgItemTextW(dialog, IDC_IMAGE_STATUS, status, ARRAYSIZE(status));
        const std::wstring_view label(status);
        if (state->dimensions == L"Image could not be opened." && label == state->dimensions) {
            state->passed = !IsWindowEnabled(GetDlgItem(dialog, IDC_IMAGE_FIT)) &&
                            !IsWindowEnabled(GetDlgItem(dialog, IDC_IMAGE_ACTUAL));
            SendMessageW(dialog, WM_CLOSE, 0, 0);
            return;
        }
        if (label.find(L'×') == label.npos || !label.starts_with(state->dimensions)) return;
        const auto canvas = GetDlgItem(dialog, IDC_IMAGE_CANVAS);
        if (state->step == 0) {
            if (!testDialogCaption(dialog, canvas)) {
                std::fputs("The image viewer has a draggable caption above its canvas.\n", stderr);
                SendMessageW(dialog, WM_CLOSE, 0, 0);
                return;
            }
            SendMessageW(dialog, WM_COMMAND, IDC_IMAGE_ACTUAL, 0);
        } else if (state->step == 1 && label.ends_with(L"100%")) {
            POINT anchor{80, 80};
            ClientToScreen(canvas, &anchor);
            SendMessageW(canvas, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), MAKELPARAM(anchor.x, anchor.y));
        } else if (state->step == 2 && label.ends_with(L"120%")) {
            SendMessageW(canvas, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(80, 80));
            SendMessageW(canvas, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(52, 54));
            SendMessageW(canvas, WM_LBUTTONUP, 0, MAKELPARAM(52, 54));
            SendMessageW(dialog, WM_COMMAND, IDC_IMAGE_ACTUAL, 0);
        } else if (state->step == 3 && label.ends_with(L"100%")) {
            state->passed = state->screenshot.empty() || captureDialog(dialog, state->screenshot);
            if (state->passed) PostMessageW(GetFocus(), WM_KEYDOWN, VK_ESCAPE, 1);
            else SendMessageW(dialog, WM_CLOSE, 0, 0);
            return;
        }
        ++state->step;
    });
    if (polling) open();
    KillTimer(owner, timer);
    RemovePropW(owner, property);
    return polling && probe.passed;
}

class TestTaskbar final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, ITaskbarList3> {
public:
    struct Call {
        TBPFLAG state;
        ULONGLONG completed = 0, total = 0;
        bool operator==(const Call&) const = default;
    };
    std::vector<Call> calls;
    bool failNextValue = false;

    IFACEMETHODIMP SetProgressState(HWND, TBPFLAG state) override {
        calls.push_back({state});
        return S_OK;
    }
    IFACEMETHODIMP SetProgressValue(HWND, ULONGLONG completed, ULONGLONG total) override {
        calls.push_back({TBPF_NOPROGRESS, completed, total});
        return std::exchange(failNextValue, false) ? E_FAIL : S_OK;
    }
    IFACEMETHODIMP HrInit() override { return E_NOTIMPL; }
    IFACEMETHODIMP AddTab(HWND) override { return E_NOTIMPL; }
    IFACEMETHODIMP DeleteTab(HWND) override { return E_NOTIMPL; }
    IFACEMETHODIMP ActivateTab(HWND) override { return E_NOTIMPL; }
    IFACEMETHODIMP SetActiveAlt(HWND) override { return E_NOTIMPL; }
    IFACEMETHODIMP MarkFullscreenWindow(HWND, BOOL) override { return E_NOTIMPL; }
    IFACEMETHODIMP RegisterTab(HWND, HWND) override { return E_NOTIMPL; }
    IFACEMETHODIMP UnregisterTab(HWND) override { return E_NOTIMPL; }
    IFACEMETHODIMP SetTabOrder(HWND, HWND) override { return E_NOTIMPL; }
    IFACEMETHODIMP SetTabActive(HWND, HWND, DWORD) override { return E_NOTIMPL; }
    IFACEMETHODIMP ThumbBarAddButtons(HWND, UINT, LPTHUMBBUTTON) override { return E_NOTIMPL; }
    IFACEMETHODIMP ThumbBarUpdateButtons(HWND, UINT, LPTHUMBBUTTON) override { return E_NOTIMPL; }
    IFACEMETHODIMP ThumbBarSetImageList(HWND, HIMAGELIST) override { return E_NOTIMPL; }
    IFACEMETHODIMP SetOverlayIcon(HWND, HICON, LPCWSTR) override { return E_NOTIMPL; }
    IFACEMETHODIMP SetThumbnailTooltip(HWND, LPCWSTR) override { return E_NOTIMPL; }
    IFACEMETHODIMP SetThumbnailClip(HWND, RECT*) override { return E_NOTIMPL; }
};

bool testWindowGeometry() {
    const ChromePalette contrast(ThemeColors{}, true);
    for (const auto& preset : loadThemes()->entries) {
        for (bool highContrast : {false, true}) {
            const ChromePalette colors(preset.colors, highContrast);
            const auto focused = colors.editor(true, false, true);
            const auto disabled = colors.editor(false, true, true);
            const auto active = colors.tab(true, true);
            if (focused.fill != (highContrast ? colors.field : colors.hover) || focused.edge != colors.focus ||
                disabled.fill != colors.field || disabled.ink != colors.disabled || disabled.edge != colors.disabled ||
                active.fill != colors.selected || active.ink != colors.selectedInk ||
                colors.tab(false, true).fill != colors.hover || colors.panel != colors.window) return false;
        }
    }
    const auto primary = contrast.button(true, false, false, true, true);
    const auto pressed = contrast.button(true, true, true, true, true);
    const auto disabled = contrast.button(false, true, false, false, true);
    if (primary.edge != contrast.selectedInk || pressed.fill != contrast.ink ||
        pressed.ink != contrast.window || disabled.ink != contrast.disabled || disabled.fill != contrast.field)
        return false;
    if (chromeAnimationsEnabled(contrast)) return false;
    for (const UINT dpi : {96u, 120u, 144u, 168u, 192u}) {
        const RECT paneArea{0, 0, 300, 120}, content{0, 0, 286, 120};
        for (int padding : {0, 1, 2, 12}) {
            const auto marker = paneIndicator(paneArea, content, dpi, padding);
            RECT grid = content, overlap{};
            InflateRect(&grid, -padding, -padding);
            if (IsRectEmpty(&marker) || IntersectRect(&overlap, &grid, &marker)) return false;
        }
        const auto width = MulDiv(400, dpi, 96);
        const auto header = layoutHeader(width, dpi, 12, 10, 0, 0);
        if (header.caption[1].bottom != pixels(40, dpi) || header.plus.bottom - header.plus.top != pixels(32, dpi) ||
            header.tabs[10].hit.right > header.next.left || header.next.right > header.plus.left ||
            header.offset == 0 || IsRectEmpty(&header.tabs[10].hit) || !IsRectEmpty(&header.tabs[0].hit) ||
            header.shellMenu.right >= header.caption[0].left ||
            !header.containsTabControl({header.plus.left + 1, header.plus.top + 1}) ||
            header.containsTabControl({header.shellMenu.right + 2, header.plus.top + 1})) return false;
        const RECT area{0, 0, width, 253};
        const auto horizontal = layoutSplit(area, dpi, false, 0.7);
        const auto vertical = layoutSplit(area, dpi, true, 0.3);
        if (horizontal.first.right != horizontal.divider.left || horizontal.divider.right != horizontal.second.left ||
            horizontal.second.right != area.right || vertical.first.bottom != vertical.divider.top ||
            vertical.divider.bottom != vertical.second.top || vertical.second.bottom != area.bottom) return false;
    }
    return true;
}
