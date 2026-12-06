#pragma once

#include <windows.h>
#include <d2d1.h>
#include <algorithm>
#include <array>
#include <vector>

namespace still {
inline constexpr int CaptionHit[] = {HTMINBUTTON, HTMAXBUTTON, HTCLOSE};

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
SplitLayout layoutSplit(RECT area, UINT dpi, bool stacked, double ratio);
}
