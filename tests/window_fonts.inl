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
