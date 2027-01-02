#pragma once

#include "graphics.h"
#include "window_chrome.h"
#include "window_layout.h"

namespace still {
class SettingsPreview {
public:
    const Config& style() const { return previewStyle; }
    void invalidate() { previewDirty = true; }

    bool prepare(Config draft, UINT dpi) {
        const ConfigDiff changes(previewStyle, draft);
        const bool fontChanged = !previewText || previewDpi != dpi || changes.typography;
        if (!fontChanged && !changes.layout && !changes.colors && previewStyle.themeId == draft.themeId) return false;
        if (fontChanged) {
            Graphics prepared;
            const bool ready = prepared.prepareFont(draft, dpi, true);
            if (ready) previewText = prepared.previewLayout(L"PS>  x => y   x != y");
        }
        previewStyle = std::move(draft);
        previewDpi = dpi;
        previewDirty = true;
        return true;
    }

    void draw(HWND window, bool highContrast, HDC target, const RECT& rect) {
        const SIZE size{rect.right - rect.left, rect.bottom - rect.top};
        if (size.cx <= 0 || size.cy <= 0) return;
        if (const auto dc = buffer_.prepare(target, size.cx, size.cy)) {
            if (previewDirty || previewSize.cx != size.cx || previewSize.cy != size.cy) {
                drawSurface(window, highContrast, dc, {0, 0, size.cx, size.cy});
                previewSize = size;
                previewDirty = false;
            }
            if (BitBlt(target, rect.left, rect.top, size.cx, size.cy, dc, 0, 0, SRCCOPY)) return;
        }
        drawSurface(window, highContrast, target, rect);
    }

private:
    Config previewStyle;
    ChromeBuffer buffer_;
    UINT previewDpi = 96;
    Graphics previewGraphics;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> previewText;
    SIZE previewSize{};
    bool previewDirty = true;

    void drawSurface(HWND window, bool highContrast, HDC dc, const RECT& rect) {
        const auto scale = [&](int value) { return pixels(value, previewDpi); };
        const ChromePalette colors(previewStyle, highContrast);
        const auto saved = SaveDC(dc);
        if (!saved) return;
        const auto fill = [&](RECT area, uint32_t color) {
            SetDCBrushColor(dc, winColor(color));
            FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        };
        const auto label = [&](const wchar_t* text, RECT area, uint32_t color) {
            SetTextColor(dc, winColor(color));
            DrawTextW(dc, text, -1, &area, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        };
        SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(window, WM_GETFONT, 0, 0)));
        SetBkMode(dc, TRANSPARENT);
        const int width = rect.right - rect.left, height = rect.bottom - rect.top;
        const int margin = std::min(scale(ChromeMetrics::margin), height / 6);
        const int gap = std::max(1, margin / 3);
        const int top = rect.top + std::min(scale(ChromeMetrics::tabHeight), height / 3);
        const int bottom = rect.bottom - 2 * margin - gap;
        const int split = rect.left + width * 3 / 5;
        const auto background = highContrast ? colors.window : previewStyle.background;
        const auto foreground = highContrast ? colors.ink : previewStyle.foreground;
        fill(rect, background);
        fill({rect.left, rect.top, rect.right, top}, colors.window);
        const int tab = std::min(width / 3, scale(96));
        RECT active{rect.left + gap, rect.top + gap, rect.left + tab, top - 1};
        const auto selected = colors.tab(true, false);
        fill(active, selected.fill);
        label(L"Terminal", active, selected.ink);
        fill({active.left, top - scale(ChromeMetrics::indicator), active.right, top}, colors.focus);
        label(L"Shell", {active.right, rect.top, active.right + tab, top}, colors.tab(false, false).ink);
        label(L"+", {rect.right - 2 * margin, rect.top, rect.right, top}, colors.ink);
        fill({rect.left, top, rect.right, top + 1}, colors.edge);
        fill({split, top + 1, split + gap, bottom}, colors.divider);
        const RECT pane{split + gap, top + 1, rect.right, bottom};
        RECT content = pane;
        content.right -= scale(ChromeMetrics::indicator);
        fill(paneIndicator(pane, content, previewDpi, scale(previewStyle.padding)), colors.activePane);
        const RECT textArea{rect.left, top + 1, split, bottom};
        previewGraphics.drawPreview(dc, textArea, scale(previewStyle.padding), background, foreground, previewText.Get());
        const int center = (top + bottom) / 2;
        const int half = std::min(margin, std::max(1, (bottom - top) / 3));
        const int middle = split + (rect.right - split) / 2;
        const RECT selection{split + 2 * gap, center - half, middle, center + half};
        const RECT cursor{middle + gap, center - half, rect.right - gap, center + half};
        fill(selection, highContrast ? colors.selected : previewStyle.selectionBackground);
        label(L"Selected", selection, highContrast ? colors.selectedInk : previewStyle.selectionForeground);
        fill(cursor, highContrast ? colors.ink : previewStyle.cursor);
        label(L"Cursor", cursor, highContrast ? colors.window : previewStyle.cursorText);
        const int left = rect.left + margin, right = rect.right - margin;
        for (int index = 0; index < 16; ++index) {
            const RECT tile{left + (right - left) * index / 16, rect.bottom - 2 * margin,
                            left + (right - left) * (index + 1) / 16 - 1, rect.bottom - margin};
            fill(tile, highContrast ? (index < 8 ? colors.ink : colors.focus) : previewStyle.ansi[index]);
        }
        RestoreDC(dc, saved);
    }
};
}
