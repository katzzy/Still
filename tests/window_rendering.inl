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
