#pragma once

#include <windows.h>

namespace still {
inline int pixels(int dip, UINT dpi) { return MulDiv(dip, dpi, USER_DEFAULT_SCREEN_DPI); }

struct ChromeMetrics {
    static constexpr wchar_t textFace[] = L"Segoe UI Variable Text";
    static constexpr wchar_t iconFace[] = L"Segoe Fluent Icons";
    static constexpr int textSize = 14, unit = 4, focusDurationMs = 160;
    static constexpr int captionHeight = 10 * unit, captionButton = 12 * unit, glyphRadius = 4, restoreOffset = 2;
    static constexpr int tabHeight = 8 * unit, tabInset = 2 * unit, splitGap = 5;
    static constexpr int gap = 8, margin = 12, inset = 16, compactHeight = 8 * unit;
    static constexpr int fieldRadius = unit, panelRadius = 2 * unit, indicator = 2;
};
}
