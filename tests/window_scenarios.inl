// Compiled into a separate executable so the tests drive the real window procedure.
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

bool testKittyCompositing(Graphics& graphics) {
    constexpr uint32_t background = 0x202020, cellBackground = 0x102030;
    const int cellWidth = graphics.cellWidth(), cellHeight = graphics.cellHeight();
    const int width = cellWidth * 4, height = cellHeight * 2;
    Frame frame;
    frame.background = background;
    auto& row = frame.rows.emplace_back(2);
    row[0].background = cellBackground;
    row[1].background = background;
    auto& textRow = frame.rows.emplace_back(2, Cell{.background = background});
    textRow[0].text = L"A";
    textRow[0].foreground = 0xffffff;
    frame.rowStates = {{1}, {2}};
    auto pixels = std::make_shared<Frame::Image::Pixels>();
    pixels->width = pixels->height = 1;
    pixels->bgra = {0, 0, 255, 255};
    auto batch = std::make_shared<Frame::ImageBatch>();
    auto& image = batch->placements.emplace_back();
    frame.imageBatch = batch;
    image.generation = 1;
    image.pixels = pixels;
    image.width = cellWidth * 3;
    image.height = cellHeight;
    image.sourceWidth = image.sourceHeight = 1;
    const auto matches = [&](GhosttyImageLayer layer, uint32_t firstCell) {
        image.layer = layer;
        if (!graphics.begin(width, height, background)) return false;
        graphics.terminal(0, frame, {0, 0, 2 * cellWidth, height}, 0, false, false, true);
        const auto rendered = GraphicsTestAccess::readFrame(graphics);
        if (rendered.size() != static_cast<size_t>(width) * height) return false;
        const auto sample = [&](int column) { return rendered[cellHeight / 2 * width + column] & 0xffffff; };
        return sample(cellWidth / 2) == firstCell &&
               sample(cellWidth + cellWidth / 2) == 0xff0000 &&
               sample(cellWidth * 2) == background;
    };
    if (!matches(GHOSTTY_IMAGE_LAYER_BELOW_BACKGROUND, cellBackground) ||
        !matches(GHOSTTY_IMAGE_LAYER_BELOW_TEXT, 0xff0000) ||
        GraphicsTestAccess::atlas(graphics).hits == 0 ||
        !matches(GHOSTTY_IMAGE_LAYER_ABOVE_TEXT, 0xff0000) ||
        !GraphicsTestAccess::retained(graphics, 0)) return false;
    return matches(GHOSTTY_IMAGE_LAYER_ABOVE_TEXT, 0xff0000) &&
           GraphicsTestAccess::paintedRows(graphics) == 0;
}

bool testInlineCompositing(HWND hwnd, Graphics& graphics, uint32_t background, uint32_t foreground) {
    const auto cellWidth = graphics.cellWidth(), cellHeight = graphics.cellHeight();
    Config config;
    config.background = background;
    config.foreground = foreground;
    Terminal left(hwnd, 100, config, L""), right(hwnd, 101, config, L"");
    if (!TerminalTestAccess::resizeGrid(left, 4, 3, cellWidth, cellHeight) ||
        !TerminalTestAccess::resizeGrid(right, 4, 3, cellWidth, cellHeight)) return false;
    TerminalTestAccess::output(left, "\x1b[?25l\x1b[?80h\x1bP0;1q\"1;1;100;6#1;2;100;0;0!100~\x1b\\");
    TerminalTestAccess::output(right, "\x1b[?25l\x1b]1337;File=inline=1;width=100%;height=1;"
        "preserveAspectRatio=0;doNotMoveCursor=1:R0lGODlhAQABAIAAAAAAAAAA/ywAAAAAAQABAAACAkwBADs=\x07");
    const auto deadline = GetTickCount64() + 5000;
    while (right.frame().images().empty() && GetTickCount64() < deadline) Sleep(10);
    if (left.frame().images().empty() || right.frame().images().empty()) return false;
    const auto paint = [&](int divider) {
        const auto width = cellWidth * 5;
        if (!graphics.begin(width, 2 * cellHeight, background)) return false;
        graphics.terminal(100, left.frame(), {0, 0, divider, cellHeight * 2}, 0, true, false, true);
        graphics.terminal(101, right.frame(), {divider + 1, 0, width, cellHeight * 2}, 0, false, false, true);
        const auto pixels = GraphicsTestAccess::readFrame(graphics);
        if (pixels.size() != static_cast<size_t>(width) * cellHeight * 2) return false;
        const auto rgb = [&](int x, int y) { return pixels[y * width + x] & 0xffffff; };
        return rgb(divider - 1, 2) == 0xff0000 && rgb(divider, 2) == background &&
               rgb(divider + 1, 2) == 0x0000ff && rgb(divider - 1, cellHeight + 1) == background;
    };
    return paint(cellWidth) && paint(cellWidth * 2);
}

bool testTextAtlas(Graphics& graphics) {
    constexpr UINT width = 450, height = 115;
    constexpr uint32_t background = 0x17191d;
    constexpr uint32_t accent = 0x27413a;
    Frame frame;
    frame.background = background;
    auto& row = frame.rows.emplace_back();
    for (const wchar_t* text : {L"H", L"W", L"中", L"", L"e\u0301", L"\U0001F642", L"", L"H", L"H", L"J"}) {
        const auto column = row.size();
        auto& cell = row.emplace_back();
        cell.text = text;
        cell.foreground = 0xeeeeee;
        cell.background = column == 7 ? accent : background;
        cell.width = column == 2 || column == 5 ? 2 : cell.text.empty() ? 0 : 1;
        if (column == 8) cell.flags = GHOSTTY_STYLE_FLAG_FAINT;
        if (column == 9) cell.flags = GHOSTTY_STYLE_FLAG_BOLD | GHOSTTY_STYLE_FLAG_ITALIC;
    }
    const auto render = [&](bool direct) {
        std::vector<uint32_t> pixels;
        GraphicsTestAccess::directText(graphics, direct);
        if (graphics.begin(width, height, background)) {
            graphics.terminal(0, frame, {0, 0, width, height}, 4, false, false, true);
            pixels = GraphicsTestAccess::readFrame(graphics);
        }
        GraphicsTestAccess::directText(graphics, false);
        return pixels;
    };
    graphics.resetDevice();
    const auto first = render(false);
    const auto cold = GraphicsTestAccess::atlas(graphics);
    const auto second = render(false);
    const auto warm = GraphicsTestAccess::atlas(graphics);
    const auto direct = render(true);
    if (first.empty() || first != second || direct.size() != first.size() || cold.rasters < 4 || !cold.shapedRuns ||
        cold.rasters <= cold.shapedRuns || cold.batches < 2 || warm.hits < 6 || warm.rasters || warm.shapedRuns) {
        std::fprintf(stderr, "Atlas cold %zu glyphs / %zu runs / %zu batches, warm %zu hits / %zu rasters.\n",
                     cold.rasters, cold.shapedRuns, cold.batches, warm.hits, warm.rasters);
        return false;
    }

    const auto cellWidth = graphics.cellWidth(), cellHeight = graphics.cellHeight();
    for (const size_t column : {0u, 1u, 2u, 8u, 9u}) {
        const int span = row[column].width * cellWidth;
        const int x = 4 + static_cast<int>(column) * cellWidth;
        size_t ink = 0;
        for (int y = 4; y < 4 + cellHeight; ++y)
            for (int offset = 0; offset < span; ++offset)
                ink += (first[y * width + x + offset] & 0xffffff) != background;
        if (!ink) return false;
    }
    // Complex clusters use the same DirectWrite layout, including color glyph runs.
    for (int y = 4; y < 4 + cellHeight; ++y) {
        for (int x = 4 + 4 * cellWidth; x < 4 + 7 * cellWidth; ++x) {
            if ((first[y * width + x] & 0xffffff) != (direct[y * width + x] & 0xffffff)) return false;
        }
    }
    unsigned normal = 0, faint = 0;
    for (int y = 4; y < 4 + cellHeight; ++y) {
        for (int x = 0; x < cellWidth; ++x) {
            normal = std::max(normal, first[y * width + 4 + x] & 0xff);
            faint = std::max(faint, first[y * width + 4 + 8 * cellWidth + x] & 0xff);
        }
    }
    return faint > (background & 0xff) && faint < normal &&
           (first[4 * width + 4 + 7 * cellWidth] & 0xffffff) == accent;
}

bool testAtlasEviction(Graphics& graphics, float points) {
    const UINT dpi = graphics.fontDpi();
    if (!graphics.setFont(96, dpi)) return false;
    constexpr uint32_t background = 0x17191d;
    Frame frame;
    frame.background = background;
    frame.rows.resize(32, std::vector<Cell>(40));
    const auto fillText = [&](wchar_t start) {
        for (auto& row : frame.rows) {
            for (size_t column = 0; column < row.size(); ++column) {
                auto& cell = row[column];
                cell.background = background;
                cell.foreground = 0xffffff;
                cell.width = (column % 2 != 0) ? 0 : 2;
                if (cell.width) cell.text.assign(1, start++);
            }
        }
    };
    const auto render = [&] {
        if (!graphics.begin(530, 320, background)) return std::vector<uint32_t>{};
        graphics.terminal(0, frame, {0, 0, 530, 320}, 4, false, false, true);
        return GraphicsTestAccess::readFrame(graphics);
    };
    fillText(0x4e00);
    const auto first = render();
    const auto pages = GraphicsTestAccess::atlasPages(graphics);
    fillText(0x5600);
    const auto recycled = render();
    const auto after = GraphicsTestAccess::atlasPages(graphics);
    graphics.resetDevice();
    const auto fresh = render();
    const bool restored = graphics.setFont(points, dpi);
    return restored && !first.empty() && !fresh.empty() && pages == 8 && after == pages &&
           std::equal(recycled.begin(), recycled.end(), fresh.begin(), fresh.end(),
                      [](uint32_t a, uint32_t b) { return (a & 0xffffff) == (b & 0xffffff); });
}

bool testWideCursor(Graphics& graphics, float points) {
    constexpr int width = 240, height = 100, padding = 4;
    constexpr uint32_t background = 0x111923, ink = 0xddeeff;
    const auto originalDpi = graphics.fontDpi();
    Frame frame;
    frame.background = background;
    frame.cursorColor = ink;
    frame.rows = {{Cell{.text = L"中", .foreground = ink, .background = background, .width = 2},
                   Cell{.background = background, .width = 0}, Cell{.background = background}}};
    frame.cursor.visible = frame.cursor.viewport_has_value = frame.cursor.blinking = true;
    const auto verify = [&](UINT dpi) {
        if (!graphics.setFont(points, dpi)) return false;
        const auto render = [&](bool active, bool blinkOn) {
            if (!graphics.begin(width, height, background)) return std::vector<uint32_t>{};
            graphics.terminal(0, frame, {0, 0, width, height}, padding, active, blinkOn, true);
            auto pixels = GraphicsTestAccess::readFrame(graphics);
            for (auto& pixel : pixels) pixel &= 0xffffff;
            return pixels;
        };
        const int right = padding + 2 * graphics.cellWidth();
        for (const auto style : {GHOSTTY_CURSOR_STYLE_BLOCK, GHOSTTY_CURSOR_STYLE_BAR,
                                 GHOSTTY_CURSOR_STYLE_UNDERLINE, GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW}) {
            frame.cursor.visual_style = style;
            frame.cursor.viewport_x = 0;
            frame.cursor.wide_tail = false;
            const auto head = render(true, true);
            frame.cursor.viewport_x = 1;
            frame.cursor.wide_tail = true;
            if (head.empty() || head != render(true, true)) return false;
        }
        const auto hollow = render(false, false);
        const auto hidden = render(true, false);
        frame.cursor.viewport_has_value = false;
        const auto offscreen = render(false, true);
        frame.cursor.viewport_has_value = true;
        return !hollow.empty() && hollow != hidden && hidden == offscreen &&
               hollow[padding * width + right - 1] == ink && hollow[padding * width + right] == background;
    };
    const bool passed = verify(96) && verify(120) && verify(144);
    return graphics.setFont(points, originalDpi) && passed;
}

bool testRetainedRendering(Graphics& graphics) {
    Frame frame;
    frame.background = 0x111923;
    frame.cursorColor = 0xddeeff;
    frame.rows.resize(4, std::vector<Cell>(10));
    frame.rowStates.resize(frame.rows.size(), {1, false});
    for (auto& row : frame.rows) {
        for (auto& cell : row) {
            cell.text = L"X";
            cell.foreground = 0xe0c38c;
            cell.background = frame.background;
        }
    }
    frame.rows[1][2].text = L"中";
    frame.rows[1][2].width = 2;
    frame.rows[1][3].text.clear();
    frame.rows[1][3].width = 0;
    frame.rows[2][4].foreground = 0x80c8e9;
    frame.rows[2][4].flags = GHOSTTY_STYLE_FLAG_BLINK;
    frame.rowStates[2].blinking = true;
    frame.cursor.visible = frame.cursor.viewport_has_value = true;
    frame.cursor.visual_style = GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW;
    frame.cursor.blinking = true;
    frame.cursor.viewport_x = 2;
    frame.cursor.viewport_y = 1;

    const auto compare = [&](RECT area, size_t rows, bool cursorOn, bool textOn) {
        constexpr UINT width = 320, height = 190;
        constexpr uint32_t outside = 0x314257;
        if (!graphics.begin(width, height, outside)) return false;
        graphics.terminal(1, frame, area, 4, true, cursorOn, textOn);
        const auto redrawn = GraphicsTestAccess::paintedRows(graphics);
        const auto cached = GraphicsTestAccess::readFrame(graphics);
        if (cached.empty() || redrawn != rows || !graphics.begin(width, height, outside)) return false;
        auto full = frame;
        full.rowStates.clear();
        graphics.terminal(2, full, area, 4, true, cursorOn, textOn);
        const auto direct = GraphicsTestAccess::readFrame(graphics);
        // The alpha channel of the swap-chain target is ignored by the window compositor.
        return std::equal(cached.begin(), cached.end(), direct.begin(), direct.end(),
                          [](uint32_t a, uint32_t b) { return (a & 0xffffff) == (b & 0xffffff); });
    };

    const RECT area{7, 10, 264, 164};
    if (!compare(area, 4, true, true) || !compare(area, 0, false, true)) return false;
    frame.rows[1][2].text = L"字";
    frame.rows[1][2].background = 0x575172;
    frame.rowStates[1].revision = 2;
    if (!compare(area, 1, true, true) || !compare(area, 1, true, false)) return false;
    const RECT moved{20, 17, 277, 171};
    if (!compare(moved, 0, true, false)) return false;
    for (auto& row : frame.rowStates) row.revision = 3;
    if (!compare(moved, 4, true, false) || GraphicsTestAccess::retained(graphics, 1)) return false;
    frame.rowStates[0].revision = 4;
    if (!compare(moved, 4, true, false) || !GraphicsTestAccess::retained(graphics, 1) ||
        !compare(moved, 0, true, false)) return false;
    frame.background = 0x302018;
    if (!compare(moved, 4, true, false) || !compare({20, 17, 296, 171}, 4, true, false)) return false;
    if (!graphics.begin(320, 190, 0) || !graphics.end() || GraphicsTestAccess::surfaces(graphics)) return false;
    if (!compare(area, 4, true, true)) return false;
    graphics.resetDevice();
    return compare(area, 4, true, true);
}

bool testScrollRendering(Graphics& graphics) {
    constexpr unsigned rows = 12, columns = 18;
    constexpr int padding = 4;
    constexpr LONG left = 7, top = 9;
    // The scroll cache requires every row to fit in the pane at the active DPI.
    const RECT area{left, top, left + static_cast<LONG>(columns) * graphics.cellWidth() + 2 * padding,
                    top + static_cast<LONG>(rows) * graphics.cellHeight() + 2 * padding};
    const UINT width = area.right + 23, height = area.bottom + 15;
    constexpr uint32_t outside = 0x314257;
    constexpr UINT_PTR session = 900;
    Frame frame;
    frame.background = 0x111923;
    frame.cursorColor = 0xddeeff;
    const auto row = [&](unsigned index) {
        std::vector<Cell> cells(columns);
        for (auto& cell : cells) {
            cell.text = std::to_wstring(index);
            cell.foreground = 0xe0c38c;
            cell.background = 0x111923 + index * 0x010301;
        }
        cells[3].underline = GHOSTTY_SGR_UNDERLINE_CURLY;
        cells[3].underlineColor = 0x80c8e9;
        return cells;
    };
    for (unsigned i = 1; i <= rows; ++i) {
        frame.rows.push_back(row(i));
        frame.rowStates.push_back({i});
    }
    frame.cursor.visible = frame.cursor.viewport_has_value = true;
    frame.cursor.viewport_y = 6;
    const auto samePixel = [](uint32_t a, uint32_t b) {
        // Translating an antialiased stroke through an offscreen bitmap can round coverage by one level.
        for (unsigned shift : {0u, 8u, 16u}) {
            if (std::abs(int((a >> shift) & 0xff) - int((b >> shift) & 0xff)) > 1) return false;
        }
        return true;
    };
    const auto compare = [&](size_t expected) {
        if (!graphics.begin(width, height, outside)) return false;
        graphics.terminal(session, frame, area, padding, true, true, true);
        const auto rendered = GraphicsTestAccess::readFrame(graphics);
        const auto painted = GraphicsTestAccess::paintedRows(graphics);
        if (rendered.empty() || painted != expected || !graphics.begin(width, height, outside)) {
            std::fprintf(stderr, "Scroll cache rendered %zu rows, expected %zu.\n", painted, expected);
            return false;
        }
        auto direct = frame;
        direct.rowStates.clear();
        graphics.terminal(session + 1, direct, area, padding, true, true, true);
        const auto reference = GraphicsTestAccess::readFrame(graphics);
        if (rendered.size() != reference.size()) return false;
        const auto difference = std::mismatch(rendered.begin(), rendered.end(), reference.begin(), samePixel);
        if (difference.first == rendered.end()) return true;
        const auto index = static_cast<size_t>(difference.first - rendered.begin());
        std::fprintf(stderr, "Scroll cache pixel (%zu,%zu) is %08x, expected %08x after painting %zu rows.\n",
                     index % width, index / width, *difference.first, *difference.second, expected);
        return false;
    };
    if (!graphics.begin(width, height, outside) || !graphics.end()) return false;
    if (!compare(rows)) return false;
    for (unsigned i = rows + 1; i <= rows + 3; ++i) {
        frame.rows.erase(frame.rows.begin());
        frame.rowStates.erase(frame.rowStates.begin());
        frame.rows.push_back(row(i));
        frame.rowStates.push_back({i});
    }
    frame.cursor.viewport_y -= 3;
    if (!compare(3) || !compare(0)) return false;
    frame.rows.pop_back();
    frame.rowStates.pop_back();
    frame.rows.insert(frame.rows.begin(), row(3));
    frame.rowStates.insert(frame.rowStates.begin(), {3});
    ++frame.cursor.viewport_y;
    if (!compare(1)) return false;
    for (unsigned i = 1; i < frame.rows.size(); ++i) {
        frame.rows[i] = row(30 + i);
        frame.rowStates[i].revision = 30 + i;
    }
    if (!compare(rows) || GraphicsTestAccess::retained(graphics, session)) return false;
    for (unsigned i = 60; i <= 61; ++i) {
        frame.rows.erase(frame.rows.begin());
        frame.rowStates.erase(frame.rowStates.begin());
        frame.rows.push_back(row(i));
        frame.rowStates.push_back({i});
        --frame.cursor.viewport_y;
        if (!compare(i == 60 ? rows : 1)) return false;
    }
    return compare(0);
}

bool testScrollTracking(HWND control, UINT firstRow) {
    RECT client{};
    if (!GetClientRect(control, &client) || (GetWindowLongPtrW(control, GWL_STYLE) & WS_VSCROLL)) {
        std::fputs("Still scrollbars must not expose a native track during scrolling.\n", stderr);
        return false;
    }
    const int width = GetSystemMetricsForDpi(SM_CXVSCROLL, GetDpiForWindow(control));
    const auto point = [&](int y) { return MAKELPARAM(client.right + width / 2, y); };
    const auto top = [&] { return SendMessageW(control, firstRow, 0, 0); };
    UINT lines = 3;
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    // A dropdown may open scrolled to its selection. Start the wheel and drag
    // checks at a known row, with the pointer coordinates inside the control.
    if (firstRow == LB_GETTOPINDEX) SendMessageW(control, LB_SETTOPINDEX, 0, 0);
    POINT cursor{client.right / 2, client.bottom / 2};
    ClientToScreen(control, &cursor);
    const auto wheel = [&](int delta) {
        SendMessageW(control, WM_MOUSEWHEEL, MAKEWPARAM(0, delta), MAKELPARAM(cursor.x, cursor.y));
        return top();
    };
    const auto initial = top();
    const auto partial = wheel(-WHEEL_DELTA / 2);
    const auto scrolled = wheel(-WHEEL_DELTA / 2);
    const auto restored = wheel(WHEEL_DELTA);
    if (initial != 0 || partial != 0 || (lines ? scrolled <= 0 : scrolled != 0) || restored != 0) {
        std::fprintf(stderr, "Wheel tracking: rows %lld -> %lld -> %lld -> %lld, lines=%u, client=%ldx%ld, dpi=%u.\n",
                     initial, partial, scrolled, restored, lines, client.right, client.bottom, GetDpiForWindow(control));
        return false;
    }
    const auto capture = GetCapture();
    SendMessageW(control, WM_LBUTTONDOWN, MK_LBUTTON, point(width + 2));
    SendMessageW(control, WM_MOUSEMOVE, MK_LBUTTON, point(client.bottom));
    const auto dragged = top();
    SendMessageW(control, WM_LBUTTONUP, 0, point(client.bottom));
    SendMessageW(control, WM_LBUTTONDOWN, MK_LBUTTON, point(width / 2));
    SendMessageW(control, WM_LBUTTONUP, 0, point(width / 2));
    if (dragged < 2 || top() != dragged - 1 || GetCapture() != capture) {
        std::fprintf(stderr, "Scrollbar drag and up arrow reached rows %lld and %lld, capture restored=%d.\n",
                     dragged, top(), GetCapture() == capture);
        return false;
    }
    return true;
}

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

bool testTerminalFonts(HWND hwnd) {
    Config config;
    config.font = L"Courier New";
    Graphics fixed, baseline;
    if (!fixed.initialize(hwnd, config) || GraphicsTestAccess::font(fixed) != config.font) return false;
    config.font = DefaultTerminalFont;
    if (!baseline.initialize(hwnd, config) || GraphicsTestAccess::font(baseline) != config.font) return false;
    for (const auto* candidate : {L"Segoe UI", L"Still Test Missing Font"}) {
        config.font = candidate;
        Graphics fallback;
        if (!fallback.initialize(hwnd, config) || GraphicsTestAccess::font(fallback) != DefaultTerminalFont ||
            !fallback.setFont(config.points, 144) || !baseline.setFont(config.points, 144) ||
            fallback.cellWidth() != baseline.cellWidth() || fallback.cellHeight() != baseline.cellHeight() ||
            diagnosticSummary().find(candidate) == std::wstring::npos) return false;
    }
    return true;
}

bool testLinkHoverRendering(HWND hwnd) {
    Graphics graphics;
    const Config config;
    if (!graphics.initialize(hwnd, config) || !graphics.setFont(config.points, 96)) return false;
    Frame frame;
    frame.background = config.background;
    const Cell glyph{L"\u2588", config.foreground, frame.background};
    frame.rows = {{glyph, glyph, glyph}, {glyph, glyph, glyph}};
    frame.rows[0][1].selected = true;
    frame.rowStates = {{1}, {2}};
    const int cellWidth = graphics.cellWidth(), cellHeight = graphics.cellHeight();
    const int width = 3 * cellWidth, height = 2 * cellHeight;
    const auto render = [&](std::optional<uint32_t> systemLinkColor = std::nullopt) {
        if (!graphics.begin(width, height, frame.background)) return std::vector<uint32_t>{};
        graphics.terminal(0, frame, {0, 0, width, height}, 0, true, true, true, systemLinkColor);
        return GraphicsTestAccess::readFrame(graphics);
    };
    const auto plain = render();
    if (plain.size() != static_cast<size_t>(width) * height) return false;
    frame.hoveredLink = LinkRange{1, 3};
    const auto hovered = render();
    const auto contrast = render(0xffff00);
    if (hovered.size() != plain.size() || contrast.size() != plain.size()) return false;
    bool blue = false, systemColor = false;
    for (size_t i = 0; i < plain.size(); ++i) {
        const auto cell = i / (width * cellHeight) * 3 + i % width / cellWidth;
        if (cell == 2 || cell == 3) {
            blue |= (hovered[i] & 0xffffff) == 0x69aaff;
            systemColor |= (contrast[i] & 0xffffff) == 0xffff00;
        } else if (plain[i] != hovered[i] || plain[i] != contrast[i]) return false;
    }
    frame.hoveredLink.reset();
    return blue && systemColor && render() == plain;
}

bool testImageUploadRecovery(HWND hwnd) {
    Graphics graphics;
    if (!graphics.initialize(hwnd, Config{})) return false;
    auto image = std::make_shared<still::RasterImage>();
    image->width = image->height = 1;
    image->bgra = {0, 0, 255, 255};
    const auto draw = [&](bool fail, unsigned delay) {
        GraphicsTestAccess::failUpload(graphics, fail);
        if (!graphics.begin(32, 32, 0)) return false;
        const bool drawn = graphics.raster(image, D2D1::RectF(0, 0, 32, 32), D2D1::RectF(0, 0, 1, 1),
                                           D2D1_INTERPOLATION_MODE_LINEAR);
        return graphics.end() && drawn != fail && graphics.imageRetryDelay() == delay;
    };
    return draw(true, 100) && draw(true, 200) && draw(true, 400) && draw(true, 0) && draw(false, 0);
}

bool testProgrammingLigatures(HWND hwnd) {
    Graphics graphics;
    Config config;
    if (!graphics.initialize(hwnd, config) || GraphicsTestAccess::font(graphics) != DefaultTerminalFont) return false;

    constexpr int columns = 8, rows = 3;
    Frame frame;
    frame.background = 0x15171b;
    frame.rows.resize(rows);
    for (auto& row : frame.rows) {
        for (wchar_t ch : std::wstring_view(L"a->b x  "))
            row.push_back({std::wstring(1, ch), 0xe2e4e9, frame.background});
    }
    const auto render = [&] {
        const int width = columns * graphics.cellWidth(), height = rows * graphics.cellHeight();
        if (!graphics.begin(width, height, frame.background)) return std::vector<uint32_t>{};
        graphics.terminal(0, frame, {0, 0, width, height}, 0, true, false, true);
        return GraphicsTestAccess::readFrame(graphics);
    };

    for (UINT dpi : {96u, 144u}) {
        const auto fail = [dpi](const char* stage) {
            std::fprintf(stderr, "Ligature check at %u DPI failed during %s.\n", dpi, stage);
            return false;
        };
        config.fontLigatures = false;
        frame.rows[2][2].selected = false;
        frame.rowStates = {{1}, {2}, {3}};
        frame.cursor = {};
        graphics.resetDevice();
        if (!graphics.initialize(hwnd, config) || !graphics.setFont(config.points, dpi)) return fail("plain font setup");
        const auto plain = render();
        frame.rowStates.clear();
        GraphicsTestAccess::directText(graphics, true);
        const auto plainDirect = render();
        GraphicsTestAccess::directText(graphics, false);
        frame.rowStates = {{1}, {2}, {3}};
        const int cellWidth = graphics.cellWidth(), cellHeight = graphics.cellHeight();
        const int width = columns * cellWidth;
        if (plain.size() != static_cast<size_t>(width) * rows * cellHeight || plainDirect.size() != plain.size())
            return fail("plain rendering");
        const auto matches = [&](const auto& baseline, const auto& pixels, int row, int first, int end) {
            for (int y = row * cellHeight; y < (row + 1) * cellHeight; ++y) {
                const size_t start = y * width + first * cellWidth;
                const size_t stop = y * width + end * cellWidth;
                if (!std::equal(baseline.begin() + start, baseline.begin() + stop, pixels.begin() + start)) return false;
            }
            return true;
        };

        config = Config{};
        graphics.resetDevice();
        if (!graphics.initialize(hwnd, config) || !graphics.setFont(config.points, dpi) ||
            graphics.cellWidth() != cellWidth || graphics.cellHeight() != cellHeight) return fail("fixed grid setup");
        frame.rows[2][2].selected = true;
        const auto shaped = render();
        if (shaped.size() != plain.size() || !GraphicsTestAccess::retained(graphics, 0)) return fail("initial draw");
        if (matches(plain, shaped, 0, 1, 3)) return fail("arrow substitution");
        if (!matches(plain, shaped, 0, 3, columns)) return fail("following columns");
        if (!matches(plain, shaped, 2, 0, columns)) return fail("selection boundary");

        frame.cursor.visible = frame.cursor.viewport_has_value = frame.cursor.blinking = true;
        frame.cursor.viewport_x = 1;
        const auto first = render();
        if (first.size() != plain.size() || !matches(plain, first, 0, 0, columns) || matches(plain, first, 1, 1, 3) ||
            GraphicsTestAccess::paintedRows(graphics) != 1) return fail("first cursor row");
        frame.cursor.viewport_x = 2;
        frame.cursor.viewport_y = 1;
        const auto second = render();
        if (second.size() != plain.size() || matches(plain, second, 0, 1, 3) || !matches(plain, second, 1, 0, columns) ||
            GraphicsTestAccess::paintedRows(graphics) != 2) return fail("cursor row change");

        frame.rowStates.clear();
        GraphicsTestAccess::directText(graphics, true);
        const auto direct = render();
        GraphicsTestAccess::directText(graphics, false);
        if (direct.size() != plain.size() || matches(plainDirect, direct, 0, 1, 3) ||
            !matches(plainDirect, direct, 1, 1, 3)) return fail("direct text rendering");
    }
    return true;
}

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

bool testConfigurationReload(HWND window, Terminal& terminal, Terminal& peer, Config original) {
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
    startConfigMonitor(original);
    const bool accepted = testSupersededReload();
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
        await([] {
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
        await([] { return activeConfig()->points == 18; }) &&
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
        return write(path, before->bytes) && await([] { return activeConfig()->points == 18; }) && ok;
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
        await([] { return activeConfig()->padding == 9 && activeConfig()->profiles.size() == 1 &&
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
        await([] { return activeConfig()->fonts->find(L"dev") && activeConfig()->keymaps->find(L"custom"); });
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
    stopConfigMonitor();
    Window::showConfigStatus(L"");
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
    return accepted && !requestConfigReload() && initial && oscPreserved && palette && invalid && effectiveSettings && replaced && conflict && saved && preserved &&
           profileConflict && invalidShortcut && duplicateShortcut && validShortcut && rejectedFont && startup &&
           deleted && recreated && resources && discovered && concurrentSave && restored && terminal.id() == session;
}

bool testUpdateReleaseSelection() {
    if (!testUpdateRequestRecovery() || !testPartialUpdateFeed()) {
        std::fputs("Update checks must recover lost completions and preserve releases from incomplete feeds.\n", stderr);
        return false;
    }
    constexpr auto previews = LR"([
        {"tag_name":"v0.5.0-beta.10","draft":false,"prerelease":true},
        {"tag_name":"v0.5.0-beta.9","draft":false,"prerelease":true},
        {"tag_name":"v0.6.0-alpha.1","draft":false,"prerelease":true},
        {"tag_name":"v0.6.0-rc.1","draft":true,"prerelease":true},
        {"tag_name":"v0.6.0","draft":false,"prerelease":true},
        {"tag_name":"v0.5.0-rc.01","draft":false,"prerelease":true},
        {"tag_name":"v0.6.0/path","draft":false,"prerelease":false},
        {"tag_name":"v0.4.10","draft":false,"prerelease":false}
    ])";
    constexpr auto finalAndRc = LR"([
        {"tag_name":"v0.5.0","draft":false,"prerelease":false},
        {"tag_name":"v0.5.0-rc.9","draft":false,"prerelease":true}
    ])";
    if (selectLatestRelease(previews, L"0.5.0-beta.1") != L"0.5.0-beta.10" ||
        selectLatestRelease(previews, L"0.5.0-alpha.1") != L"0.6.0-alpha.1" ||
        selectLatestRelease(finalAndRc, L"0.5.0-rc.1") != L"0.5.0" ||
        selectLatestRelease(previews, L"0.4.8") != L"0.4.10" ||
        selectLatestRelease(previews, L"0.4.8-beta.1", UpdateChannel::Stable) != L"0.4.10" ||
        selectLatestRelease(previews, L"0.4.8", UpdateChannel::Prerelease) != L"0.6.0-alpha.1" ||
        selectLatestRelease(finalAndRc, L"0.4.8", UpdateChannel::Prerelease) != L"0.5.0" ||
        selectLatestRelease(L"[]", L"0.4.8-beta.1") != L"" ||
        selectLatestRelease(L"[", L"0.4.8-beta.1") ||
        selectLatestRelease(LR"([{"tag_name":"v0.5.0-beta.1","draft":false,"prerelease":true}])", L"0.4.8") != L"") {
        std::fputs("Update checks must sort numeric versions, honor release channels, and reject invalid feeds.\n", stderr);
        return false;
    }
    std::wstring error;
    ConfigDocument document;
    const auto on = parseConfig(document, error);
    document = decodeConfigDocument("version=2\n[terminal]\ncheck-for-updates=false\nupdate-channel='PRERELEASE'\n", error).value();
    const auto off = parseConfig(document, error);
    document = decodeConfigDocument("version=2\n[terminal]\nupdate-channel='unknown'\n", error).value();
    if (!on || !on->automaticUpdateChecks || on->updateChannel != UpdateChannel::Automatic ||
        !off || off->automaticUpdateChecks || off->updateChannel != UpdateChannel::Prerelease ||
        parseConfig(document, error) || error.find(L"update-channel") == std::wstring::npos) {
        std::fputs("Update settings should honor opt-out and channel preferences, and reject unknown channels.\n", stderr);
        return false;
    }
    return true;
}

int runWindowTests(bool simulateTimeout, bool graphicsOnly, bool configReload) {
    SessionManager sessionManager;
    if (configReload) settingsStage("Initialize the primary window");
    APTTYPE apartment{};
    APTTYPEQUALIFIER qualifier{};
    if (FAILED(CoGetApartmentType(&apartment, &qualifier)) || (apartment != APTTYPE_MAINSTA && apartment != APTTYPE_STA)) {
        std::fputs("The window thread must initialize an STA before creating windows.\n", stderr);
        return 1;
    }
    if (!simulateTimeout && !graphicsOnly && !configReload && !testUpdateReleaseSelection()) return 1;
    LaunchOptions options;
    if (simulateTimeout || graphicsOnly || configReload) options.shell = Shell::Cmd;
    Config config;
    config.directory = environment(L"SystemRoot");
    config.confirmCloseSurface = ConfirmCloseSurface::Never;
    const auto hwnd = createWindow(sessionManager, options, config);
    if (!hwnd) {
        std::fputs("Could not create the test window.\n", stderr);
        return 1;
    }
    auto& window = *reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (simulateTimeout) {
        const auto other = createWindow(sessionManager, options, config);
        if (!other) return 2;
        auto& last = *reinterpret_cast<Window*>(GetWindowLongPtrW(other, GWLP_USERDATA));
        const auto start = GetTickCount64() + 3000;
        while (!window.terminal()->status().empty() || !last.terminal()->status().empty()) {
            if (window.terminal()->finished() || last.terminal()->finished() || GetTickCount64() >= start) return 2;
            Sleep(10);
        }
        TerminalTestAccess::delayShutdown(*window.terminal(), 25000);
        TerminalTestAccess::delayShutdown(*last.terminal(), 500);
        SendMessageW(hwnd, WM_CLOSE, 0, 0);
        // Exercise the normal maintenance path after simulating a failed window timer.
        KillTimer(hwnd, ReapTimer);
        window.reapFallback_ = true;
        const auto isolationDeadline = GetTickCount64() + SessionShutdownGraceMs + 250;
        while (IsWindow(hwnd) && IsWindow(other) && GetTickCount64() < isolationDeadline) {
            Window::maintainWindows();
            Sleep(40);
        }
        if (!IsWindow(hwnd) || !IsWindow(other) || last.lifecycle_.retiring() || window.reaper_.pending().empty() ||
            !window.reaper_.pending().front()->shutdownOverdue() ||
            diagnosticSummary().find(L"Closing ConPTY") == std::wstring::npos ||
            last.terminal()->paste(L"echo STILL-SHUTDOWN-ISOLATED", false) != PasteResult::Queued) {
            std::fputs("A stalled session should stay isolated while another window accepts input.\n", stderr);
            return 3;
        }
        last.newTab();
        if (last.workspace_.tabs().size() != 2) {
            std::fputs("Another window should still be able to open a session after a shutdown timeout.\n", stderr);
            return 3;
        }
        SendMessageW(other, WM_CLOSE, 0, 0);
        const auto completeBy = GetTickCount64() + 4000;
        while (IsWindow(other) && GetTickCount64() < completeBy) {
            Window::maintainWindows();
            Sleep(40);
        }
        if (IsWindow(other)) return 4;
        constexpr char result[] = "Final window finished cleaning up\n";
        DWORD written{};
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), result, sizeof(result) - 1, &written, nullptr);
        // The deadline must still fire when the UI thread stops dispatching messages.
        Sleep(SessionShutdownGraceMs + 2000);
        return 5;
    }
    const auto require = [](bool success, const char* message) {
        if (!success) std::fprintf(stderr, "%s\n", message);
        return success;
    };
    const auto canceled = [&] {
        return window.input_.gesture().tabDrag == SIZE_MAX && !window.input_.gesture().draggingTab && !window.input_.gesture().dividerDrag &&
               !window.input_.gesture().scrollbarPane &&
               !window.input_.gesture().pointerPane && !window.input_.gesture().selectionDrag && !window.input_.gesture().selectionStarted && window.input_.gesture().pointerButtons.none() &&
               GetCapture() != hwnd;
    };
    const auto mouse = [&](UINT message, RECT area) {
        SendMessageW(hwnd, message, message == WM_LBUTTONUP ? 0 : MK_LBUTTON,
                     MAKELPARAM((area.left + area.right) / 2, (area.top + area.bottom) / 2));
    };
    const auto tests = [&] {
        if (!require(window.graphicsReady_, "Initial DirectWrite resources")) return false;
        if (configReload) {
            settingsStage("Create the peer window");
            const auto peerWindow = createWindow(sessionManager, options, config);
            if (!require(peerWindow != nullptr, "Open a second window for config reload")) return false;
            auto& peer = *reinterpret_cast<Window*>(GetWindowLongPtrW(peerWindow, GWLP_USERDATA));
            if (!require(GraphicsTestAccess::sharing(window.graphics_, peer.graphics_),
                         "Share devices but isolate presenters, recovery and WARP")) return false;
            if (!require(GraphicsTestAccess::layers(peer.graphics_),
                         "Resize, detach and recover optional composition surfaces")) return false;
            peer.zoomFont(2);
            const bool reloaded = testConfigurationReload(hwnd, *window.terminal(), *peer.terminal(), window.config_);
            if (!require(peer.points_ == window.points_ + 2 && peer.zoomOffset_ == 2,
                         "Reload must preserve the peer's independent zoom offset")) return false;
            peer.zoomFont(0);
            const auto tabs = peer.workspace_.tabs().size();
            const auto peerId = peer.id();
            if (!require(WindowManager::resolve(peerId) == &peer &&
                         !WindowManager::resolve({peerWindow, peerId.generation + 1}),
                         "Window lookup rejects another generation of the same handle")) return false;
            peer.popup_ = std::make_unique<PopupMenu>(96, config, ShellChosen);
            peer.prepareMenu(*peer.popup_);
            peer.popup_->append(L"Launch", 0);
            --peer.popup_->generation;
            SendMessageW(peerWindow, ShellChosen, 0, peer.popup_->ticket);
            if (!require(peer.workspace_.tabs().size() == tabs,
                         "A shell selection queued before configuration reload must not launch a tab")) return false;
            settingsStage("Close the peer and dispatch late timer and paint messages");
            TerminalTestAccess::delayShutdown(*peer.terminal(), 150);
            const auto previousClosing = closingWindows;
            SendMessageW(peerWindow, WM_CLOSE, 0, 0);
            if (!require(IsWindow(peerWindow) && peer.workspace_.tabs().empty(),
                         "The closing peer should retain its HWND while sessions retire")) return false;
            SendMessageW(peerWindow, WM_CLOSE, 0, 0);
            SendMessageW(peerWindow, ShellChosen, 0, configGeneration);
            if (!require(closingWindows == previousClosing + 1 && peer.workspace_.tabs().empty(),
                         "Repeated close and late shell selection must not restart or double-count retirement")) return false;
            const auto redraws = peer.uiCounters_.redraws;
            SendMessageW(peerWindow, WM_TIMER, FrameDeadlineTimer, 0);
            if (!require(peer.uiCounters_.redraws == redraws,
                         "A late frame deadline should not redraw a closing window")) return false;
            peer.headerDirty_ = true;
            InvalidateRect(peerWindow, nullptr, FALSE);
            SendMessageW(peerWindow, WM_PAINT, 0, 0);
            if (!require(!GetUpdateRect(peerWindow, nullptr, FALSE) && peer.headerDirty_,
                         "A late paint should validate the closing window without drawing retired tabs")) return false;
            const auto deadline = GetTickCount64() + 3000;
            while (IsWindow(peerWindow) && GetTickCount64() < deadline) {
                Window::maintainWindows();
                Sleep(10);
            }
            if (!require(reloaded && !IsWindow(peerWindow) && !WindowManager::resolve(peerId) &&
                         closingWindows == previousClosing,
                         "Config reload preserves the current session, OSC colors, and previous valid settings")) return false;
            settingsStage("Reopen settings and verify the modeless dialog");
            const auto settingsDialog = openSettings(hwnd, window.config_);
            const bool singleDialog = settingsDialog && openSettings(hwnd, window.config_) == settingsDialog &&
                GetDlgItem(settingsDialog, IDOK) && GetDlgItem(settingsDialog, IDCANCEL) &&
                testDialogCaption(settingsDialog, GetDlgItem(settingsDialog, 200));
            if (settingsDialog) DestroyWindow(settingsDialog);
            return require(singleDialog, "Settings opens a single modeless dialog with save and cancel controls");
        }
        if (graphicsOnly) {
            if (!require(testWindowsShell(), "Jump task arguments and literal notification content")) return false;
            if (GetEnvironmentVariableW(L"STILL_BENCHMARK_RENDER_THREAD", nullptr, 0) &&
                !require(benchmarkRenderScheduling(config), "Compare rendering schedules")) return false;
            return require(testKittyCompositing(window.graphics_), "Kitty bitmap layers and clipping") &&
                   require(testInlineCompositing(hwnd, window.graphics_, 0x202020, 0xeeeeee),
                           "Inline images preserve their pixels and split boundaries with the dark palette") &&
                   require(testInlineCompositing(hwnd, window.graphics_, 0x000000, 0xffff00),
                           "Inline images preserve their pixels and split boundaries with high-contrast colors");
        }
        const auto testCommandRouting = [&] {
            using Action = ShortcutAction;
            const auto sender = createWindow(sessionManager, {.shell = Shell::Cmd}, config);
            auto* source = WindowManager::lookup(sender);
            if (!source) return false;
            const auto original = source->id();
            const auto picker = [&] {
                auto menu = std::make_unique<PopupMenu>(96, config, PickerChosen, static_cast<LPARAM>(Action::Palette));
                source->prepareMenu(*menu);
                source->populateCommands(*menu);
                menu->filterHistory();
                source->popup_ = std::move(menu);
                return source->popup_->ticket;
            };
            const auto choose = [&](LPARAM ticket, Action action) {
                SendMessageW(sender, PickerChosen, static_cast<WPARAM>(action), ticket);
            };
            const auto stale = picker();
            const auto current = picker();
            choose(stale, Action::SplitRight);
            if (!source->popup_ || source->popup_->ticket != current || source->execute(Action::MaximizePane))
                return false;
            auto& menu = *source->popup_;
            for (const auto& item : menu.options) {
                const auto action = static_cast<Action>(item.command);
                const auto state = source->commandState(action, {});
                if (state.enabled() != item.enabled || state.checked != item.checked ||
                    (!item.enabled && (item.shortcut.empty() || item.shortcut != state.reason))) return false;
            }
            menu.query = L"pane.splitRight";
            menu.filterHistory();
            if (menu.items.size() != 2 || menu.items[1].label != L"Split Right") return false;
            choose(current, Action::SplitRight);
            if (source->recentCommands_ != std::vector{Action::SplitRight}) return false;
            const auto otherPane = source->workspace_.visibleRoot()->first.get();
            if (!otherPane) return false;
            const auto beforeFocus = picker();
            source->focusPane(otherPane);
            choose(beforeFocus, Action::MaximizePane);
            if (source->workspace_.tabs()[0].maximized || !source->execute(Action::MaximizePane) ||
                !source->commandState(Action::MaximizePane, {}).checked || source->execute(Action::ResizeRight))
                return false;
            source->leaderKey('Z', 0);
            if (source->workspace_.tabs()[0].maximized) return false;
            const auto receiver = createWindow(sessionManager, {}, config, false, WindowStart::ReceiveTab);
            if (!receiver) return false;
            ShowWindow(receiver, SW_SHOWNOACTIVATE);
            const auto pending = picker();
            if (source->popup_->destination.handle != receiver) return false;
            DestroyWindow(receiver);
            const bool visible = IsWindowVisible(hwnd) != FALSE;
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            choose(pending, Action::MoveTabNextWindow);
            if (WindowManager::resolve(original) != source || source->recentCommands_.size() != 1) return false;
            auto* session = source->terminal();
            source->bindings_.push_back({Action::MoveTabNewWindow, VK_F11});
            if (!source->pretranslate(MSG{sender, WM_KEYDOWN, VK_F11, 1}) || WindowManager::resolve(original))
                return false;
            Window* moved = nullptr;
            for (auto* candidate : WindowManager::snapshot())
                if (candidate->terminal() == session) moved = candidate;
            if (!moved || moved->nextDestination() != &window) return false;
            const auto second = moved->id();
            if (!moved->execute(Action::MoveTabNextWindow) || WindowManager::resolve(second) ||
                window.terminal() != session) return false;
            window.closeTab(window.workspace_.active());
            if (!visible) ShowWindow(hwnd, SW_HIDE);
            return true;
        };
        if (!require(testCommandRouting(), "Commands must validate popup, pane and receiver identity across both moves"))
            return false;
        const auto testTabTransfer = [&] {
            const auto source = createWindow(sessionManager, {.shell = Shell::Cmd}, config);
            const auto target = createWindow(sessionManager, {}, config, false, WindowStart::ReceiveTab);
            auto* from = WindowManager::lookup(source);
            auto* to = WindowManager::lookup(target);
            if (!from || !to || !to->graphicsReady_ || to->terminal()) return false;
            from->split(false);
            auto* root = from->workspace_.visibleRoot();
            auto* focused = from->terminal();
            const auto session = focused->id();
            const auto original = window.terminal();
            if (!root->first || !root->second || from->transferTab(*from)) return false;
            to->graphicsReady_ = false;
            if (from->transferTab(*to) || from->terminal() != focused || to->terminal()) return false;
            to->graphicsReady_ = true;
            if (!from->transferTab(*to)) return false;
            if (IsWindow(source) || to->terminal() != focused || to->workspace_.visibleRoot() != root ||
                sessionManager.find(session) != focused || focused->finished()) return false;
            MSG update{};
            bool routed = false;
            while (PeekMessageW(&update, target, SessionUpdate, SessionUpdate, PM_REMOVE)) {
                routed |= update.wParam == session;
                DispatchMessageW(&update);
            }
            if (!routed || !to->transferTab(window) || IsWindow(target) || window.terminal() != focused ||
                window.workspace_.visibleRoot() != root || focused->finished()) return false;
            window.closeTab(window.workspace_.active());
            return window.terminal() == original && !sessionManager.find(session);
        };
        if (!require(testTabTransfer(), "A live split tab retains its sessions and targets updates to each receiving window"))
            return false;
        const auto closeConfirmation = [&] {
            const auto owner = createWindow(sessionManager, {.shell = Shell::Cmd}, config);
            if (!owner) return false;
            auto& state = *reinterpret_cast<Window*>(GetWindowLongPtrW(owner, GWLP_USERDATA));
            ShowWindow(owner, SW_SHOWNORMAL);
            MONITORINFO monitor{sizeof(monitor)};
            if (GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor)) {
                const auto& work = monitor.rcWork;
                SetWindowPos(owner, nullptr, work.left, work.top, (work.right - work.left) * 2 / 3,
                             (work.bottom - work.top) * 2 / 3, SWP_NOACTIVATE | SWP_NOZORDER);
            }
            state.config_.confirmCloseSurface = ConfirmCloseSurface::Always;
            state.split(false);
            const auto pane = state.terminal()->id();
            auto& workspace = state.workspace_;
            auto* root = workspace.visibleRoot();
            if (!require(workspace.neighbor(-1, 0) == root->first.get() && !workspace.neighbor(1, 0),
                         "Directional navigation finds the adjacent pane and stops at edges")) return false;
            workspace.resizeDivider(false, 24);
            const auto ratio = root->ratio;
            workspace.maximize();
            state.layout();
            if (!require(workspace.visibleRoot() == state.focus() && ratio > 0.5, "Maximize shows the resized active pane")) return false;
            workspace.maximize();
            state.layout();
            if (!require(workspace.visibleRoot() == root && root->ratio == ratio, "Restore retains divider position")) return false;
            workspace.equalize();
            state.layout();
            const bool split = state.workspace_.tabs().front().root->first &&
                testCloseReview(owner, L"Close this split?", false, [&] { state.closePane(); }) &&
                state.terminal()->id() == pane &&
                testCloseReview(owner, L"Close this split?", true, [&] { state.closePane(); }) &&
                state.terminal()->id() != pane && !state.workspace_.tabs().front().root->first;
            state.newTab({}, Shell::Cmd);
            const auto active = state.terminal()->id();
            const bool tab = state.workspace_.tabs().size() == 2 &&
                testCloseReview(owner, L"Close this tab?", false, [&] { state.closeTab(0); }) &&
                state.workspace_.tabs().size() == 2 &&
                testCloseReview(owner, L"Close this tab?", true, [&] { state.closeTab(0); }) &&
                state.workspace_.tabs().size() == 1 && state.terminal()->id() == active;
            const auto close = [&] { SendMessageW(owner, WM_CLOSE, 0, 0); };
            const bool windowed = testCloseReview(owner, L"Close this window?", false, close) && !state.lifecycle_.retiring();
            ShowWindow(owner, SW_MAXIMIZE);
            const bool maximized = IsZoomed(owner) &&
                testCloseReview(owner, L"Close this window?", false, close) && !state.lifecycle_.retiring();
            std::promise<HRESULT> slowSave;
            state.files_.writeForTest() = slowSave.get_future();
            close();
            state.files_.expireClose();
            const bool cancelled = testNotice(owner, L"File still saving",
                L"Closing may interrupt the save. Cancel keeps this window open and lets the save continue.",
                true, [&] { state.advanceFileTasks(); }) && !state.files_.closeDeferred();
            slowSave.set_value(S_OK);
            state.advanceFileTasks();
            if (!require(cancelled && !state.lifecycle_.retiring(), "Cancelling a delayed close survives late save success"))
                return false;
            std::promise<HRESULT> cancelledSave;
            state.files_.writeForTest() = cancelledSave.get_future();
            close();
            cancelledSave.set_value(HRESULT_FROM_WIN32(ERROR_CANCELLED));
            state.advanceFileTasks();
            if (!require(IsWindow(owner) && state.lifecycle_.active() && !state.files_.closeDeferred(),
                         "Refusing an overwrite must cancel the deferred close")) return false;
            std::promise<HRESULT> pendingSave;
            state.files_.writeForTest() = pendingSave.get_future();
            state.closeTab(0);
            const bool deferred = IsWindow(owner) && !state.lifecycle_.retiring() && state.files_.closeDeferred();
            pendingSave.set_value(S_OK);
            const bool closed = IsWindow(owner) &&
                testCloseReview(owner, L"Close this window?", true, [&] { state.advanceFileTasks(); });
            if (IsWindow(owner) && !state.lifecycle_.retiring()) {
                state.config_.confirmCloseSurface = ConfirmCloseSurface::Never;
                close();
            }
            const auto deadline = GetTickCount64() + 3000;
            while (IsWindow(owner) && GetTickCount64() < deadline) {
                Window::maintainWindows();
                Sleep(10);
            }
            const bool splitPassed = require(split, "Split close confirmation preserves or removes only the focused pane");
            const bool tabPassed = require(tab, "Tab close confirmation can cancel or close an inactive tab");
            const bool windowPassed = require(windowed && maximized && deferred && closed && !IsWindow(owner),
                "Closing the last tab waits for snapshot saving and then runs close confirmation");
            return splitPassed && tabPassed && windowPassed;
        };
        if (!closeConfirmation()) return false;
        if (!require(testImageUploadRecovery(hwnd), "Image uploads retry with bounded delays after successful Present"))
            return false;
        if (!require(testTerminalFonts(hwnd), "Terminal fonts preserve fixed grid metrics and diagnose fallback"))
            return false;
        if (!require(testLinkHoverRendering(hwnd),
                     "Link hover uses blue or the high-contrast color, preserves selection, and clears on exit"))
            return false;
        if (!require(testProgrammingLigatures(hwnd),
                     "Programming ligatures preserve grid columns and break at cursor and selection boundaries"))
            return false;
        const auto startup = [&](LaunchOptions launch, const wchar_t* expectedProfile, const std::wstring& directory) {
            Config config;
            config.directory = environment(L"SystemRoot");
            config.confirmCloseSurface = ConfirmCloseSurface::Never;
            config.defaultProfile = L"Build Tools";
            config.profiles.push_back({.name = config.defaultProfile, .executable = shellPath(Shell::Cmd, config),
                                       .directory = config.directory});
            const auto started = createWindow(sessionManager, std::move(launch), std::move(config));
            if (!started) return false;
            auto& state = *reinterpret_cast<Window*>(GetWindowLongPtrW(started, GWLP_USERDATA));
            auto* terminal = state.terminal();
            const auto* profile = terminal->profile();
            const bool first = terminal->inheritedDirectory(true).resolve() == directory &&
                (expectedProfile ? profile && profile->name == expectedProfile : !profile && terminal->shell() == Shell::Cmd);
            state.newTab();
            profile = state.terminal()->profile();
            const bool next = profile && profile->name == L"Build Tools";
            SendMessageW(started, WM_CLOSE, 0, 0);
            const auto deadline = GetTickCount64() + 3000;
            while (IsWindow(started) && GetTickCount64() < deadline) {
                Window::maintainWindows();
                Sleep(10);
            }
            return first && next && !IsWindow(started);
        };
        const auto explicitDirectory = std::filesystem::current_path().wstring();
        if (!require(startup({.directory = explicitDirectory, .shell = Shell::Cmd}, nullptr, explicitDirectory) &&
                     startup({.directory = explicitDirectory, .profile = L"build tools"}, L"Build Tools", explicitDirectory) &&
                     startup({.profile = L"Build Tools"}, L"Build Tools", environment(L"SystemRoot")),
                     "Startup options select the first tab and preserve configured defaults for later tabs")) return false;
        if (!require(testWindowGeometry(), "Pure layout keeps overflow controls and splits aligned across DPI")) return false;
        if (!require(testKittyCompositing(window.graphics_), "Kitty bitmaps respect background layers and split clipping"))
            return false;
        if (!require(testTextAtlas(window.graphics_), "Atlas batches cold glyphs, reuses warm glyphs and preserves complex fallback"))
            return false;
        if (!require(testAtlasEviction(window.graphics_, window.points_), "Recycled atlas tiles match fresh rasterization"))
            return false;
        if (!require(testWideCursor(window.graphics_, window.points_),
                     "Wide cursor shapes align on both cells and respect focus and visibility at 96, 120 and 144 DPI"))
            return false;
        if (!require(testRetainedRendering(window.graphics_), "Retained rows match direct rendering after edits and invalidation"))
            return false;
        if (!require(testScrollRendering(window.graphics_), "Scroll reuse and redraw match direct pixels"))
            return false;
        if (!require(GraphicsTestAccess::labelCache(window.graphics_),
                     "UI layouts distinguish width and alignment, retain hot labels and reset with fonts")) return false;
        if (!require(GraphicsTestAccess::lru(window.graphics_), "The layout cache retains hot glyphs and evicts cold glyphs"))
            return false;
        if (!require(testShellMenuAppearance(hwnd), "Shell menu paints themed rows and exposes the default item label"))
            return false;
        if (const auto path = environment(L"STILL_TEST_PALETTE_SCREENSHOT"); !path.empty()) {
            const auto capturePalette = [&](bool contrast, bool tabs) {
                PopupMenu picker(window.dpi_, ChromePalette(window.config_, contrast), PickerChosen,
                                 static_cast<LPARAM>(ShortcutAction::Palette));
                picker.history = true;
                picker.prompt = L"Command palette   ›   ";
                picker.query = tabs ? L"tab.select" : L"move tab";
                window.populateCommands(picker);
                picker.filterHistory();
                if (!require(picker.create(hwnd, {40, 40}, L"Command palette"), "Create the filtered command palette"))
                    return false;
                ShowWindow(picker.window, SW_SHOWNOACTIVATE);
                SendMessageW(picker.list, LB_SETCURSEL, picker.firstEnabled(), 0);
                RedrawWindow(picker.window, nullptr, nullptr, RDW_UPDATENOW | RDW_INVALIDATE | RDW_ALLCHILDREN);
                auto screenshot = std::filesystem::path(path);
                if (tabs) {
                    if (picker.items.size() != 10 || !picker.items[1].checked || picker.items[2].enabled) return false;
                    screenshot.replace_filename(L"tabs.bmp");
                }
                if (contrast) screenshot.replace_filename(screenshot.stem().wstring() + L"-high-contrast.bmp");
                return captureDialog(picker.window, screenshot);
            };
            for (bool contrast : {false, true}) {
                if (!require(capturePalette(contrast, false) && capturePalette(contrast, true),
                             "Capture move, checked and unavailable tab commands")) return false;
            }
        }
        {
            PopupMenu picker(96, window.config_, PickerChosen);
            picker.options = {{L"Split Right", 1, false, L"Unavailable"}, {L"Split Down", 2}, {L"Paste", 3}};
            picker.query = L"sPl";
            picker.filterHistory();
            if (!require(picker.items.size() == 3 && picker.firstEnabled() == 2 &&
                         picker.items[2].command == 2, "Command filtering retains actions and skips disabled rows"))
                return false;
        }
        window.cycleFocus(false);
        if (!require(window.headerFocus_ == Window::HeaderFocus::Tabs, "Keyboard focus enters the tab strip")) return false;
        window.headerKey(VK_TAB, 0);
        if (!require(window.headerFocus_ == Window::HeaderFocus::NewTab, "Tab reaches the new tab button")) return false;
        const auto testKeyboardFocus = [&] {
            const auto saved = window.palette_;
            RECT client{};
            GetClientRect(hwnd, &client);
            bool rendered = true;
            for (const bool contrast : {false, true}) {
                window.palette_ = ChromePalette(window.config_, contrast);
                if (!window.graphics_.begin(client.right, client.bottom, window.config_.background)) {
                    rendered = false;
                    break;
                }
                window.paintHeader(client.right);
                const auto pixels = GraphicsTestAccess::readFrame(window.graphics_);
                rendered &= pixels.size() == static_cast<size_t>(client.right) * client.bottom;
            }
            window.palette_ = saved;
            return rendered;
        };
        if (!require(testKeyboardFocus(), "Tab focus renders in normal and high contrast palettes")) return false;
        window.headerKey(VK_ESCAPE, 0);
        if (!require(window.headerFocus_ == Window::HeaderFocus::None, "Escape returns to terminal input")) return false;
        const auto compactHeader = [&] {
            const auto& tab = window.chrome_.tabs[0];
            const auto clientHit = [&](RECT area) {
                POINT center{(area.left + area.right) / 2, (area.top + area.bottom) / 2};
                ClientToScreen(hwnd, &center);
                return SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(center.x, center.y)) == HTCLIENT;
            };
            const auto hit = [&](int x, int y) {
                POINT point{x, y};
                ClientToScreen(hwnd, &point);
                return SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y));
            };
            const auto& caption = window.chrome_.caption;
            if (hit(caption[1].left + window.scale(12), window.header() / 2) != HTMAXBUTTON ||
                hit(caption[0].left - window.scale(8), window.header() / 2) != HTCAPTION ||
                hit(caption[0].left - window.scale(8), window.header()) != HTCLIENT ||
                (!IsZoomed(hwnd) && hit(0, 0) != HTTOPLEFT)) return false;
            const auto& tabLabel = window.workspace_.tabs()[0].displayTitle;
            return !IsRectEmpty(&tab.hit) && IsRectEmpty(&tab.close) && tab.hit.right < window.chrome_.plus.left &&
                   tab.hit.right - tab.hit.left - window.scale(37) >= std::min(window.scale(200), window.graphics_.labelWidth(tabLabel)) &&
                   window.chrome_.plus.right == window.chrome_.shellMenu.left && window.chrome_.shellMenu.right < window.chrome_.caption[0].left &&
                   clientHit(tab.hit) && clientHit(window.chrome_.plus) && clientHit(window.chrome_.shellMenu);
        };
        if (!require(compactHeader(), "A single tab and both new-tab controls share the left side of the header"))
            return false;
        const auto testChromeDpiChange = [&] {
            RECT original{}, client{};
            if (!GetWindowRect(hwnd, &original) || !GetClientRect(hwnd, &client)) return false;
            const auto initial = window.dpi_;
            bool aligned = true;
            for (UINT dpi : {96u, 120u, 144u, 168u, 192u, initial}) {
                RECT suggested = original;
                if (dpi != initial) OffsetRect(&suggested, 12, 8);
                SendMessageW(hwnd, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&suggested));
                const auto& maximize = window.chrome_.caption[1];
                POINT center{(maximize.left + maximize.right) / 2, maximize.bottom / 2};
                ClientToScreen(hwnd, &center);
                aligned &= window.graphics_.fontDpi() == dpi && window.header() == pixels(40, dpi) &&
                    window.focus()->area.top == window.header() && maximize.bottom == window.header() &&
                    SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(center.x, center.y)) == HTMAXBUTTON;
                if (!window.graphics_.begin(client.right, client.bottom, window.config_.background)) return false;
                window.compositeHeader(client.right);
                const auto frame = GraphicsTestAccess::readFrame(window.graphics_);
                if (frame.size() != static_cast<size_t>(client.right) * client.bottom) return false;
                const auto boundary = static_cast<size_t>(window.header()) * client.right;
                aligned &= (frame[boundary + 2] >> 24) == 255 &&
                    (frame[boundary - client.right + 2] >> 24) == (window.graphics_.composed() ? 0u : 255u);
            }
            return aligned;
        };
        if (!require(testChromeDpiChange(), "DPI changes align the title bar, Snap target and opaque pane")) return false;
        if (!require(testPasteReview(hwnd), "The frameless paste review supports editing, scrolling, and cancellation")) return false;
        const auto testUpdateNotice = [&](bool hasAction) {
            bool accepted = false;
            const bool shown = testNotice(hwnd, L"Still Terminal Updates", L"Update status details", hasAction, [&] {
                accepted = showNotice(hwnd, L"Still Terminal Updates", L"Update status details",
                                      hasAction ? L"&View release" : nullptr);
            });
            return shown && accepted == !hasAction;
        };
        if (!require(testUpdateNotice(false) && testUpdateNotice(true),
                     "Update and release notices use themed controls, default focus, and keyboard dismissal")) return false;
        INT_PTR choice = 0;
        const bool conflict = testNotice(hwnd, L"Settings changed on disk", L"On disk: 12\r\nYour edit: 15", true, [&] {
            choice = reviewSettingsConflict(hwnd, L"On disk: 12\r\nYour edit: 15");
        });
        if (!require(conflict && choice == IDCANCEL, "Escape cancels the three-way settings conflict dialog")) return false;
        window.openShellMenu();
        const auto* launchMenu = window.popup_.get();
        if (!launchMenu || !launchMenu->list || launchMenu->items.empty() ||
            launchMenu->items.back().label != L"About Still Terminal…" || !launchMenu->items.back().enabled)
            return require(false, "The launch menu offers About Still Terminal");
        const auto list = launchMenu->list;
        SendMessageW(list, WM_KEYDOWN, VK_END, 0);
        SendMessageW(list, WM_KEYDOWN, VK_RETURN, 0);
        MSG about{};
        if (!require(PeekMessageW(&about, hwnd, ShellChosen, ShellChosen, PM_REMOVE) && about.wParam == ShowAbout,
                     "The About entry can be opened with the keyboard")) return false;
        if (!require(testNotice(hwnd, L"About Still Terminal", L"Version " STILL_VERSION, false, [&] {
            DispatchMessageW(&about);
        }), "About displays the complete build version with the default button focused")) return false;
        if (!require(testClipboardReview(hwnd, L"Allow clipboard read?",
                         [&](const auto& text) { return window.reviewClipboard(text, true); }),
                     "Clipboard read consent displays the entire multiline payload and denies the transfer")) return false;
        if (!require(testPasteEditor(hwnd, window.config_), "Multiline paste retains editor focus and returns edited text"))
            return false;
        if (!require(testClipboardReview(hwnd, L"Allow clipboard write?",
                         [&](const auto& text) { return window.reviewClipboard(text, false); },
                         environment(L"STILL_TEST_CLIPBOARD_WRITE_SCREENSHOT")),
                     "Clipboard write consent displays the entire multiline payload and denies the transfer")) return false;
        if (!require(testFileWriteSlots(hwnd), "Save kinds share slots and losing the owner denies replacement"))
            return false;
        if (!require(testDownloadCommit(), "Download commit preserves the old file on denial and replacement failure")) return false;
        const auto dpi = window.graphics_.fontDpi();
        const auto width = window.graphics_.cellWidth(), height = window.graphics_.cellHeight();
        if (!require(!window.graphics_.setFont(0, dpi * 2) && window.graphics_.fontDpi() == dpi &&
                     window.graphics_.cellWidth() == width && window.graphics_.cellHeight() == height,
                     "A failed font update retained DPI and metrics")) return false;
        if (!require(window.graphics_.setFont(window.points_ + 4, dpi) && window.graphics_.cellHeight() > height,
                     "A successful font update committed the new grid")) return false;
        window.zoomFont(-100);
        const bool zoomMin = window.points_ == MinFontPoints;
        window.zoomFont(100);
        const bool zoomMax = window.points_ == MaxFontPoints;
        window.zoomFont(0);
        if (!require(zoomMin && zoomMax && window.points_ == window.config_.points,
                     "Zoom clamps to the configured font-size range and resets to the configured size")) return false;

        constexpr auto shortcut = GHOSTTY_MODS_ALT;
        constexpr auto shifted = GHOSTTY_MODS_ALT | GHOSTTY_MODS_SHIFT;
        constexpr auto windowsShortcut = GHOSTTY_MODS_CTRL | GHOSTTY_MODS_SHIFT;
        window.config_.shortcutStyle = still::builtinKeymap(L"mac");
        if (!require(shortcutFor(still::builtinKeymap(L"mac"), VK_OEM_COMMA, shortcut) == ShortcutAction::OpenConfig &&
                     shortcutFor(still::builtinKeymap(L"windows"), VK_OEM_COMMA, GHOSTTY_MODS_CTRL) == ShortcutAction::OpenConfig &&
                     !shortcutFor(still::builtinKeymap(L"mac"), VK_OEM_COMMA, shortcut | GHOSTTY_MODS_ALT_SIDE) &&
                     !shortcutFor(still::builtinKeymap(L"mac"), VK_OEM_COMMA, GHOSTTY_MODS_CTRL) &&
                     !shortcutFor(still::builtinKeymap(L"windows"), VK_OEM_COMMA, shortcut),
                     "The configuration shortcut follows the selected profile")) return false;

        const auto configFolder = std::filesystem::current_path() / (L"配置 " + std::to_wstring(GetCurrentProcessId()));
        const auto settings = (configFolder / L"config.toml").wstring();
        const auto configValue = [&](const wchar_t* key) {
            std::wstring error;
            const auto doc = readConfigDocument(settings, error);
            return doc ? doc->value(L"terminal", key).value_or(L"") : L"";
        };
        const Config defaultConfig;
        const bool seeded = ensureConfigFile(settings) && configValue(L"font") == defaultConfig.font &&
                            configValue(L"shell") == L"powershell" &&
                            configValue(L"font-size") == std::to_wstring(static_cast<int>(defaultConfig.points)) &&
                            configValue(L"font-ligatures") == L"on" &&
                            configValue(L"padding") == std::to_wstring(defaultConfig.padding) &&
                            configValue(L"scrollback-mib") == std::to_wstring(defaultConfig.scrollback / (1024 * 1024)) &&
                            configValue(L"shortcut-style") == L"mac";
        const bool wroteUnicode = seeded && (std::ofstream(std::filesystem::path(settings), std::ios::binary) << "version=2\n[font]\nfont='测试字体'\n");
        const bool preserved = wroteUnicode && ensureConfigFile(settings) && configValue(L"font") == L"测试字体";
        DeleteFileW(settings.c_str());
        RemoveDirectoryW(configFolder.c_str());
        if (!require(seeded && preserved, "Opening configuration seeds the example and keeps existing Unicode settings"))
            return false;

        const auto longBase = configFolder / std::wstring(140, L'a') / std::wstring(140, L'b');
        const auto previousLocal = environment(L"LOCALAPPDATA");
        if (!require(SetEnvironmentVariableW(L"LOCALAPPDATA", longBase.c_str()), "Set isolated config root")) return false;
        const auto longConfig = L"\\\\?\\" + configPath();
        const bool longCreated = ensureConfigFile(configPath());
        const auto writeConfig = [&](std::string_view bytes) {
            return static_cast<bool>(std::ofstream(std::filesystem::path(longConfig), std::ios::binary) << bytes);
        };
        std::wstring startupError;
        const bool invalidWritten = longCreated && writeConfig("version=2\n[font]\nfont-size='17junk'\n");
        const auto defaults = readStartupConfig(startupError);
        const bool validWritten = invalidWritten && !startupError.empty() && writeConfig(
            "version=2\n[terminal]\nshell='cmd'\nkitty-image-previews=false\ndefault-profile='编码助手'\n"
            "[font]\nfont-size=19\nfont-ligatures=false\n[keybindings]\nshortcut-style='tui'\n"
            "'terminal.search'='Ctrl+Shift+F'\n[profiles.'编码助手']\nexecutable='codex.exe'\n"
            "arguments='--no-alt-screen'\n[profiles.'编码助手'.environment]\nSTILL_PROBE='some value'\n");
        const auto configured = readStartupConfig(startupError);
        const bool wroteLegacy = saveDefaultShell(Shell::Bash);
        const auto legacy = readStartupConfig(startupError);
        const bool wrotePowerShell7 = saveDefaultShell(Shell::PowerShell7);
        const auto powerShell7 = readStartupConfig(startupError);
        SetEnvironmentVariableW(L"LOCALAPPDATA", previousLocal.empty() ? nullptr : previousLocal.c_str());
        DeleteFileW(longConfig.c_str());
        DeleteFileW((longConfig + L".bak").c_str());
        RemoveDirectoryW((L"\\\\?\\" + (longBase / L"Still").wstring()).c_str());
        RemoveDirectoryW((L"\\\\?\\" + longBase.wstring()).c_str());
        RemoveDirectoryW(longBase.parent_path().c_str());
        RemoveDirectoryW(configFolder.c_str());
        if (!require(validWritten && defaults.points == Config{}.points && defaults.padding == Config{}.padding &&
                     defaults.scrollback == Config{}.scrollback && configured.points == 19.f &&
                     defaults.shell == Shell::PowerShell && configured.shell == Shell::Cmd && wroteLegacy &&
                     legacy.shell == Shell::Bash && wrotePowerShell7 && powerShell7.shell == Shell::PowerShell7 &&
                     powerShell7.defaultProfile.empty() && powerShell7.points == configured.points &&
                     powerShell7.profiles.size() == configured.profiles.size(),
                     "Config defaults to PowerShell and preserves explicit shell settings")) return false;
        if (!require(configured.shortcutStyle == still::builtinKeymap(L"tui") && configured.shortcuts.size() == 1 &&
                     defaults.kittyImagePreviews && !configured.kittyImagePreviews &&
                     configured.defaultProfile == L"编码助手" && configured.profiles.size() == 1 &&
                     configured.profiles[0].arguments == L"--no-alt-screen" &&
                     configured.profiles[0].environment == Settings{{L"STILL_PROBE", L"some value"}},
                     "TOML supports Unicode launch profiles and shortcut overrides")) return false;
        if (!require(defaults.fontLigatures && !configured.fontLigatures,
                     "Programming ligatures are enabled by default and respect an explicit opt-out")) return false;
        {
            auto saved = std::exchange(window.config_, legacy);
            window.config_.defaultProfile.clear();
            PopupMenu missing(96, window.config_, ShellChosen), installed(96, window.config_, ShellChosen);
            window.populateShellMenu(missing, false, false);
            window.populateShellMenu(installed, true, true);
            window.config_.shell = Shell::PowerShell7;
            PopupMenu aliasOnly(96, window.config_, ShellChosen), binary(96, window.config_, ShellChosen);
            window.populateShellMenu(aliasOnly, true, false, false, false, true);
            window.populateShellMenu(binary, true, true);
            if (!require(aliasOnly.items[3].command == 3 && aliasOnly.defaultIndex == 3 && binary.defaultIndex == 3,
                         "A configured PowerShell 7 default can use the installed app execution alias")) return false;
            if (shellPath(window.config_.shell, window.config_).empty() && !powerShell7Alias().empty() &&
                !require(window.newTerminal(config.directory, window.config_.shell, nullptr)->shell() == Shell::PowerShell7,
                         "A Store-only PowerShell 7 installation is used for the configured default session")) return false;
            window.config_.shell = Shell::Bash;
            PopupMenu codex(96, window.config_, ShellChosen), claude(96, window.config_, ShellChosen);
            window.populateShellMenu(codex, true, true, true, false);
            window.populateShellMenu(claude, true, true, false, true);
            window.config_.defaultProfile = ClaudeProfileName;
            PopupMenu both(96, window.config_, ShellChosen);
            window.populateShellMenu(both, true, true, true, true);
            window.config_.profiles.push_back({.name = L"Codex", .executable = L"codex.exe"});
            window.config_.defaultProfile = CodexProfileName;
            PopupMenu customized(96, window.config_, ShellChosen);
            window.populateShellMenu(customized, true, true, true, true);
            window.config_ = std::move(saved);
            if (!require(missing.items.size() == 3 && missing.items[0].command == 1 &&
                         missing.items[1].command == 2 && missing.defaultIndex == 1 &&
                         missing.items[2].command == 4 &&
                         installed.items.size() == 5 && installed.items[0].label == L"Git Bash" &&
                         installed.items[0].command == 0 && installed.items[3].label == L"PowerShell 7" &&
                         installed.items[3].command == 3 && installed.items[4].command == 4 && installed.defaultIndex == 0,
                         "The menu lists optional shells when detected and keeps profile commands stable")) return false;
            if (!require(codex.items.size() == 6 && codex.items[4].command == LaunchCodex &&
                         claude.items.size() == 6 && claude.items[4].command == LaunchClaude &&
                         both.items.size() == 7 && both.items[4].label == CodexProfileName &&
                         both.items[5].label == ClaudeProfileName && both.defaultIndex == 5 &&
                         customized.items.size() == 7 && customized.items[4].command == LaunchClaude &&
                         customized.items[6].label == L"Codex" && customized.defaultIndex == 6,
                         "The menu lists each detected CLI and lets an existing Codex profile override discovery")) return false;
        }

        const auto originalSession = window.terminal()->id();
        TerminalTestAccess::output(*window.terminal(), "\x1b]2;short\x07");
        SendMessageW(hwnd, SessionUpdate, originalSession, 0);
        const auto shortTabEnd = window.chrome_.tabs.front().hit.right;
        const auto paneBeforeTitle = window.focus()->area;
        TerminalTestAccess::output(*window.terminal(), "\x1b]2;A substantially longer single tab title for layout\x07");
        SendMessageW(hwnd, SessionUpdate, originalSession, 0);
        if (!require(window.chrome_.tabs.front().hit.right > shortTabEnd &&
                     EqualRect(&paneBeforeTitle, &window.focus()->area),
                     "A single tab responds to its title without changing the pane bounds")) return false;
        auto clipboardFixture = std::make_shared<ClipboardReadRequest>();
        window.clipboard_.start(Window::PendingClipboardRead{
            clipboardFixture, ClipboardPolicy::Ask, originalSession, GetTickCount64() + 1000, true});
        TerminalTestAccess::failNextTerminalFinalNotification();
        window.newTab((configFolder / L"missing").wstring());
        if (!require(!window.clipboard_.pending() && !window.clipboardTimerFallback(),
                     "Switching tabs cancels a pending Ask clipboard read and its timer fallback")) return false;
        window.clipboard_.start(Window::PendingClipboardRead{
            clipboardFixture, ClipboardPolicy::Allow, originalSession, GetTickCount64() + 1000, true});
        window.completePaste();
        if (!require(window.clipboard_.pending() && window.clipboardTimerFallback(),
                     "An Allow read can wait in the background until it completes")) return false;
        clipboardFixture->completedAt = GetTickCount64();
        window.completePaste();
        if (!require(!window.clipboard_.pending() && !window.clipboardTimerFallback(),
                     "A background read completion takes and clears its entire request")) return false;
        if (!require(WaitForSingleObject(Terminal::updateFallbackEvent(), 3000) == WAIT_OBJECT_0 &&
                     window.terminal()->finished() && window.terminal()->needsUpdateDispatch(),
                     "A failed final session notification wakes the UI independently of queued messages")) return false;
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        KillTimer(hwnd, FrameTimer);
        window.scheduler_.reset();
        ValidateRect(hwnd, nullptr);
        Window::dispatchPendingSessionUpdates();
        RECT pendingPaint{}, client{};
        if (!require(!window.scheduler_.pending() && GetUpdateRect(hwnd, &pendingPaint, FALSE) && GetClientRect(hwnd, &client) &&
                     EqualRect(&pendingPaint, &client) && !window.terminal()->needsUpdateDispatch() &&
                     window.terminal()->recovery() == RecoveryAction::ChooseFolder && !window.terminal()->status().empty(),
                     "Fallback dispatch consumes the final update and invalidates the entire recovery frame")) return false;
        ValidateRect(hwnd, nullptr);
        Window::dispatchPendingSessionUpdates();
        if (!require(!GetUpdateRect(hwnd, nullptr, FALSE),
                     "Fallback dispatch acknowledges each pending session once")) return false;
        const auto failedSession = window.terminal()->id();
        window.scheduler_.simulatePending();
        SendMessageW(hwnd, SessionUpdate, failedSession, 0);
        if (!require(TerminalTestAccess::outputNotificationDeferred(*window.terminal()),
                     "A pending frame covers further output from the updated pane")) return false;
        SendMessageW(hwnd, WM_TIMER, FrameTimer, 0);
        if (!require(!window.scheduler_.pending() && !TerminalTestAccess::outputNotificationDeferred(*window.terminal()) &&
                     GetUpdateRect(hwnd, nullptr, FALSE),
                     "The frame timer requests a paint and re-enables output notifications")) return false;
        ValidateRect(hwnd, nullptr);
        SendMessageW(hwnd, WM_TIMER, FrameTimer, 0);
        if (!require(!GetUpdateRect(hwnd, nullptr, FALSE),
                     "A late fallback timer does not repaint an already dispatched frame")) return false;
        auto& [frameWake, animationWake, frameOwner, animationOwner] = testWakeTimers();
        frameWake.reset(CreateWaitableTimerW(nullptr, FALSE, nullptr));
        window.scheduler_.simulatePending();
        scheduleFrameWake(hwnd);
        if (!require(frameOwner == hwnd && WaitForSingleObject(frameWake.get(), 1000) == WAIT_OBJECT_0,
                     "The frame wake signals for the scheduled window")) return false;
        dispatchFrameWake();
        if (!require(!frameOwner && !window.scheduler_.pending() && GetUpdateRect(hwnd, nullptr, FALSE),
                     "The frame wake consumes the pending frame exactly once")) return false;
        ValidateRect(hwnd, nullptr);
        window.scheduler_.simulatePending();
        scheduleFrameWake(hwnd);
        SendMessageW(hwnd, WM_TIMER, FrameTimer, 0);
        if (!require(!frameOwner && !window.scheduler_.pending(), "Fallback dispatch cancels the precise wake")) return false;
        ValidateRect(hwnd, nullptr);
        const auto testOutputWake = [&] {
            using Clock = std::chrono::steady_clock;
            auto& session = *window.terminal();
            window.scheduler_.simulatePending();
            session.deferOutputNotification(true);
            // Use a synthetic timestamp so scheduler jitter cannot turn a busy check into a quiet one.
            window.scheduler_.simulatePending(Clock::now() + std::chrono::seconds(5));
            TerminalTestAccess::setOutputTime(session, window.scheduler_.deadline());
            SendMessageW(hwnd, FrameProbe, 0, 0);
            if (!require(frameOwner == hwnd && window.scheduler_.pending() &&
                         TerminalTestAccess::outputNotificationDeferred(session) && !GetUpdateRect(hwnd, nullptr, FALSE),
                         "Recent output reschedules the quiet check without releasing the batch")) return false;
            window.scheduler_.simulatePending(Clock::now());
            dispatchFrameWake();
            if (!require(!window.scheduler_.pending() && !TerminalTestAccess::outputNotificationDeferred(session) &&
                         GetUpdateRect(hwnd, nullptr, FALSE), "Continuous output cannot postpone the frame deadline"))
                return false;
            ValidateRect(hwnd, nullptr);
            window.scheduler_.simulatePending();
            session.deferOutputNotification(true);
            window.scheduler_.simulatePending(Clock::now() + std::chrono::seconds(5));
            TerminalTestAccess::setOutputTime(session, Clock::now() - std::chrono::seconds(1));
            SendMessageW(hwnd, FrameProbe, 0, 0);
            if (!require(!window.scheduler_.pending() && !TerminalTestAccess::outputNotificationDeferred(session) &&
                         GetUpdateRect(hwnd, nullptr, FALSE), "Quiet output is painted before the frame deadline"))
                return false;
            window.scheduler_.simulatePending();
            session.deferOutputNotification(true);
            scheduleFrameWake(hwnd);
            UpdateWindow(hwnd);
            return require(!frameOwner && !window.scheduler_.pending() && !TerminalTestAccess::outputNotificationDeferred(session),
                           "An intervening paint consumes the pending batch and restores notifications");
        };
        if (!testOutputWake()) return false;
        animationWake.reset(CreateWaitableTimerW(nullptr, FALSE, nullptr));
        const bool wasActive = std::exchange(window.activated_, true);
        window.scheduleFrameDeadline(std::chrono::milliseconds(4));
        ValidateRect(hwnd, nullptr);
        if (!require(animationOwner == hwnd && WaitForSingleObject(animationWake.get(), 1000) == WAIT_OBJECT_0,
                     "Animation deadlines have their own precise wake")) return false;
        dispatchAnimationWake();
        if (!require(!animationOwner && GetUpdateRect(hwnd, nullptr, FALSE),
                     "An animation wake requests a fresh frame")) return false;
        window.scheduleFrameDeadline(std::chrono::seconds(1));
        window.scheduleFrameDeadline({});
        if (!require(!animationOwner, "Stopping animation releases its wake")) return false;
        window.activated_ = wasActive;
        animationWake.close();
        frameWake.close();
        ValidateRect(hwnd, nullptr);
        window.blink_ = true;
        window.updateAfterKeyboardInput(*window.terminal(), PasteResult::Queued);
        if (!require(!GetUpdateRect(hwnd, nullptr, FALSE),
                     "A key with no visible local change waits for terminal output to repaint")) return false;
        window.blink_ = false;
        window.updateAfterKeyboardInput(*window.terminal(), PasteResult::Queued);
        if (!require(window.blink_ && GetUpdateRect(hwnd, nullptr, FALSE),
                     "Keyboard input still restores and redraws a blinking cursor")) return false;
        auto* recoveryPane = window.focus();
        const auto originalArea = recoveryPane->area;
        const auto savedDpi = window.dpi_;
        const auto savedPadding = window.config_.padding;
        bool recoveryEdges = true;
        for (UINT testDpi : {96u, 144u}) {
            window.dpi_ = testDpi;
            recoveryPane->area = {4, 30, 134, 130};
            window.config_.padding = 0;
            const auto button = window.recoveryButtonRect(*recoveryPane);
            window.config_.padding = 40;
            const auto padded = window.recoveryButtonRect(*recoveryPane);
            recoveryEdges &= !IsRectEmpty(&button) && EqualRect(&button, &padded) &&
                button.right <= recoveryPane->area.right && button.bottom <= recoveryPane->area.bottom &&
                PtInRect(&button, {button.left, button.top}) && !PtInRect(&button, {button.right, button.top});
            recoveryPane->area.right = recoveryPane->area.left + 1;
            const auto clipped = window.recoveryButtonRect(*recoveryPane);
            recoveryEdges &= IsRectEmpty(&clipped) != FALSE;
        }
        window.dpi_ = savedDpi;
        window.config_.padding = savedPadding;
        recoveryPane->area = originalArea;
        AccessibilitySnapshot recoverySnapshot;
        window.readAccessibility(recoverySnapshot);
        auto expectedButton = window.recoveryButtonRect(*recoveryPane);
        POINT origin{};
        ClientToScreen(hwnd, &origin);
        OffsetRect(&expectedButton, origin.x, origin.y);
        const bool accessibleEdges = std::any_of(recoverySnapshot.items.begin(), recoverySnapshot.items.end(),
            [&](const auto& item) {
                return item.kind == AccessibleItem::Recovery && item.id == recoveryPane->terminal->id() &&
                       EqualRect(&item.screen, &expectedButton);
            });
        window.closeTab(window.workspace_.active());
        ValidateRect(hwnd, nullptr);
        SendMessageW(hwnd, SessionUpdate, failedSession, 0);
        const bool staleUpdateIgnored = !GetUpdateRect(hwnd, nullptr, FALSE);
        ShowWindow(hwnd, SW_HIDE);
        if (!require(recoveryEdges && accessibleEdges,
                     "Recovery bounds match UIA, DPI scaling, padding and clipped hit edges") ||
            !require(window.terminal()->id() == originalSession && staleUpdateIgnored,
                     "An update from a closed session leaves the surviving pane unchanged")) return false;

        const auto testSnapshotWindow = [&] {
            if (!Terminal::snapshotsAvailable()) return true;
            const auto path = (std::filesystem::current_path() /
                (L"snapshot-window-" + std::to_wstring(GetCurrentProcessId()) + L".stillsnapshot")).wstring();
            struct RemoveFixture {
                const std::wstring& path;
                ~RemoveFixture() { DeleteFileW(path.c_str()); }
            } cleanup{path};
            auto source = window.newTerminal(config.directory, Shell::Cmd, nullptr);
            TerminalTestAccess::output(*source, "a中bXYZ\r\nc語dUVW\r\nthird row for the former recovery button");
            const auto peerPath = path + L".peer.stillsnapshot";
            const RemoveFixture peerCleanup{peerPath};
            const auto peerWindow = createWindow(sessionManager, options, config);
            if (!peerWindow) return false;
            auto& peer = *reinterpret_cast<Window*>(GetWindowLongPtrW(peerWindow, GWLP_USERDATA));
            peer.config_.confirmCloseSurface = ConfirmCloseSurface::Never;
            auto peerSource = peer.newTerminal(config.directory, Shell::Cmd, nullptr);
            TerminalTestAccess::output(*peerSource, "Snapshot in a second window");
            const bool savedBoth = SUCCEEDED(window.startSnapshotWrite(path, source)) &&
                SUCCEEDED(peer.startSnapshotWrite(peerPath, peerSource)) &&
                window.files_.writeForTest().wait_for(std::chrono::seconds(5)) == std::future_status::ready &&
                peer.files_.writeForTest().wait_for(std::chrono::seconds(5)) == std::future_status::ready &&
                SUCCEEDED(window.finishWrite()) && SUCCEEDED(peer.finishWrite());
            SendMessageW(peerWindow, WM_CLOSE, 0, 0);
            const auto peerDeadline = GetTickCount64() + 3000;
            while (IsWindow(peerWindow) && GetTickCount64() < peerDeadline) {
                Window::maintainWindows();
                Sleep(10);
            }
            if (!require(savedBoth && !IsWindow(peerWindow), "Two windows save snapshots independently")) return false;
            for (bool replace : {false, true}) {
                if (FAILED(window.startSnapshotWrite(path, source))) return false;
                const auto deadline = GetTickCount64() + 5000;
                while (!window.files_.needsApproval() && GetTickCount64() < deadline) Sleep(1);
                if (!require(window.files_.needsApproval(), "Existing snapshots require overwrite approval")) return false;
                if (replace) window.files_.approve(true);
                else if (!testNotice(hwnd, L"Save terminal snapshot", L"Replace the existing file?\r\n\r\n" + path,
                                     true, [&] { window.advanceSave(); })) return false;
                if (window.files_.writeForTest().wait_for(std::chrono::seconds(5)) != std::future_status::ready ||
                    window.finishWrite() != (replace ? S_OK : HRESULT_FROM_WIN32(ERROR_CANCELLED))) return false;
            }
            if (FAILED(window.startSnapshotRead(path)) ||
                window.startSnapshotRead(path) != HRESULT_FROM_WIN32(ERROR_BUSY) ||
                window.files_.readForTest().wait_for(std::chrono::seconds(5)) != std::future_status::ready) return false;
            window.advanceFileTasks();
            auto* snapshot = window.terminal();
            if (!snapshot || !snapshot->readOnly()) return false;
            while (snapshot->snapshotLoading()) window.advanceFileTasks();
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            const auto id = snapshot->id();
            const auto area = window.focus()->area;
            const auto emptyRecovery = window.recoveryButtonRect(*window.focus());
            const POINT previousButton{area.left + window.scale(21), area.top + window.scale(48)};
            SendMessageW(hwnd, AccessibilityInvoke, AccessibleItem::Recovery, id);
            window.recover();
            window.retry();
            window.click(previousButton, GHOSTTY_MOUSE_BUTTON_LEFT, false);
            const POINT drag{previousButton.x + window.scale(54), previousButton.y};
            window.move(drag);
            window.release(drag, GHOSTTY_MOUSE_BUTTON_LEFT);
            if (window.terminal() != snapshot || !snapshot->readOnly() || !snapshot->hasSelection() ||
                !IsRectEmpty(&emptyRecovery)) return false;

            const auto width = window.graphics_.cellWidth(), height = window.graphics_.cellHeight();
            const auto readSelection = [&](bool rectangle) {
                snapshot->select(width + 1, 1, true);
                snapshot->select(4 * width - 1, height + 1, false, false, 0, false, rectangle);
                snapshot->endSelectionGesture();
                snapshot->frame();
                window.updateAccessibility();
                Microsoft::WRL::ComPtr<IRawElementProviderSimple> pane;
                Microsoft::WRL::ComPtr<IUnknown> pattern;
                Microsoft::WRL::ComPtr<ITextProvider> text;
                SupportedTextSelection supported{};
                SAFEARRAY* raw = nullptr;
                std::vector<std::wstring> spans;
                if (FAILED(accessiblePaneProvider(window.accessibility_, id, pane.GetAddressOf())) ||
                    FAILED(pane->GetPatternProvider(UIA_TextPatternId, pattern.GetAddressOf())) ||
                    FAILED(pattern.As(&text)) || FAILED(text->get_SupportedTextSelection(&supported)) ||
                    supported != SupportedTextSelection_Multiple || FAILED(text->GetSelection(&raw)) || !raw)
                    return spans;
                const std::unique_ptr<SAFEARRAY, decltype(&SafeArrayDestroy)> ranges(raw, SafeArrayDestroy);
                LONG last = 0;
                if (FAILED(SafeArrayGetUBound(raw, 1, &last))) return spans;
                for (LONG index = 0; index <= last; ++index) {
                    Microsoft::WRL::ComPtr<IUnknown> entry;
                    Microsoft::WRL::ComPtr<ITextRangeProvider> range;
                    BSTR value = nullptr;
                    if (FAILED(SafeArrayGetElement(raw, &index, entry.GetAddressOf())) ||
                        FAILED(entry.As(&range)) || FAILED(range->GetText(-1, &value))) return std::vector<std::wstring>{};
                    const std::unique_ptr<wchar_t, decltype(&SysFreeString)> textValue(value, SysFreeString);
                    spans.emplace_back(value, SysStringLen(value));
                }
                return spans;
            };
            const auto rectangle = readSelection(true);
            const auto linear = readSelection(false);
            const auto accessibility = window.accessibility_->snapshot.load();
            const bool hasRecovery = std::ranges::any_of(accessibility->items, [id](const auto& item) {
                return item.kind == AccessibleItem::Recovery && item.id == id;
            });
            ShowWindow(hwnd, SW_HIDE);
            window.closeTab(window.workspace_.active());
            return !hasRecovery && rectangle == std::vector<std::wstring>{L"中b", L"語d"} && linear.size() == 1 &&
                linear.front().starts_with(L"中bXYZ") && linear.front().ends_with(L"\r\nc語d") &&
                window.terminal()->id() == originalSession;
        };
        if (!require(testSnapshotWindow(), "Snapshot file jobs preserve read-only selection and expose accurate UIA ranges"))
            return false;

        constexpr LPARAM keypadUp = 0x48LL << 16;
        constexpr LPARAM extended = 1LL << 24;
        if (!require(physicalKey(VK_UP, keypadUp) == GHOSTTY_KEY_NUMPAD_UP &&
                     physicalKey(VK_UP, keypadUp | extended) == GHOSTTY_KEY_ARROW_UP &&
                     physicalKey(VK_RETURN, extended) == GHOSTTY_KEY_NUMPAD_ENTER &&
                     physicalKey(VK_NUMPAD8, keypadUp) == GHOSTTY_KEY_NUMPAD_8,
                     "Num Lock and extended scans preserve physical keypad identity")) return false;

        if (!require(!shortcutFor(still::builtinKeymap(L"mac"), 'C', GHOSTTY_MODS_CTRL) &&
                     !shortcutFor(still::builtinKeymap(L"mac"), 'T', windowsShortcut) &&
                     shortcutFor(still::builtinKeymap(L"mac"), 'C', shortcut) == ShortcutAction::Copy &&
                     shortcutFor(still::builtinKeymap(L"mac"), 'V', shortcut) == ShortcutAction::Paste &&
                     shortcutFor(still::builtinKeymap(L"mac"), 'F', shortcut) == ShortcutAction::Search,
                     "Mac-style commands leave Ctrl chords available to Bash")) return false;
        for (const auto& entry : commandRegistry) {
            if (!require(findCommand(entry.id) == &entry &&
                         (entry.context == CommandContext::Menu || findLegacyCommand(entry.legacyId) == &entry) &&
                         !findCommand(entry.legacyId) && !entry.label.empty() && !entry.category().empty() &&
                         entry.id.contains(L'.') && &commandDefinition(entry.action) == &entry,
                         "Command IDs and legacy mappings must be unique and round-trip")) return false;
        }
        std::wstring bindingError;
        readBindings({{L"copy", L"F7"}}, &bindingError);
        if (!require(bindingError.contains(L"terminal.copy"), "Legacy bindings require manual migration")) return false;
        bindingError.clear();
        readBindings({{L"tab.new", L"F7"}, {L"TAB.NEW", L"none"}}, &bindingError);
        if (!require(!bindingError.empty(), "Duplicate command overrides must fail")) return false;
        const auto bindings = readBindings({{L"terminal.search", L"Ctrl+Shift+S"}, {L"terminal.paste", L"none"},
                                            {L"window.zoomIn", L"invalid"}});
        if (!require(!shortcutFor(still::builtinKeymap(L"mac"), bindings, 'F', shortcut) &&
                     !shortcutFor(still::builtinKeymap(L"mac"), bindings, 'V', shortcut) &&
                     shortcutFor(still::builtinKeymap(L"mac"), bindings, 'S', windowsShortcut) == ShortcutAction::Search &&
                     shortcutFor(still::builtinKeymap(L"mac"), bindings, VK_OEM_PLUS, shortcut) == ShortcutAction::ZoomIn &&
                     !shortcutFor(still::builtinKeymap(L"tui"), 'D', shortcut) &&
                     !shortcutFor(still::builtinKeymap(L"tui"), VK_TAB, GHOSTTY_MODS_SHIFT) &&
                     !shortcutFor(still::builtinKeymap(L"tui"), VK_PRIOR, GHOSTTY_MODS_SHIFT),
                     "Overrides replace preset chords and the TUI preset preserves app navigation")) return false;
        constexpr auto promptShortcut = GHOSTTY_MODS_CTRL | GHOSTTY_MODS_ALT;
        const auto promptBindings = readBindings({{L"terminal.previousPrompt", L"none"}, {L"terminal.nextPrompt", L"Ctrl+Shift+P"}});
        if (!require(shortcutFor(still::builtinKeymap(L"mac"), VK_PRIOR, promptShortcut) == ShortcutAction::PreviousPrompt &&
                     shortcutFor(still::builtinKeymap(L"windows"), VK_NEXT, promptShortcut) == ShortcutAction::NextPrompt &&
                     shortcutFor(still::builtinKeymap(L"windows"), VK_DOWN, windowsShortcut) == ShortcutAction::ShellMenu &&
                     !shortcutFor(still::builtinKeymap(L"tui"), promptBindings, VK_PRIOR, promptShortcut) &&
                     shortcutFor(still::builtinKeymap(L"tui"), promptBindings, 'P', windowsShortcut) == ShortcutAction::NextPrompt,
                     "Prompt shortcuts can be overridden without shadowing the shell menu")) return false;

        BYTE originalKeys[256]{};
        if (!require(GetKeyboardState(originalKeys), "Read the keyboard state")) return false;
        BYTE keys[256]{};
        keys[VK_MENU] = keys[VK_RMENU] = 0x80;
        if (!require(SetKeyboardState(keys), "Simulate right Alt")) return false;
        MSG keyMessage{hwnd, WM_SYSKEYDOWN, 'T', 1};
        const bool rightAltPasses = !window.pretranslate(keyMessage) &&
                                    (window.input_.textKeyState().mods & GHOSTTY_MODS_ALT_SIDE);
        keys[VK_CONTROL] = keys[VK_LCONTROL] = 0x80;
        const bool altGrPasses = SetKeyboardState(keys) && !window.pretranslate(keyMessage) && window.input_.textKeyState().mods == 0;
        keys[VK_CONTROL] = keys[VK_LCONTROL] = keys[VK_RMENU] = 0;
        keys[VK_LMENU] = 0x80;
        const bool leftAltSet = SetKeyboardState(keys) != FALSE;
        keyMessage.wParam = VK_SPACE;
        const bool systemShortcutPasses = leftAltSet && !window.pretranslate(keyMessage);
        const auto original = window.terminal()->id();
        keyMessage.wParam = 'T';
        const bool leftAltHandled = leftAltSet && window.pretranslate(keyMessage);
        const auto tabsAfterPress = window.workspace_.tabs().size();
        keyMessage.lParam |= 1 << 30;
        const bool repeatHandled = window.pretranslate(keyMessage) && window.workspace_.tabs().size() == tabsAfterPress;
        const bool restored = SetKeyboardState(originalKeys) != FALSE;
        keyMessage.message = WM_SYSKEYUP;
        const bool releaseHandled = window.pretranslate(keyMessage);
        if (!require(rightAltPasses && altGrPasses && systemShortcutPasses && leftAltHandled &&
                     repeatHandled && restored && releaseHandled,
                     "Key routing preserves right Alt, AltGr, and Alt+Space, and runs one-shot shortcuts once")) return false;
        const auto second = window.terminal()->id();
        if (!require(window.workspace_.tabs().size() == 2 && second != original, "New tab is active")) return false;
        constexpr LPARAM f24Press = (0x76 << 16) | 1;
        const MSG f24{hwnd, WM_KEYDOWN, VK_F24, f24Press};
        const auto f24Slot = keySlot(f24.wParam, f24.lParam);
        if (!require(window.pretranslate(f24) && window.input_.pressedKey(f24Slot) == GHOSTTY_KEY_F24,
                     "The active pane owns an extended physical key")) return false;
        const MSG pending{hwnd, WM_KEYDOWN, 'A', (0x1e << 16) | 1};
        if (!require(!window.pretranslate(pending) && window.input_.textKeyState().slot.has_value(),
                     "A printable key is pending Windows translation")) return false;
        window.selectTab(0);
        if (!require(!window.input_.textKeyState().slot && window.input_.pressedKey(f24Slot) == GHOSTTY_KEY_UNIDENTIFIED,
                     "Switching panes releases physical keys and drops pending translated text")) return false;
        SendMessageW(hwnd, WM_CHAR, 'a', pending.lParam);
        SendMessageW(hwnd, WM_KEYUP, VK_F24, f24Press | (1ull << 31));
        if (!require(window.input_.pressedKey(f24Slot) == GHOSTTY_KEY_UNIDENTIFIED,
                     "Late text and key-up do not become owned by the new pane")) return false;
        window.selectTab(1);
        TerminalTestAccess::output(*window.workspace_.tabs()[0].focus->terminal, "\a");
        TerminalTestAccess::output(*window.workspace_.tabs()[0].focus->terminal, "\x1b]9;4;2;25\a");
        SendMessageW(hwnd, SessionUpdate, original, 0);
        if (!require(hasPendingNotification(*window.workspace_.tabs()[0].root) &&
                     !hasPendingNotification(*window.workspace_.tabs()[1].root) &&
                     window.workspace_.tabs()[0].progress == TerminalProgress{TerminalProgress::Error, 25} &&
                     window.workspace_.tabs()[1].progress.state == TerminalProgress::None,
                     "A background session updates only its own tab's attention and progress")) return false;
        const auto testTaskbarProgress = [&] {
            const auto taskbar = Microsoft::WRL::Make<TestTaskbar>();
            if (!taskbar) return false;
            taskbar->calls.reserve(16);
            auto previousTaskbar = window.taskbar_.replace(Microsoft::WRL::ComPtr<ITaskbarList3>(taskbar));
            const auto report = [&](std::string_view sequence) {
                TerminalTestAccess::output(*window.terminal(), sequence);
                SendMessageW(hwnd, SessionUpdate, second, 0);
            };
            window.selectTab(0);
            window.selectTab(1);
            report("\x1b]9;4;4;40\a");
            report("\x1b]9;4;3\a");
            report("\x1b]9;4;3;90\a");
            taskbar->failNextValue = true;
            report("\x1b]9;4;1;60\a");
            SendMessageW(hwnd, SessionUpdate, second, 0);
            report("\x1b]9;4;1;70\a");
            report("\x1b]9;4;0\a");
            window.taskbar_.replace(std::move(previousTaskbar));
            window.updateTaskbarProgress();
            constexpr auto value = TBPF_NOPROGRESS;
            return taskbar->calls == std::vector<TestTaskbar::Call>{
                {TBPF_ERROR}, {value, 25, 100}, {TBPF_NOPROGRESS}, {TBPF_PAUSED}, {value, 40, 100},
                {TBPF_NOPROGRESS}, {TBPF_INDETERMINATE}, {TBPF_NORMAL}, {value, 60, 100},
                {TBPF_NORMAL}, {value, 60, 100}, {value, 70, 100}, {TBPF_NOPROGRESS},
            };
        };
        auto& backgroundTerminal = *window.workspace_.tabs()[0].focus->terminal;
        backgroundTerminal.acknowledge();
        MSG titleMessage{};
        while (PeekMessageW(&titleMessage, hwnd, SessionUpdate, SessionUpdate, PM_REMOVE)) {
            DispatchMessageW(&titleMessage);
        }
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        window.layout();
        ValidateRect(hwnd, nullptr);
        TerminalTestAccess::output(backgroundTerminal, "\x1b]2;first title\x07");
        TerminalTestAccess::output(backgroundTerminal, "\x1b]2;last title\x07");
        while (PeekMessageW(&titleMessage, hwnd, SessionUpdate, SessionUpdate, PM_REMOVE)) {
            DispatchMessageW(&titleMessage);
        }
        AccessibilitySnapshot accessibility;
        window.readAccessibility(accessibility);
        const auto invalidated = GetUpdateRect(hwnd, nullptr, FALSE);
        const bool updatedName = accessibility.items.size() >= 2 &&
            accessibility.items[1].name == L"Tab 1: last title, attention requested";
        if (accessibility.items.size() >= 2 && (!invalidated || !updatedName)) {
            std::fprintf(stderr, "Background tab update: invalidated=%d, title=%s\n",
                         invalidated, narrow(accessibility.items[1].name).c_str());
        }
        if (!require(invalidated && updatedName,
                     "Back-to-back background titles invalidate the window and update the accessible name while retaining attention"))
            return false;
        if (!require(accessibility.items.size() == 4 && accessibility.items[1].kind == AccessibleItem::Tab &&
                     accessibility.items[1].status == L"Error at 25%" &&
                     accessibility.items[2].selected && accessibility.items[3].kind == AccessibleItem::Pane,
                     "Accessibility exposes tab selection and the visible pane")) return false;
        if (!require(testTaskbarProgress(), "Taskbar follows the active tab, resets before indeterminate, and retries failed updates"))
            return false;
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        TerminalTestAccess::output(*window.terminal(), "\x1b[?1049h\x1b[HUIA-中文");
        window.terminal()->frame();
        window.updateAccessibility();
        Microsoft::WRL::ComPtr<IRawElementProviderSimple> paneProvider;
        Microsoft::WRL::ComPtr<IUnknown> pattern;
        Microsoft::WRL::ComPtr<ITextProvider> textProvider;
        Microsoft::WRL::ComPtr<ITextRangeProvider> range;
        BSTR contents = nullptr;
        const auto paneId = window.terminal()->id();
        const bool readable = SUCCEEDED(accessiblePaneProvider(window.accessibility_, paneId, paneProvider.GetAddressOf())) &&
            SUCCEEDED(paneProvider->GetPatternProvider(UIA_TextPatternId, pattern.GetAddressOf())) && pattern &&
            SUCCEEDED(pattern.As(&textProvider)) && SUCCEEDED(textProvider->get_DocumentRange(range.GetAddressOf())) &&
            SUCCEEDED(range->GetText(-1, &contents)) && contents &&
            std::wstring_view(contents, SysStringLen(contents)).find(L"UIA-中文") != std::wstring_view::npos;
        SysFreeString(contents);
        TerminalTestAccess::output(*window.terminal(), "\x1b[?1049l");
        const auto testScrollbar = [&] {
            auto& current = *window.terminal();
            std::string history;
            for (int i = 0; i < 200; ++i) history += "scrollbar row\r\n";
            TerminalTestAccess::output(current, history);
            current.frame();
            auto bar = window.scrollbarLayout(*window.focus());
            if (IsRectEmpty(&bar.thumb) || bar.thumb.bottom != bar.track.bottom) return false;
            const auto testScrollbarColors = [&] {
                const auto background = window.config_.background, foreground = window.config_.foreground;
                Frame colors;
                colors.background = background;
                colors.foreground = foreground;
                RECT client{};
                GetClientRect(hwnd, &client);
                const auto tab = window.chrome_.tabs[window.workspace_.active()].hit;
                const POINT thumb{(bar.thumb.left + bar.thumb.right) / 2, (bar.thumb.top + bar.thumb.bottom) / 2};
                const POINT progress{tab.left + (tab.right - tab.left) / 4, tab.bottom - window.scale(3)};
                const bool savedContrast = window.palette_.highContrast, savedActive = window.activated_;
                const POINT savedHover = window.input_.hover();
                const auto systemRgb = [](int index) {
                    const auto color = GetSysColor(index);
                    return (uint32_t(GetRValue(color)) << 16) | (uint32_t(GetGValue(color)) << 8) | GetBValue(color);
                };
                auto draw = [&](bool contrast, bool hovered, bool withProgress,
                                uint32_t thumbColor, uint32_t progressColor) {
                    window.palette_ = ChromePalette(window.config_, contrast);
                    window.activated_ = false;
                    window.input_.hoverAt(hovered ? thumb : POINT{-1, -1});
                    if (!window.graphics_.begin(client.right, client.bottom, background)) return false;
                    window.paintScrollbar(*window.focus(), colors);
                    window.paintTabProgress(tab, withProgress ? TerminalProgress{TerminalProgress::Normal, 50}
                                                               : TerminalProgress{}, window.palette_);
                    const auto pixels = GraphicsTestAccess::readFrame(window.graphics_);
                    if (pixels.size() != static_cast<size_t>(client.right) * client.bottom) return false;
                    const auto rgb = [&](POINT point) { return pixels[point.y * client.right + point.x] & 0xffffff; };
                    return rgb(thumb) == thumbColor && rgb(progress) == progressColor;
                };
                const bool ok = draw(false, false, false, blend(window.config_.chromeBackground, window.config_.chromeForeground, 39), background) &&
                    draw(false, true, true, blend(window.config_.chromeBackground, window.config_.chromeForeground, 67), window.config_.chromeForeground) &&
                    draw(true, true, true, systemRgb(COLOR_HIGHLIGHT), systemRgb(COLOR_HIGHLIGHT));
                window.palette_ = ChromePalette(window.config_, savedContrast);
                window.activated_ = savedActive;
                window.input_.hoverAt(savedHover);
                return ok;
            };
            if (!require(testScrollbarColors(), "Scrollbar and tab progress draw themed and high-contrast pixels"))
                return false;
            const auto testHeaderColors = [&] {
                const auto background = window.config_.chromeBackground;
                RECT client{};
                GetClientRect(hwnd, &client);
                const auto tab = window.chrome_.tabs[window.workspace_.active()].hit;
                const auto offset = window.scale(5);
                const POINT tabFill{(tab.left + tab.right) / 2, tab.top + window.scale(3)};
                const POINT plus{window.chrome_.plus.left + offset, window.chrome_.plus.top + offset};
                const POINT close{window.chrome_.caption[2].left + offset, offset};
                const auto systemRgb = [](int index) {
                    const auto color = GetSysColor(index);
                    return (uint32_t(GetRValue(color)) << 16) | (uint32_t(GetGValue(color)) << 8) | GetBValue(color);
                };
                const bool savedContrast = window.palette_.highContrast;
                const auto savedHover = window.input_.hover();
                const auto savedHot = window.input_.captionHot(), savedPressed = window.input_.captionPressed();
                const auto screenshots = environment(L"STILL_TEST_HEADER_SCREENSHOTS");
                const auto draw = [&](bool contrast, bool pressed) {
                    window.palette_ = ChromePalette(window.config_, contrast);
                    window.input_.hoverAt(plus);
                    window.input_.simulateCaption(2, pressed ? 2 : -1);
                    if (!window.graphics_.begin(client.right, client.bottom, background)) return false;
                    window.paintHeader(client.right);
                    const auto pixels = GraphicsTestAccess::readFrame(window.graphics_);
                    if (pixels.size() != static_cast<size_t>(client.right) * client.bottom) return false;
                    if (!screenshots.empty() && !pressed) {
                        const auto name = contrast ? L"header-high-contrast.bmp" : L"header-dark.bmp";
                        if (!saveWindowPreview(std::filesystem::path(screenshots) / name, pixels, client.right,
                                               window.header())) return false;
                    }
                    const auto rgb = [&](POINT point) { return pixels[point.y * client.right + point.x] & 0xffffff; };
                    const auto highlight = systemRgb(COLOR_HIGHLIGHT);
                    const bool transparent = !contrast && window.graphics_.composed();
                    const bool system = !transparent;
                    return (pixels[2 * client.right + 2] >> 24) == (transparent ? 0u : 255u) &&
                           (pixels[window.header() * client.right + 2] >> 24) == 255 &&
                           rgb({2, 2}) == (system ? systemRgb(COLOR_WINDOW) : 0) &&
                           rgb(tabFill) == (system ? highlight : blend(background, window.config_.accent, 16)) &&
                           rgb(plus) == (system ? highlight : ChromePalette(window.config_, false).hover) &&
                           rgb(close) == (system ? (pressed ? systemRgb(COLOR_WINDOWTEXT) : highlight) : 0xc42b1cu);
                };
                const auto cachedHeader = [&](bool contrast) {
                    window.palette_ = ChromePalette(window.config_, contrast);
                    window.input_.hoverAt({-1, -1});
                    window.input_.simulateCaption(-1, -1);
                    window.headerDirty_ = true;
                    if (!window.graphics_.begin(client.right, client.bottom, background)) return false;
                    window.paintHeader(client.right);
                    const auto direct = GraphicsTestAccess::readFrame(window.graphics_);
                    if (direct.empty() || !window.graphics_.begin(client.right, client.bottom, background)) return false;
                    window.compositeHeader(client.right);
                    const auto cached = GraphicsTestAccess::readFrame(window.graphics_);
                    // Direct2D can round antialiased edges differently on the two render targets.
                    const auto sameColor = [](uint32_t a, uint32_t b) {
                        if (a == b) return true;
                        if ((a >> 24) != (b >> 24)) return false;
                        for (int shift : {0, 8, 16}) {
                            const int delta = int((a >> shift) & 255) - int((b >> shift) & 255);
                            if (std::abs(delta) > 1) return false;
                        }
                        return true;
                    };
                    if (!std::ranges::equal(direct, cached, sameColor)) return false;
                    // Reusing the same bitmap must be bit-exact.
                    if (!window.graphics_.begin(client.right, client.bottom, background)) return false;
                    window.compositeHeader(client.right);
                    return cached == GraphicsTestAccess::readFrame(window.graphics_);
                };
                const bool composed = window.graphics_.composed();
                bool ok = draw(false, false) && draw(true, false) && draw(true, true) &&
                          cachedHeader(false) && cachedHeader(true);
                // Simulate an effects policy change without modifying the desktop settings.
                window.graphics_.enableBackdrop(false);
                ok &= cachedHeader(false) && !window.graphics_.composed() && draw(false, true);
                window.updateCaption();
                ok &= cachedHeader(false) && window.graphics_.composed() == composed;
                window.headerDirty_ = true;
                window.palette_ = ChromePalette(window.config_, savedContrast);
                window.input_.hoverAt(savedHover);
                window.input_.simulateCaption(savedHot, savedPressed);
                return ok;
            };
            if (!require(testHeaderColors(), "Title bar uses system colors for selected, hovered and pressed states"))
                return false;
            mouse(WM_LBUTTONDOWN, bar.thumb);
            if (window.input_.gesture().scrollbarPane != window.focus() || GetCapture() != hwnd) return false;
            SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(bar.thumb.left + 1, bar.track.top));
            mouse(WM_LBUTTONUP, bar.track);
            if (!canceled() || current.frame().scrollbar.offset != 0) return false;
            bar = window.scrollbarLayout(*window.focus());
            mouse(WM_LBUTTONDOWN, {bar.track.left, bar.thumb.bottom, bar.track.right, bar.track.bottom});
            mouse(WM_LBUTTONUP, bar.track);
            const auto page = current.frame().scrollbar;
            if (page.offset != page.len) return false;
            window.updateAccessibility();
            Microsoft::WRL::ComPtr<IUnknown> scrollPattern;
            Microsoft::WRL::ComPtr<IScrollProvider> provider;
            BOOL scrollable = FALSE;
            double percent = 0;
            if (!paneProvider || FAILED(paneProvider->GetPatternProvider(UIA_ScrollPatternId, scrollPattern.GetAddressOf())) ||
                !scrollPattern || FAILED(scrollPattern.As(&provider)) ||
                FAILED(provider->get_VerticallyScrollable(&scrollable)) || !scrollable ||
                FAILED(provider->get_VerticalScrollPercent(&percent)) || percent <= 0 || percent >= 100 ||
                FAILED(provider->SetScrollPercent(UIA_ScrollPatternNoScroll, 100.))) return false;
            MSG scroll{};
            if (!PeekMessageW(&scroll, hwnd, AccessibilityScroll, AccessibilityScroll, PM_REMOVE)) return false;
            DispatchMessageW(&scroll);
            const auto bottom = current.frame().scrollbar;
            const bool keyboard = window.shortcut(VK_HOME, GHOSTTY_MODS_SHIFT) && current.frame().scrollbar.offset == 0 &&
                window.shortcut(VK_END, GHOSTTY_MODS_SHIFT) && current.frame().scrollbar.offset == bottom.offset;
            TerminalTestAccess::output(current, "\x1b[?1049h");
            current.frame();
            const auto alternate = window.scrollbarLayout(*window.focus());
            TerminalTestAccess::output(current, "\x1b[?1049l");
            current.clearScreen();
            return keyboard && bottom.offset == bottom.total - bottom.len && IsRectEmpty(&alternate.track);
        };
        if (!require(testScrollbar(), "Scrollbar drag, page clicks, and UI Automation share the pane viewport"))
            return false;
        ShowWindow(hwnd, SW_HIDE);
        window.updateAccessibility();
        if (!require(readable, "UI Automation TextPattern reads visible Unicode text through a published snapshot"))
            return false;
        SendMessageW(hwnd, AccessibilityInvoke, AccessibleItem::Tab, accessibility.items[1].id);
        if (!require(window.terminal()->id() == original, "Accessible tab activation selects its session")) return false;
        SendMessageW(hwnd, AccessibilityInvoke, AccessibleItem::Tab, accessibility.items[2].id);

        if (!require(window.shortcut('1', shortcut) && window.terminal()->id() == original &&
                     window.shortcut('Q', shortcut) && window.terminal()->id() == second,
                     "Number keys select tabs and last-tab returns to the previous session")) return false;
        if (!require(!window.execute(ShortcutAction::Leader), "Unbound Leader must be unavailable")) return false;
        window.bindings_.push_back({ShortcutAction::Leader, VK_F12});
        window.execute(ShortcutAction::Leader);
        window.bindings_.pop_back();
        if (!require(window.leader_, "Leader starts a timed chord")) return false;
        SendMessageW(hwnd, WM_TIMER, LeaderTimer, 0);
        if (!require(!window.leader_, "Leader timeout restores normal keyboard routing")) return false;
        window.execute(ShortcutAction::CopyMode);
        const auto modeKey = [&](WPARAM key) {
            return window.pretranslate(MSG{hwnd, WM_KEYDOWN, key, 1}) &&
                   window.pretranslate(MSG{hwnd, WM_KEYUP, key, 1});
        };
        if (!require(modeKey('V') && window.copyShape_ == CopyShape::Character && modeKey(VK_ESCAPE) &&
                     window.copying_ && window.copyShape_ == CopyShape::None && modeKey(VK_ESCAPE) &&
                     !window.copying_, "Escape cancels the keyboard selection before leaving copy mode")) return false;
        window.shortcut(VK_OEM_4, shifted);
        if (!require(window.terminal()->id() == original, "Alt+Shift+[ selects the previous tab")) return false;
        window.shortcut(VK_OEM_6, shifted);
        if (!require(window.terminal()->id() == second, "Alt+Shift+] selects the next tab")) return false;
        window.config_.shortcutStyle = still::builtinKeymap(L"windows");
        if (!require(!window.shortcut('T', shortcut) &&
                     window.shortcut(VK_TAB, GHOSTTY_MODS_CTRL) && window.terminal()->id() == original &&
                     window.shortcut(VK_TAB, windowsShortcut) && window.terminal()->id() == second &&
                     shortcutFor(still::builtinKeymap(L"windows"), 'T', windowsShortcut) == ShortcutAction::NewTab,
                     "Windows style restores legacy tab shortcuts")) return false;
        window.config_.shortcutStyle = still::builtinKeymap(L"mac");

        mouse(WM_LBUTTONDOWN, window.chrome_.tabs[0].hit);
        if (!require(window.input_.gesture().tabDrag == 0, "Mouse down starts tab drag")) return false;
        SendMessageW(hwnd, WM_CAPTURECHANGED, 0, 0);
        mouse(WM_MOUSEMOVE, window.chrome_.tabs[1].hit);
        if (!require(canceled() && window.workspace_.tabs()[0].focus->terminal->id() == original,
                     "Capture loss canceled drag and prevented reorder")) return false;

        mouse(WM_LBUTTONDOWN, window.chrome_.tabs[0].hit);
        mouse(WM_MOUSEMOVE, window.chrome_.tabs[1].hit);
        if (!require(window.workspace_.active() == 1 && window.terminal()->id() == original &&
                     window.workspace_.tabs()[0].focus->terminal->id() == second,
                     "Dragging reorders tabs and keeps the dragged session active")) return false;
        window.shortcut('W', shortcut);
        mouse(WM_MOUSEMOVE, window.chrome_.tabs[0].hit);
        if (!require(canceled() && window.workspace_.tabs().size() == 1 && window.terminal()->id() == second && compactHeader(),
                     "Closing a dragged tab restores focus and cancels capture")) return false;

        ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
        if (!require(IsIconic(hwnd) && window.chrome_.tabs.empty(), "Minimizing invalidates header geometry"))
            return false;
        window.newTab({}, Shell::Cmd);
        if (!require(window.chrome_.tabs.empty(), "Adding a minimized tab does not reuse old geometry")) return false;
        window.closeTab(window.workspace_.active());
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        if (!require(!IsIconic(hwnd) && window.chrome_.tabs.size() == 1 && compactHeader(),
                     "Restoring rebuilds the header for the remaining tab")) return false;
        ShowWindow(hwnd, SW_HIDE);

        window.shortcut('D', shortcut);
        auto& root = *window.workspace_.tabs()[0].root;
        if (!require(root.second && !root.stacked && window.focus() == root.second.get(),
                     "Alt+D splits right and focuses the new pane")) return false;
        TerminalTestAccess::output(*root.first->terminal, "\x1b]9;4;2;30\a");
        TerminalTestAccess::output(*root.second->terminal, "\x1b]9;4;1;70\a");
        SendMessageW(hwnd, SessionUpdate, root.first->terminal->id(), 0);
        if (!require(window.workspace_.tabs()[0].progress == TerminalProgress{TerminalProgress::Error, 30},
                     "A background pane's error takes precedence over the focused pane's progress")) return false;
        TerminalTestAccess::output(*root.first->terminal, "\x1b]9;4;1;30\a");
        SendMessageW(hwnd, SessionUpdate, root.first->terminal->id(), 0);
        if (!require(window.workspace_.tabs()[0].progress == TerminalProgress{TerminalProgress::Normal, 70},
                     "The focused pane wins when two panes have the same progress state")) return false;
        TerminalTestAccess::output(*root.first->terminal, "\x1b]9;4;0\a");
        TerminalTestAccess::output(*root.second->terminal, "\x1b]9;4;0\a");
        SendMessageW(hwnd, SessionUpdate, root.second->terminal->id(), 0);
        window.shortcut(VK_OEM_4, shortcut);
        if (!require(window.focus() == root.first.get(), "Alt+[ selects the previous pane")) return false;
        window.shortcut(VK_OEM_6, shortcut);
        if (!require(window.focus() == root.second.get(), "Alt+] selects the next pane")) return false;
        const auto testUiInvalidation = [&] {
            if (window.scheduler_.pending()) window.finishOutputFrame();
            const auto plus = window.chrome_.plus;
            const POINT inside{plus.left + 2, plus.top + 2};
            window.move(inside);
            window.paneFrame(*root.first);
            window.paneFrame(*root.second);
            const auto before = window.uiCounters_;
            for (int i = 0; i < 100; ++i) window.move({inside.x + i % 4, inside.y});
            const auto redundant = window.uiCounters_.redraws - before.redraws;
            window.move({-1, -1});
            window.paneFrame(*root.first);
            window.paneFrame(*root.second);
            const auto hoverSnapshots = window.uiCounters_.snapshots - before.snapshots;
            if (redundant || hoverSnapshots || window.uiCounters_.redraws != before.redraws + 1) return false;
            TerminalTestAccess::output(*root.second->terminal, "\x1b[H#");
            SendMessageW(hwnd, SessionUpdate, root.second->terminal->id(), 0);
            if (window.scheduler_.pending()) window.finishOutputFrame();
            window.paneFrame(*root.first);
            const auto& refreshed = window.paneFrame(*root.second);
            if (refreshed.rows.empty() || refreshed.rows.front().empty() ||
                refreshed.rows.front().front().text != L"#") return false;
            const auto captures = window.uiCounters_.snapshots - before.snapshots;
            if (const auto path = environment(L"STILL_TEST_UI_METRICS"); !path.empty()) {
                std::ofstream out{std::filesystem::path(path)};
                out << "metric,value\nsame_target_redraws," << redundant << "\nhover_snapshots," << hoverSnapshots
                    << "\none_changed_pane_snapshots," << captures << '\n';
                // Isolate snapshot preparation from Present, shell scheduling and live output.
                std::array<std::unique_ptr<Pane>, 4> panes;
                for (auto& pane : panes) {
                    pane = window.pane({}, Shell::Cmd);
                    if (!pane->terminal->valid() || window.paneFrame(*pane).rows.empty()) return false;
                }
                const auto cycles = [&](bool all) -> ULONG64 {
                    ULONG64 start{}, end{};
                    if (!QueryThreadCycleTime(GetCurrentThread(), &start)) return 0;
                    for (int iteration = 0; iteration < 200; ++iteration) {
                        TerminalTestAccess::output(*panes.front()->terminal, (iteration % 2) != 0 ? "\rA" : "\rB");
                        for (auto& pane : panes) {
                            pane->needsSnapshot = all || pane == panes.front();
                            window.paneFrame(*pane);
                        }
                    }
                    return QueryThreadCycleTime(GetCurrentThread(), &end) ? (end - start) / 200 : 0;
                };
                std::array<ULONG64, 7> full{}, selective{};
                for (size_t i = 0; i < full.size(); ++i) {
                    full[i] = cycles(true);
                    selective[i] = cycles(false);
                }
                std::ranges::sort(full);
                std::ranges::sort(selective);
                out << "all_four_snapshot_cycles," << full[3] << "\nselective_snapshot_cycles," << selective[3] << '\n';
                if (!out || !full[3] || !selective[3]) return false;
            }
            return captures == 1;
        };
        if (!require(testUiInvalidation(), "Same-target moves skip redraws and only changed panes capture frames"))
            return false;
        const auto testPaneNotifications = [&] {
            const auto sendNotice = [&](Pane& pane, std::string_view sequence) {
                TerminalTestAccess::output(*pane.terminal, sequence);
                SendMessageW(hwnd, SessionUpdate, pane.terminal->id(), 0);
            };
            const bool activated = std::exchange(window.activated_, true);
            sendNotice(*root.first, "\x1b]777;notify;Codex;Task complete\a");
            const auto taggedSource = root.first->notificationPending && !root.second->notificationPending &&
                                      hasPendingNotification(root);
            window.updateAccessibility();
            AccessibilitySnapshot snapshot;
            window.readAccessibility(snapshot);
            const auto accessible = std::ranges::any_of(snapshot.items, [](const AccessibleItem& item) {
                return item.kind == AccessibleItem::Pane && item.status == L"Attention requested";
            });
            auto rendered = true;
            const bool savedContrast = window.palette_.highContrast;
            const auto screenshots = environment(L"STILL_TEST_NOTIFICATION_SCREENSHOTS");
            Frame hoveredLink;
            if (!screenshots.empty()) {
                TerminalTestAccess::output(*root.first->terminal,
                    "\x1b[H\x1b[2JCodex CLI\r\n\r\nTask complete. Review src/window.cpp:42.\r\n");
                TerminalTestAccess::output(*root.second->terminal, "\x1b[H\x1b[2JPowerShell\r\n\r\nPS> ");
                hoveredLink = root.first->terminal->frame(POINT{24, 2});
                rendered &= hoveredLink.hoveredLink.has_value();
            }
            for (const bool highContrast : {false, true}) {
                window.palette_ = ChromePalette(window.config_, highContrast);
                RECT client{};
                GetClientRect(hwnd, &client);
                const auto background = window.config_.background;
                if (!window.graphics_.begin(client.right, client.bottom, background)) { rendered = false; break; }
                window.paintHeader(client.right);
                window.paintPane(root, screenshots.empty() ? nullptr : root.first.get(),
                                 screenshots.empty() ? nullptr : &hoveredLink);
                const auto pixels = GraphicsTestAccess::readFrame(window.graphics_);
                if (pixels.size() != static_cast<size_t>(client.right) * client.bottom) { rendered = false; break; }
                const auto dotX = window.paneContent(*root.first).right - window.scale(4) - window.scale(3);
                const auto dotY = root.first->area.top + window.scale(4) + window.scale(3);
                const auto color = GetSysColor(COLOR_HOTLIGHT);
                const auto marker = highContrast ? (uint32_t(GetRValue(color)) << 16) |
                    (uint32_t(GetGValue(color)) << 8) | GetBValue(color) : window.config_.accent;
                rendered &= (pixels[dotY * client.right + dotX] & 0xffffff) == marker;
                if (!screenshots.empty()) {
                    const auto name = highContrast ? L"codex-notification-high-contrast.bmp" : L"codex-notification-dark.bmp";
                    rendered &= saveWindowPreview(std::filesystem::path(screenshots) / name, pixels, client.right, client.bottom);
                }
            }
            window.palette_ = ChromePalette(window.config_, savedContrast);
            window.focusPane(root.first.get());
            const auto cleared = !hasPendingNotification(root);
            sendNotice(*root.second, "\a");
            const auto taggedBell = !root.first->notificationPending && root.second->notificationPending;
            window.focusPane(root.second.get());
            window.activated_ = activated;
            return taggedSource && accessible && rendered && cleared && taggedBell && !hasPendingNotification(root);
        };
        if (!require(testPaneNotifications(), "Codex OSC notifications and bells mark their source pane until it is focused"))
            return false;
        auto paneCenter = [](const Pane& pane) {
            return POINT{(pane.area.left + pane.area.right) / 2, (pane.area.top + pane.area.bottom) / 2};
        };
        auto right = paneCenter(*root.second);
        auto left = paneCenter(*root.first);
        TerminalTestAccess::output(*root.second->terminal, "\x1b[?1002h\x1b[?1006h");
        window.click(right, GHOSTTY_MOUSE_BUTTON_LEFT, false);
        window.click(right, GHOSTTY_MOUSE_BUTTON_RIGHT, false);
        const bool twoButtons = window.input_.gesture().pointerButtons.count() == 2;
        window.release(right, GHOSTTY_MOUSE_BUTTON_LEFT);
        const bool retained = window.input_.gesture().pointerButtons.count() == 1 && window.input_.gesture().pointerButtons.test(GHOSTTY_MOUSE_BUTTON_RIGHT);
        window.release(right, GHOSTTY_MOUSE_BUTTON_RIGHT);
        LPARAM rightClick = MAKELPARAM(right.x, right.y);
        window.inputMessage(WM_RBUTTONDOWN, MK_RBUTTON, rightClick);
        const bool applicationRelease = window.inputMessage(WM_RBUTTONUP, 0, rightClick).has_value();
        TerminalTestAccess::output(*root.second->terminal, "\x1b[?1002l\x1b[?1006l");
        if (!require(twoButtons && retained && canceled(), "Mouse capture retains each pressed application button"))
            return false;
        window.inputMessage(WM_RBUTTONDOWN, MK_RBUTTON, rightClick);
        const bool opensContextMenu = !window.inputMessage(WM_RBUTTONUP, 0, rightClick).has_value();
        if (!require(applicationRelease && opensContextMenu && canceled(),
                     "Right-click requests a context menu when the terminal handles the mouse")) return false;
        ClientToScreen(hwnd, &left);
        ClientToScreen(hwnd, &right);
        window.wheel(left, WHEEL_DELTA / 2);
        window.wheel(right, WHEEL_DELTA / 2);
        if (!require(window.input_.wheelTarget() == root.second->terminal->id() && window.input_.wheelRemainder() == WHEEL_DELTA / 2,
                     "Precision wheel fractions cannot trigger a step in another pane")) return false;
        mouse(WM_LBUTTONDOWN, root.divider);
        if (!require(window.input_.gesture().dividerDrag == &root, "Clicking divider starts pane drag")) return false;
        const auto oldDivider = root.divider.left;
        const auto beforeDrag = window.uiCounters_;
        auto movedDivider = root.divider;
        for (int i = 1; i <= 39; ++i) {
            auto intermediate = root.divider;
            OffsetRect(&intermediate, window.scale(i), 0);
            mouse(WM_MOUSEMOVE, intermediate);
        }
        OffsetRect(&movedDivider, window.scale(40), 0);
        mouse(WM_MOUSEMOVE, movedDivider);
        SendMessageW(hwnd, WM_PAINT, 0, 0);
        const auto dragLayouts = window.uiCounters_.dividerLayouts - beforeDrag.dividerLayouts;
        if (const auto path = environment(L"STILL_TEST_UI_METRICS"); !path.empty())
            std::ofstream(std::filesystem::path(path), std::ios::app) << "layouts_for_40_moves," << dragLayouts << '\n';
        if (!require(root.divider.left > oldDivider && root.first->area.right == root.divider.left &&
                     dragLayouts == 1, "One paint applies the latest split position and both pane bounds")) return false;
        const auto painted = root.divider.left;
        OffsetRect(&movedDivider, -window.scale(25), 0);
        mouse(WM_MOUSEMOVE, movedDivider);
        mouse(WM_LBUTTONUP, movedDivider);
        if (!require(root.divider.left < painted && root.first->area.right == root.divider.left &&
                     !window.dividerPending_, "Release flushes a pending divider move before the next paint")) return false;
        mouse(WM_LBUTTONDOWN, root.divider);
        window.shortcut('W', shortcut);
        mouse(WM_MOUSEMOVE, window.focus()->area);
        if (!require(canceled() && window.focus() == window.workspace_.tabs()[0].root.get() &&
                     window.terminal()->id() == second,
                     "Closing split cancels divider drag and restores focus to the surviving pane")) return false;

        window.shortcut('D', shifted);
        if (!require(window.workspace_.tabs()[0].root->second && window.workspace_.tabs()[0].root->stacked,
                     "Alt+Shift+D splits down")) return false;
        window.shortcut('W', shortcut);

        const auto testClickImage = [&] {
            auto* pane = window.focus();
            auto& terminal = *pane->terminal;
            TerminalTestAccess::output(terminal,
                "\x1b[?1049h\x1b[H\x1b_Ga=T,f=32,s=2,v=1,c=4,r=2,q=2;/wAA/wD/AP8=\x1b\\");
            const auto& frame = terminal.frame();
            const auto scrollPosition = frame.scrollbar.offset;
            const POINT point{pane->area.left + window.padding() + 1, pane->area.top + window.padding() + 1};
            if (frame.images().empty() || !window.imageAt(*pane, point)) return false;
            const auto click = [&] {
                window.click(point, GHOSTTY_MOUSE_BUTTON_LEFT, false);
                window.release(point, GHOSTTY_MOUSE_BUTTON_LEFT);
            };
            if (!require(testImageViewerDialog(hwnd, L"2 × 1", click), "Open the full raster with a normal click") ||
                window.focus() != pane ||
                terminal.frame().scrollbar.offset != scrollPosition) return false;
            TerminalTestAccess::output(terminal, "\x1b[?1002h\x1b[?1006h");
            window.click(point, GHOSTTY_MOUSE_BUTTON_LEFT, false);
            const bool appOwnsClick = window.input_.gesture().pointerButtons.test(GHOSTTY_MOUSE_BUTTON_LEFT) &&
                                      !window.input_.gesture().pressedImage;
            window.release(point, GHOSTTY_MOUSE_BUTTON_LEFT);
            BYTE keyboard[256]{}, modKeys[256]{};
            if (!GetKeyboardState(keyboard)) return false;
            std::copy(std::begin(keyboard), std::end(keyboard), modKeys);
            modKeys[VK_MENU] = modKeys[VK_LMENU] = 0x80;
            modKeys[VK_RMENU] = modKeys[VK_CONTROL] = modKeys[VK_SHIFT] = 0;
            const auto style = std::exchange(window.config_.shortcutStyle, still::builtinKeymap(L"mac"));
            const bool modified = SetKeyboardState(modKeys) && testImageViewerDialog(hwnd, L"2 × 1", click);
            const bool restored = SetKeyboardState(keyboard) != FALSE;
            window.config_.shortcutStyle = style;
            TerminalTestAccess::output(terminal, "\x1b[?1002l\x1b[?1006l\x1b[?1049l");
            return require(appOwnsClick, "Application mouse reporting must intercept an unmodified click") &&
                   require(modified, "Alt-click must open the image during application mouse reporting") &&
                   require(restored, "Restore keyboard modifiers after the image viewer test");
        };
        if (!require(testClickImage(), "Clicking a Kitty placement opens its full stored raster and honors application mouse capture"))
            return false;
        const auto testOriginalImageFile = [&] {
            const auto file = std::filesystem::current_path() / (L"still image fixture " + std::to_wstring(GetCurrentProcessId()) + L".bmp");
            struct Cleanup {
                const std::filesystem::path& file;
                ~Cleanup() { std::error_code error; std::filesystem::remove(file, error); }
            } cleanup{file};
            constexpr int width = 1600, height = 900;
            const std::vector<uint32_t> pixels(width * height, 0xff386eb4);
            if (!saveWindowPreview(file, pixels, width, height)) return false;
            const auto open = [&](const std::wstring& path) { window.openTerminalLink(path, *window.terminal()); };
            if (!testImageViewerDialog(hwnd, L"1600 × 900", [&] { open(file.wstring()); })) return false;
            const auto missing = file.wstring() + L"-missing.png";
            if (!testImageViewerDialog(hwnd, L"Image could not be opened.", [&] { open(missing); })) return false;
            const auto previewFile = environment(L"STILL_TEST_IMAGE_VIEWER_PREVIEW_FILE");
            const auto preview = environment(L"STILL_TEST_IMAGE_VIEWER_SCREENSHOT");
            if (previewFile.empty() || preview.empty()) return true;
            const bool dark = testImageViewerDialog(hwnd, L"", [&] { open(previewFile); }, preview);
            const bool savedContrast = std::exchange(window.palette_.highContrast, true);
            auto contrastPath = std::filesystem::path(preview);
            contrastPath.replace_filename(contrastPath.stem().wstring() + L"-high-contrast.bmp");
            const bool contrast = testImageViewerDialog(hwnd, L"", [&] { open(previewFile); }, contrastPath.wstring());
            window.palette_ = ChromePalette(window.config_, savedContrast);
            return dark && contrast;
        };
        if (!require(testOriginalImageFile(), "A local image link opens the original pixels in the Still viewer")) return false;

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
        if (!require(canceled() && window.terminal()->frame().rows.at(4).at(4).background != background,
                     "Dragging across cells still highlights the selection")) return false;

        TerminalTestAccess::output(*window.terminal(), "\x1b[5;5Hhttps://example.test\x1b[?1000h");
        const auto startsLink = [&](const still::Keymap& style, int control = 0, int shift = 0, int alt = 0) {
            BYTE mouseKeys[256]{};
            if (control) mouseKeys[VK_CONTROL] = mouseKeys[control] = 0x80;
            if (shift) mouseKeys[VK_SHIFT] = mouseKeys[shift] = 0x80;
            if (alt) mouseKeys[VK_MENU] = mouseKeys[alt] = 0x80;
            window.config_.shortcutStyle = style;
            SetKeyboardState(mouseKeys);
            mouse(WM_LBUTTONDOWN, cell);
            const bool pressed = window.input_.gesture().pressedLink == L"https://example.test" &&
                                 window.input_.gesture().pointerButtons.none();
            mouse(WM_MOUSEMOVE, end);
            mouse(WM_LBUTTONUP, end);
            SetKeyboardState(originalKeys);
            return pressed;
        };
        const bool linkPresets = startsLink(still::builtinKeymap(L"mac"), 0, 0, VK_LMENU) &&
                                 !startsLink(still::builtinKeymap(L"mac"), 0, 0, VK_RMENU) &&
                                 startsLink(still::builtinKeymap(L"windows"), VK_LCONTROL) &&
                                 !startsLink(still::builtinKeymap(L"tui"), VK_LCONTROL) &&
                                 startsLink(still::builtinKeymap(L"tui"), VK_LCONTROL, VK_LSHIFT);
        TerminalTestAccess::output(*window.terminal(), "\x1b[?1000l");
        window.config_.shortcutStyle = still::builtinKeymap(L"mac");
        if (!require(linkPresets && window.input_.gesture().pressedLink.empty() && canceled(),
                     "Only the preset link chord overrides mouse reporting and dragging cancels the link")) return false;

        ShowWindow(hwnd, SW_SHOWNORMAL);
        SetFocus(hwnd);
        window.config_.shortcutStyle = still::builtinKeymap(L"windows");
        mouse(WM_MOUSEMOVE, cell);
        BYTE hoverKeys[256]{};
        hoverKeys[VK_CONTROL] = hoverKeys[VK_LCONTROL] = 0x80;
        ValidateRect(hwnd, nullptr);
        const bool pressed = SetKeyboardState(hoverKeys) != FALSE;
        window.pretranslate(MSG{hwnd, WM_KEYDOWN, VK_CONTROL});
        const auto hover = window.linkHoverCell(*window.focus());
        const bool highlighted = hover && window.terminal()->frame(hover).hoveredLink && GetUpdateRect(hwnd, nullptr, FALSE);
        ValidateRect(hwnd, nullptr);
        hoverKeys[VK_CONTROL] = hoverKeys[VK_LCONTROL] = 0;
        const bool released = SetKeyboardState(hoverKeys) != FALSE;
        window.pretranslate(MSG{hwnd, WM_KEYUP, VK_CONTROL});
        const bool cleared = !window.linkHoverCell(*window.focus()) && GetUpdateRect(hwnd, nullptr, FALSE);
        SetKeyboardState(originalKeys);
        window.config_.shortcutStyle = still::builtinKeymap(L"mac");
        if (!require(pressed && highlighted && released && cleared,
                     "Pressing and releasing the link modifier repaints under a stationary pointer")) return false;
        window.terminal()->select(4 * window.graphics_.cellWidth(), 4 * window.graphics_.cellHeight(), true, true);
        SendMessageW(hwnd, WM_CONTEXTMENU, reinterpret_cast<WPARAM>(hwnd), -1);
        auto* context = window.popup_.get();
        const PopupMenu shellStyle(window.dpi_, window.config_, ShellChosen);
        for (const bool contrast : {false, true}) {
            PopupMenu history(window.dpi_, ChromePalette(window.config_, contrast), 0);
            history.history = true;
            history.commands = {L"git status", L"echo Still", L"git log"};
            history.query = L"STILL";
            history.filterHistory();
            if (!require(history.items.size() == 2 && history.items[1].command == 101 &&
                         history.items[1].label == L"echo Still", "History filtering preserves the original index")) return false;
            history.query = L"unmatched";
            history.filterHistory();
            if (!require(history.items.size() == 2 && !history.items[1].enabled,
                         "An empty history result cannot insert a command")) return false;
        }
        if (!context || !context->window || !context->list || context->items.size() < 8)
            return require(false, "The terminal context menu offers editing and export actions");
        if (!require(context->commandMessage == TerminalMenuChosen && context->surface == shellStyle.surface &&
                     context->highlight == shellStyle.highlight && context->edge == shellStyle.edge &&
                     context->items[1].enabled,
                     "The terminal context menu shares the shell menu palette and enables Copy for selected text")) return false;
        SendMessageW(context->list, WM_KEYDOWN, VK_ESCAPE, 0);
        window.terminal()->select(4 * window.graphics_.cellWidth(), 4 * window.graphics_.cellHeight(), true);
        SendMessageW(hwnd, WM_CONTEXTMENU, reinterpret_cast<WPARAM>(hwnd), -1);
        context = window.popup_.get();
        if (!context || !context->window || !context->list || context->items.size() < 8)
            return require(false, "The terminal context menu reopens after the selection is cleared");
        if (!require(!context->items[1].enabled,
                     "The context menu disables Copy without a selection")) return false;
        SendMessageW(context->list, LB_SETCURSEL, 1, 0);
        SendMessageW(context->list, WM_KEYDOWN, VK_RETURN, 0);
        if (!require(context->window, "Activating the disabled Copy entry leaves the context menu open")) return false;
        const auto clear = std::ranges::find(context->items, static_cast<WPARAM>(ShortcutAction::ClearScreen),
                                             &PopupMenu::Item::command);
        if (!require(clear != context->items.end(), "The menu contains Clear Screen")) return false;
        SendMessageW(context->list, LB_SETCURSEL, clear - context->items.begin(), 0);
        SendMessageW(context->list, WM_KEYDOWN, VK_RETURN, 0);
        MSG menuChoice{};
        if (!require(!context->window && GetFocus() == hwnd &&
                     PeekMessageW(&menuChoice, hwnd, TerminalMenuChosen, TerminalMenuChosen, PM_REMOVE) &&
                     menuChoice.wParam == static_cast<WPARAM>(ShortcutAction::ClearScreen) &&
                     menuChoice.lParam == context->ticket && context->session == window.terminal()->id(),
                     "Selecting a menu action restores terminal focus and targets the session that opened it")) return false;
        window.toggleSearch(true);
        RECT edit{};
        GetWindowRect(window.searchBar_.input(), &edit);
        MapWindowPoints(nullptr, hwnd, reinterpret_cast<POINT*>(&edit), 2);
        const auto searchColors = [&] {
            const auto savedContrast = window.palette_.highContrast;
            const auto dc = CreateCompatibleDC(nullptr);
            if (!dc) return false;
            bool matches = true;
            for (bool contrast : {false, true}) {
                window.palette_ = ChromePalette(window.config_, contrast);
                const auto brush = SendMessageW(hwnd, WM_CTLCOLOREDIT, reinterpret_cast<WPARAM>(dc),
                                                reinterpret_cast<LPARAM>(window.searchBar_.input()));
                const ChromePalette palette(window.config_, contrast);
                const auto background = winColor(palette.editor(true, false, GetFocus() == window.searchBar_.input()).fill);
                const auto foreground = winColor(palette.ink);
                matches &= brush == reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH)) &&
                           GetDCBrushColor(dc) == background && GetBkColor(dc) == background &&
                           GetTextColor(dc) == foreground;
            }
            window.palette_ = ChromePalette(window.config_, savedContrast);
            DeleteDC(dc);
            return matches;
        };
        if (!require(window.searching() && window.searchBar_.font() && searchColors() &&
                     !(GetWindowLongPtrW(window.searchBar_.input(), GWL_EXSTYLE) & WS_EX_CLIENTEDGE) &&
                     edit.left > window.searchBar_.field().left && edit.top > window.searchBar_.field().top &&
                     edit.right < window.searchBar_.field().right && edit.bottom < window.searchBar_.field().bottom &&
                     (GetWindowLongPtrW(window.searchBar_.next(), GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW &&
                     (GetWindowLongPtrW(window.searchBar_.closeButton(), GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW,
                     "Search uses an inset native editor and styled buttons")) return false;
        SendMessageW(window.searchBar_.input(), WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"search query"));
        if (!require(testEditMenu(window.searchBar_.input(), false),
                     "Search uses the edit menu and restores focus after Select all")) return false;
        SendMessageW(window.searchBar_.next(), BM_CLICK, 0, 0);
        if (!require(!window.searchBar_.status().empty(), "Find displays a search result or progress")) return false;
        const MSG escapeSearch{window.searchBar_.input(), WM_KEYDOWN, VK_ESCAPE, 1};
        if (!require(window.pretranslate(escapeSearch) && !window.searching() && window.searchBar_.status().empty(),
                     "Escape closes search and clears its status")) return false;
        window.toggleSearch(true);
        const MSG closeSearch{window.searchBar_.closeButton(), WM_KEYDOWN, VK_RETURN, 1};
        if (!require(window.searching() && GetWindowTextLengthW(window.searchBar_.input()) == 12 &&
                     window.pretranslate(closeSearch) && !window.searching(),
                     "Search keeps its query when reopened and Close responds to Enter")) return false;

        const auto repaint = [&] {
            window.recovery_.expire();
            InvalidateRect(hwnd, nullptr, FALSE);
            UpdateWindow(hwnd);
        };
        window.graphicsReady_ = false;
        GraphicsTestAccess::failInitialize(window.graphics_);
        repaint();
        if (!require(!window.recovery_.preferSoftware() && window.recovery_.waiting(GetTickCount64()),
                     "Graphics initialization failure schedules recovery")) return false;
        GraphicsTestAccess::failBegin(window.graphics_);
        repaint();
        GraphicsTestAccess::failPresent(window.graphics_);
        repaint();
        if (!require(window.recovery_.preferSoftware(),
                     "A successful Begin does not clear earlier failures when Present fails")) return false;
        repaint();
        if (!require(!window.recovery_.preferSoftware() && window.graphics_.software(),
                     "Recovery presents through WARP and resets the failure count")) return false;
        if (!require(testScrollRendering(window.graphics_), "WARP scroll reuse and redraw match direct pixels"))
            return false;
        auto* session = window.terminal();
        const auto originalSize = TerminalTestAccess::requestedSize(*session);
        SendMessageW(hwnd, WM_ENTERSIZEMOVE, 0, 0);
        SetWindowPos(hwnd, nullptr, 0, 0, 640, 400, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        const bool preservedDuringDrag = TerminalTestAccess::requestedSize(*session) == originalSize;
        SendMessageW(hwnd, WM_EXITSIZEMOVE, 0, 0);
        if (!require(preservedDuringDrag && TerminalTestAccess::requestedSize(*session) != originalSize,
                     "A window drag sends only its final grid to ConPTY")) return false;

        for (int round = 0; round < 3; ++round) {
            ShowWindow(hwnd, SW_MAXIMIZE);
            if (!require(IsZoomed(hwnd), "Maximize the real window")) return false;
            MONITORINFO monitor{};
            monitor.cbSize = sizeof(monitor);
            WINDOWINFO bounds{};
            bounds.cbSize = sizeof(bounds);
            if (!require(GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor) &&
                         GetWindowInfo(hwnd, &bounds) && EqualRect(&bounds.rcWindow, &monitor.rcWork) &&
                         EqualRect(&bounds.rcClient, &monitor.rcWork),
                         "The maximized window fills the monitor work area and leaves the taskbar visible")) return false;
            const auto maximized = TerminalTestAccess::requestedSize(*session);
            ShowWindow(hwnd, SW_MINIMIZE);
            SendMessageW(hwnd, WM_TIMER, StartupTimer, 0);
            if (!require(IsIconic(hwnd) && TerminalTestAccess::requestedSize(*session) == maximized,
                         "Minimize and relayout preserve the last nonzero terminal grid")) return false;
            ShowWindow(hwnd, SW_RESTORE);
            if (IsZoomed(hwnd)) ShowWindow(hwnd, SW_RESTORE);
            UpdateWindow(hwnd);
            if (!require(!IsIconic(hwnd) && window.terminal() == session && !session->finished(),
                         "Restoring the window keeps the original session alive")) return false;
        }
        const auto restoredGrid = TerminalTestAccess::requestedSize(*session);
        const auto deadline = GetTickCount64() + 3000;
        do {
            const auto& rows = session->frame().rows;
            if (rows.size() == restoredGrid.rows && !rows.empty() && rows.front().size() == restoredGrid.columns)
                return true;
            Sleep(10);
        } while (GetTickCount64() < deadline);
        return require(false, "The restored session publishes a frame at the final grid size");
    };

    const bool passed = tests();
    if (configReload) settingsStage("Close the primary window and retire sessions");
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
    if (configReload) settingsStage("Finish window checks");
    return passed && closed ? 0 : 1;
}
