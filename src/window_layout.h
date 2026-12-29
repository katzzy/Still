#pragma once

#include <windows.h>
#include <d2d1.h>
#include <algorithm>
#include <array>
#include <vector>

namespace still {
struct ChromeMetrics {
    static constexpr int captionHeight = 34, captionButton = 41, glyphRadius = 4, restoreOffset = 2;
    static constexpr int tabHeight = 26, tabInset = 9, splitGap = 5;
    static constexpr int gap = 8, margin = 12, inset = 16, compactHeight = 28;
    static constexpr int fieldRadius = 4, panelRadius = 6, indicator = 2;
};

inline constexpr int CaptionHit[] = {HTMINBUTTON, HTMAXBUTTON, HTCLOSE};

// Both renderers use inclusive pixel coordinates. Each backend handles its own endpoint convention.
template<class Line, class Outline>
void drawCaptionGlyph(int hit, bool maximized, int x, int y, int radius, int offset, Line line, Outline outline) {
    const int left = x - radius, right = x + radius, top = y - radius, bottom = y + radius;
    if (hit == HTCLOSE) {
        line(left, top, right, bottom);
        line(right, top, left, bottom);
    } else if (hit == HTMINBUTTON) {
        line(left, y, right, y);
    } else if (hit == HTMAXBUTTON) {
        if (maximized) {
            line(left + offset, top, left + offset, top - offset);
            line(left + offset, top - offset, right + offset, top - offset);
            line(right + offset, top - offset, right + offset, bottom - offset);
            line(right + offset, bottom - offset, right, bottom - offset);
        }
        outline(left, top, right, bottom);
    }
}

inline RECT sizeRect(int x, int y, int width, int height) {
    return {x, y, x + std::max(0, width), y + std::max(0, height)};
}

inline D2D1_RECT_F bounds(RECT rect) {
    return {static_cast<float>(rect.left), static_cast<float>(rect.top),
            static_cast<float>(rect.right), static_cast<float>(rect.bottom)};
}

struct TabBounds { RECT hit{}, close{}; };

struct HeaderLayout {
    std::array<RECT, 3> caption{};
    std::vector<TabBounds> tabs;
    RECT plus{}, shellMenu{}, previous{}, next{};
    size_t offset = 0;

    int captionAt(POINT point) const;
    bool containsTabControl(POINT point) const;
};

struct SplitLayout { RECT first, divider, second; };

HeaderLayout layoutHeader(int width, UINT dpi, size_t count, size_t active, size_t offset, int labelWidth);
RECT paneIndicator(RECT area, RECT content, UINT dpi, int padding);
SplitLayout layoutSplit(RECT area, UINT dpi, bool stacked, double ratio);
}
