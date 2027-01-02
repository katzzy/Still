#include "window_layout.h"

namespace still {
int HeaderLayout::captionAt(POINT point) const {
    for (int i = 0; i < static_cast<int>(caption.size()); ++i)
        if (PtInRect(&caption[i], point)) return i;
    return -1;
}

bool HeaderLayout::containsTabControl(POINT point) const {
    return PtInRect(&plus, point) || PtInRect(&shellMenu, point) || PtInRect(&previous, point) ||
           PtInRect(&next, point) || std::any_of(tabs.begin(), tabs.end(), [&](const TabBounds& tab) {
               return PtInRect(&tab.hit, point);
           });
}

HeaderLayout layoutHeader(int width, UINT dpi, size_t count, size_t active, size_t offset, int labelWidth) {
    const auto scale = [dpi](int dip) { return pixels(dip, dpi); };
    HeaderLayout result;
    result.tabs.resize(count);
    const int captionWidth = scale(ChromeMetrics::captionButton), reserve = captionWidth * 3;
    for (int i = 0; i < 3; ++i)
        result.caption[i] = sizeRect(width - reserve + i * captionWidth, 0, captionWidth, scale(ChromeMetrics::captionHeight));
    const bool multiple = count > 1;
    const int end = std::max(scale(54), width - reserve - scale(multiple ? 72 : 24));
    int tabWidth = std::clamp(labelWidth + scale(68), scale(120), scale(200)), x = scale(ChromeMetrics::tabInset);
    const int button = scale(ChromeMetrics::tabHeight + 24);
    const bool overflow = multiple && static_cast<int>(count) * scale(108) > end - x - button;
    size_t capacity = count;
    if (overflow) {
        result.previous = sizeRect(x, scale(4), scale(20), scale(ChromeMetrics::tabHeight));
        x += scale(24);
        result.next = sizeRect(end - button - scale(22), scale(4), scale(20), scale(ChromeMetrics::tabHeight));
        const int available = end - button - scale(22) - x;
        capacity = std::min(count, static_cast<size_t>(std::max(1, available / scale(108))));
        if (active < offset) offset = active;
        if (active >= offset + capacity) offset = active - capacity + 1;
        result.offset = std::min(offset, count - capacity);
        tabWidth = std::clamp(available / static_cast<int>(capacity), scale(45), tabWidth);
    } else if (multiple) {
        tabWidth = std::min(tabWidth, (end - x - button) / static_cast<int>(count));
    } else if (count == 1) {
        const int preferred = std::clamp(labelWidth + scale(44), scale(104), scale(244));
        tabWidth = std::clamp(end - x - button, scale(45), preferred);
    }
    for (size_t i = result.offset; i < result.offset + capacity; ++i) {
        auto& tab = result.tabs[i];
        tab.hit = sizeRect(x, scale(4), tabWidth - scale(ChromeMetrics::unit), scale(ChromeMetrics::tabHeight));
        if (multiple) tab.close = sizeRect(tab.hit.right - scale(28), tab.hit.top + scale(4), scale(24), scale(24));
        x += tabWidth;
    }
    result.plus = sizeRect(overflow ? end - button : x + scale(4), scale(4), scale(ChromeMetrics::tabHeight), scale(ChromeMetrics::tabHeight));
    result.shellMenu = sizeRect(result.plus.right, result.plus.top, scale(20), scale(ChromeMetrics::tabHeight));
    return result;
}

RECT paneIndicator(RECT area, RECT content, UINT dpi, int padding) {
    const int thickness = pixels(ChromeMetrics::indicator, dpi);
    if (padding >= thickness) return {area.left, area.top, area.right, std::min(area.bottom, area.top + thickness)};
    // With no room above the grid, use the outer edge of the scrollbar gutter.
    return {std::max(content.right, area.right - thickness), area.top, area.right, area.bottom};
}

SplitLayout layoutSplit(RECT area, UINT dpi, bool stacked, double ratio) {
    const int width = area.right - area.left, height = area.bottom - area.top;
    const int gap = pixels(ChromeMetrics::splitGap, dpi);
    const int extent = std::max(0, (stacked ? height : width) - gap);
    const int minimum = std::min(extent / 2, pixels(54, dpi));
    const int first = std::clamp(static_cast<int>(extent * ratio), minimum, extent - minimum);
    if (stacked) return {sizeRect(area.left, area.top, width, first),
                         sizeRect(area.left, area.top + first, width, gap),
                         sizeRect(area.left, area.top + first + gap, width, extent - first)};
    return {sizeRect(area.left, area.top, first, height),
            sizeRect(area.left + first, area.top, gap, height),
            sizeRect(area.left + first + gap, area.top, extent - first, height)};
}
}
