#include "window.h"

#include <commctrl.h>
#include <windowsx.h>
#include <algorithm>

namespace still {
namespace {
struct EditStyle {
    explicit EditStyle(const ChromePalette& palette) : palette(palette) {}
    ~EditStyle() { if (caret) DeleteObject(caret); }

    const ChromePalette& palette;
    std::wstring cue;
    std::shared_ptr<PopupMenu> menu;
    HBITMAP caret = nullptr;
    COLORREF caretMask = CLR_INVALID;
};

HBRUSH editBrush(HWND edit, HDC dc) {
    const auto message = GetWindowLongPtrW(edit, GWL_STYLE) & ES_READONLY ? WM_CTLCOLORSTATIC : WM_CTLCOLOREDIT;
    return reinterpret_cast<HBRUSH>(SendMessageW(GetParent(edit), message, reinterpret_cast<WPARAM>(dc),
                                                  reinterpret_cast<LPARAM>(edit)));
}

// EDIT still owns the insertion position, IME, accessibility and blink timing.
// Supply an XOR bitmap so the visible caret uses the accent on the current fill.
void updateCaret(HWND edit, EditStyle& style, bool force) {
    if (GetFocus() != edit) return;
    GUITHREADINFO info{sizeof(info)};
    if (!GetGUIThreadInfo(GetCurrentThreadId(), &info) || info.hwndCaret != edit) return;
    const auto dc = GetDC(edit);
    if (!dc) return;
    editBrush(edit, dc);
    const auto mask = GetBkColor(dc) ^ winColor(style.palette.highContrast ? style.palette.ink : style.palette.focus);
    const int width = std::max<LONG>(info.rcCaret.right - info.rcCaret.left, MulDiv(2, GetDpiForWindow(edit), 96));
    const int height = info.rcCaret.bottom - info.rcCaret.top;
    if (height > 0 && (force || mask != style.caretMask)) {
        const auto bitmap = CreateCompatibleBitmap(dc, width, height);
        const auto memory = CreateCompatibleDC(dc);
        if (bitmap && memory) {
            const auto old = SelectObject(memory, bitmap);
            const RECT rect{0, 0, width, height};
            SetDCBrushColor(memory, mask);
            FillRect(memory, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            SelectObject(memory, old);
            if (CreateCaret(edit, bitmap, width, height)) {
                if (style.caret) DeleteObject(style.caret);
                style.caret = bitmap;
                style.caretMask = mask;
                SetCaretPos(info.rcCaret.left, info.rcCaret.top);
                ShowCaret(edit);
            }
        }
        if (memory) DeleteDC(memory);
        if (bitmap && bitmap != style.caret) DeleteObject(bitmap);
    }
    ReleaseDC(edit, dc);
}

void drawCue(HWND edit, HDC dc, const EditStyle& style) {
    const auto saved = SaveDC(dc);
    RECT area{};
    GetClientRect(edit, &area);
    FillRect(dc, &area, editBrush(edit, dc));
    SendMessageW(edit, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&area));
    SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(edit, WM_GETFONT, 0, 0)));
    SetTextColor(dc, winColor(IsWindowEnabled(edit) ? style.palette.muted : style.palette.disabled));
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, style.cue.c_str(), -1, &area, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    RestoreDC(dc, saved);
}

// ClearType blends each channel separately. Preserve its coverage when replacing
// the selection colors, including antialiased edges, without tinting unselected text.
void tintSelection(HWND edit, HDC dc, uint32_t* pixels, int width, int height, const ChromePalette& palette) {
    const uint32_t background = winColor(GetSysColor(COLOR_HIGHLIGHT));
    const uint32_t text = winColor(GetSysColor(COLOR_HIGHLIGHTTEXT));
    RECT format{};
    SendMessageW(edit, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&format));
    const auto font = reinterpret_cast<HFONT>(SendMessageW(edit, WM_GETFONT, 0, 0));
    const auto previous = font ? SelectObject(dc, font) : nullptr;
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc, &metrics);
    if (previous) SelectObject(dc, previous);
    if (metrics.tmHeight <= 0) return;
    const auto channel = [](uint32_t color, int shift) { return static_cast<int>((color >> shift) & 255); };
    int strongest = 0;
    for (int shift : {8, 16}) {
        if (std::abs(channel(text, shift) - channel(background, shift)) >
            std::abs(channel(text, strongest) - channel(background, strongest))) strongest = shift;
    }
    if (text == background) return;
    for (int top = std::max(0L, format.top); top < height; top += metrics.tmHeight) {
        const int bottom = std::min<int>(height, top + metrics.tmHeight);
        for (int x = 0; x < width; ++x) {
            int y = top;
            while (y < bottom && (pixels[y * width + x] & 0xffffff) != background) ++y;
            if (y == bottom) continue;
            for (y = top; y < bottom; ++y) {
                auto& pixel = pixels[y * width + x];
                if ((pixel & 0xffffff) == background) {
                    pixel = palette.editSelection;
                    continue;
                }
                uint32_t result = 0;
                for (int shift : {0, 8, 16}) {
                    const int source = channel(text, shift) == channel(background, shift) ? strongest : shift;
                    const int base = channel(background, source);
                    const int fill = channel(palette.editSelection, shift);
                    const int ink = channel(palette.editSelectionInk, shift);
                    const int value = fill + (ink - fill) * (channel(pixel, source) - base) /
                                             (channel(text, source) - base);
                    result |= static_cast<uint32_t>(std::clamp(value, 0, 255)) << shift;
                }
                pixel = result;
            }
        }
    }
}

// Ask EDIT to lay out the visible text once, including wrapped lines and bidi runs.
// Recolor the selected runs in memory before any system highlight reaches the screen.
bool drawSelection(HWND edit, HDC dc, const ChromePalette& palette) {
    RECT client{};
    GetClientRect(edit, &client);
    if (IsRectEmpty(&client)) return false;
    const auto memory = CreateCompatibleDC(dc);
    if (!memory) return false;
    const BITMAPINFO info{{sizeof(BITMAPINFOHEADER), client.right, -client.bottom, 1, 32, BI_RGB}};
    void* bits = nullptr;
    const auto bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bitmap) {
        const auto previous = SelectObject(memory, bitmap);
        FillRect(memory, &client, editBrush(edit, memory));
        DefSubclassProc(edit, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(memory), PRF_CLIENT);
        GdiFlush();
        tintSelection(edit, memory, static_cast<uint32_t*>(bits), client.right, client.bottom, palette);
        BitBlt(dc, 0, 0, client.right, client.bottom, memory, 0, 0, SRCCOPY);
        SelectObject(memory, previous);
        DeleteObject(bitmap);
    }
    DeleteDC(memory);
    return bitmap != nullptr;
}

LRESULT CALLBACK editProc(HWND edit, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR data) try {
    auto& style = *reinterpret_cast<EditStyle*>(data);
    switch (message) {
    case WM_NCDESTROY:
        RemoveWindowSubclass(edit, editProc, id);
        delete &style;
        return DefSubclassProc(edit, message, wparam, lparam);
    case WM_CHAR:
        if (wparam == 1 && (GetKeyState(VK_CONTROL) & 0x8000)) {
            SendMessageW(edit, EM_SETSEL, 0, -1);
            return 0;
        }
        break;
    case WM_CONTEXTMENU:
        style.menu = openEditMenu(edit, {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}, style.palette);
        return 0;
    case EditMenuChosen:
        if (!style.menu) return 0;
        style.menu.reset();
        if (wparam == EM_SETSEL) SendMessageW(edit, EM_SETSEL, 0, -1);
        else if (wparam == WM_COPY || wparam == WM_CUT || wparam == WM_CLEAR || wparam == WM_PASTE || wparam == WM_UNDO)
            SendMessageW(edit, static_cast<UINT>(wparam), 0, 0);
        return 0;
    case EM_GETCUEBANNER:
        if (!wparam || lparam <= 0 || static_cast<size_t>(lparam) <= style.cue.size()) return FALSE;
        return wcscpy_s(reinterpret_cast<wchar_t*>(wparam), static_cast<size_t>(lparam), style.cue.c_str()) == 0;
    case EM_SETCUEBANNER:
        style.cue = lparam ? reinterpret_cast<const wchar_t*>(lparam) : L"";
        InvalidateRect(edit, nullptr, FALSE);
        return TRUE;
    case WM_PAINT: case WM_PRINTCLIENT: {
        const bool cue = !style.cue.empty() && !GetWindowTextLengthW(edit);
        DWORD first{}, last{};
        if (!cue && !style.palette.highContrast && GetFocus() == edit)
            SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&first), reinterpret_cast<LPARAM>(&last));
        if (!cue && first == last) break;
        PAINTSTRUCT paint{};
        const auto dc = message == WM_PAINT ? BeginPaint(edit, &paint) : reinterpret_cast<HDC>(wparam);
        if (dc) {
            if (cue) drawCue(edit, dc, style);
            else if (!drawSelection(edit, dc, style.palette))
                DefSubclassProc(edit, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
        }
        if (message == WM_PAINT) EndPaint(edit, &paint);
        return 0;
    }
    }
    const auto result = DefSubclassProc(edit, message, wparam, lparam);
    if (!GetWindowSubclass(edit, editProc, id, &data)) return result;
    switch (message) {
    case WM_SETFOCUS: case WM_SETFONT: case WM_PAINT:
        updateCaret(edit, style, message != WM_PAINT);
        break;
    case WM_CHAR: case WM_SETTEXT: case WM_UNDO: case WM_CLEAR: case WM_CUT: case WM_PASTE: case EM_REPLACESEL:
        if (!style.cue.empty()) InvalidateRect(edit, nullptr, FALSE);
        break;
    }
    return result;
} catch (...) {
    return 0;
}
}

void styleChromeEdit(HWND edit, const ChromePalette& palette) {
    auto state = std::make_unique<EditStyle>(palette);
    if (SetWindowSubclass(edit, editProc, 1, reinterpret_cast<DWORD_PTR>(state.get()))) state.release();
}
}
