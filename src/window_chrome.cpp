#include "window.h"
#include "resource.h"
#include <dwmapi.h>

#include <commctrl.h>
#include <windowsx.h>

namespace still {
namespace {
constexpr int CaptionClose = 190, CaptionMaximize = 191;

constexpr DWORD_PTR OwnerDrawButton = 1, Hovered = 2;

LRESULT CALLBACK chromeButtonProcedure(HWND button, UINT message, WPARAM wparam, LPARAM lparam,
                                      UINT_PTR id, DWORD_PTR state) {
    // Owner-drawn buttons cover the full client area, including the rounded corners.
    // The default erase would expose COLOR_BTNFACE before WM_DRAWITEM.
    if (message == WM_ERASEBKGND && (state & OwnerDrawButton)) return TRUE;
    if (message == WM_MOUSEMOVE && !(state & Hovered)) {
        TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, button, 0};
        if (TrackMouseEvent(&tracking)) {
            SetWindowSubclass(button, chromeButtonProcedure, id, state | Hovered);
            InvalidateRect(button, nullptr, FALSE);
        }
    } else if (message == WM_MOUSELEAVE) {
        SetWindowSubclass(button, chromeButtonProcedure, id, state & ~Hovered);
        InvalidateRect(button, nullptr, FALSE);
    } else if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(button, chromeButtonProcedure, id);
    }
    return DefSubclassProc(button, message, wparam, lparam);
}

void fill(HDC dc, const RECT& rect, uint32_t color) {
    const auto previous = SetDCBrushColor(dc, winColor(color));
    FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    SetDCBrushColor(dc, previous);
}

template<class Draw>
LRESULT paintClient(HWND control, UINT message, WPARAM wparam, Draw draw) {
    if (message == WM_PRINTCLIENT) {
        draw(reinterpret_cast<HDC>(wparam));
    } else {
        PAINTSTRUCT paint{};
        if (const auto dc = BeginPaint(control, &paint)) draw(dc);
        EndPaint(control, &paint);
    }
    return 0;
}

LRESULT CALLBACK labelProc(HWND label, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR) {
    if (message == WM_NCDESTROY) RemoveWindowSubclass(label, labelProc, id);
    if (message == WM_ERASEBKGND) return TRUE;
    if (message != WM_PAINT && message != WM_PRINTCLIENT) return DefSubclassProc(label, message, wparam, lparam);
    return paintClient(label, message, wparam, [&](HDC dc) {
        const auto saved = SaveDC(dc);
        if (!saved) return;
        RECT rect{};
        GetClientRect(label, &rect);
        const auto brush = reinterpret_cast<HBRUSH>(SendMessageW(GetParent(label), WM_CTLCOLORSTATIC,
            reinterpret_cast<WPARAM>(dc), reinterpret_cast<LPARAM>(label)));
        FillRect(dc, &rect, brush ? brush : GetSysColorBrush(COLOR_BTNFACE));
        if (const auto font = SendMessageW(label, WM_GETFONT, 0, 0)) SelectObject(dc, reinterpret_cast<HFONT>(font));
        SetBkMode(dc, TRANSPARENT);
        wchar_t shortLabel[256]{};
        const int length = GetWindowTextLengthW(label);
        std::wstring longLabel;
        wchar_t* text = shortLabel;
        if (length >= static_cast<int>(std::size(shortLabel))) {
            try {
                longLabel.resize(static_cast<size_t>(length) + 1);
                text = longLabel.data();
            } catch (...) {}
        }
        const auto count = GetWindowTextW(label, text, text == shortLabel ? static_cast<int>(std::size(shortLabel))
                                                                        : length + 1);
        const auto style = GetWindowLongPtrW(label, GWL_STYLE);
        const auto type = style & SS_TYPEMASK;
        UINT flags = type == SS_RIGHT ? DT_RIGHT : type == SS_CENTER ? DT_CENTER : DT_LEFT;
        flags |= style & SS_CENTERIMAGE ? DT_SINGLELINE | DT_VCENTER : DT_WORDBREAK;
        if (style & SS_PATHELLIPSIS) flags |= DT_END_ELLIPSIS;
        if (style & SS_NOPREFIX) flags |= DT_NOPREFIX;
        if (SendMessageW(label, WM_QUERYUISTATE, 0, 0) & UISF_HIDEACCEL) flags |= DT_HIDEPREFIX;
        DrawTextW(dc, text, count, &rect, flags);
        RestoreDC(dc, saved);
    });
}

void paintScroll(HWND control, const ChromePalette& palette, bool frame, HDC target = nullptr) {
    // Paint the same rectangles Win32 uses for scrollbar hit testing and tracking.
    SCROLLBARINFO info{sizeof(info)};
    const bool scroll = (GetWindowLongPtrW(control, GWL_STYLE) & WS_VSCROLL) &&
        GetScrollBarInfo(control, OBJID_VSCROLL, &info) &&
        !(info.rgstate[0] & (STATE_SYSTEM_INVISIBLE | STATE_SYSTEM_OFFSCREEN)) && !IsRectEmpty(&info.rcScrollBar);
    if (!frame && !scroll) return;
    RECT bounds{};
    if (!GetWindowRect(control, &bounds)) return;
    auto track = info.rcScrollBar;
    OffsetRect(&track, -bounds.left, -bounds.top);
    const auto dc = target ? target : GetWindowDC(control);
    if (!dc) return;
    const auto saved = SaveDC(dc);
    if (saved && scroll) {
        const int buttonStart = track.top + info.dxyLineButton;
        const int buttonEnd = track.bottom - info.dxyLineButton;
        fill(dc, track, palette.field);
        SelectObject(dc, GetStockObject(DC_PEN));
        const int x = (track.left + track.right) / 2;
        const int radius = std::max(2, MulDiv(3, GetDpiForWindow(control), 96));
        // Captured combo lists don't always expose STATE_SYSTEM_HOTTRACKED.
        POINT pointer{};
        const bool overTrack = GetCursorPos(&pointer) && PtInRect(&info.rcScrollBar, pointer) &&
                               WindowFromPoint(pointer) == control;
        pointer.y -= bounds.top;
        for (const auto part : {1, 5}) {
            const auto state = info.rgstate[part];
            const bool top = part == 1;
            const RECT button = top ? RECT{track.left, track.top, track.right, buttonStart}
                                    : RECT{track.left, buttonEnd, track.right, track.bottom};
            const bool hot = (state & STATE_SYSTEM_HOTTRACKED) ||
                             (overTrack && pointer.y >= button.top && pointer.y < button.bottom);
            if (state & STATE_SYSTEM_PRESSED) fill(dc, button, palette.pressed);
            else if (hot) fill(dc, button, palette.hover);
            const bool highlighted = hot || (state & STATE_SYSTEM_PRESSED);
            SetDCPenColor(dc, winColor(state & STATE_SYSTEM_UNAVAILABLE ? palette.disabled :
                highlighted ? palette.selectedInk : palette.muted));
            const int y = (button.top + button.bottom) / 2;
            const int bend = top ? radius / 2 : -radius / 2;
            const POINT arrow[]{{x - radius, y + bend}, {x, y - bend}, {x + radius, y + bend}};
            Polyline(dc, arrow, 3);
        }
        if (!(info.rgstate[3] & (STATE_SYSTEM_UNAVAILABLE | STATE_SYSTEM_INVISIBLE))) {
            const RECT thumb{x - radius, std::max<long>(buttonStart, track.top + info.xyThumbTop),
                             x + radius, std::min<long>(buttonEnd, track.top + info.xyThumbBottom)};
            if (!IsRectEmpty(&thumb)) {
                const auto state = info.rgstate[3];
                SelectObject(dc, GetStockObject(NULL_PEN));
                SelectObject(dc, GetStockObject(DC_BRUSH));
                const bool hot = (state & STATE_SYSTEM_HOTTRACKED) ||
                                 (overTrack && pointer.y >= thumb.top && pointer.y < thumb.bottom);
                SetDCBrushColor(dc, winColor(palette.scrollThumb(hot,
                    (state & STATE_SYSTEM_PRESSED) != 0, GetFocus() == control)));
                RoundRect(dc, thumb.left, thumb.top, thumb.right, thumb.bottom, radius * 2, radius * 2);
            }
        }
    }
    if (saved && frame) {
        const RECT outline{0, 0, bounds.right - bounds.left, bounds.bottom - bounds.top};
        SetDCBrushColor(dc, winColor(palette.edge));
        FrameRect(dc, &outline, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }
    if (saved) RestoreDC(dc, saved);
    if (!target) ReleaseDC(control, dc);
}

LRESULT CALLBACK scrollProc(HWND control, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR data) {
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(control, scrollProc, id);
        return DefSubclassProc(control, message, wparam, lparam);
    }
    // These controls are borderless or have a Still frame. Skip the native scrollbar pass.
    if (message == WM_NCPAINT) {
        paintScroll(control, *reinterpret_cast<const ChromePalette*>(data), id == 2);
        return 0;
    }
    const auto result = DefSubclassProc(control, message, wparam, lparam);
    if (message == WM_MOUSEMOVE && GetCapture() != control) return result;
    switch (message) {
    // ComboLBox also updates its native scrollbar during client painting and positioning.
    case WM_PRINT:
        if (!(lparam & PRF_NONCLIENT)) break;
        [[fallthrough]];
    case WM_PAINT: case WM_WINDOWPOSCHANGED: case WM_NCACTIVATE:
    case WM_VSCROLL: case WM_MOUSEWHEEL: case WM_SETFOCUS: case WM_KILLFOCUS:
    case WM_MOUSEMOVE: case WM_MOUSELEAVE: case WM_NCMOUSEMOVE: case WM_NCMOUSELEAVE:
    case WM_NCLBUTTONDOWN: case WM_CAPTURECHANGED:
    case WM_CHAR: case WM_KEYDOWN: case WM_SETTEXT: case EM_LINESCROLL:
        if (GetWindowSubclass(control, scrollProc, id, &data))
            paintScroll(control, *reinterpret_cast<const ChromePalette*>(data), id == 2,
                        message == WM_PRINT ? reinterpret_cast<HDC>(wparam) : nullptr);
        break;
    }
    return result;
}
}

COLORREF winColor(uint32_t color) {
    return RGB(color >> 16, color >> 8, color);
}

bool highContrastEnabled() {
    HIGHCONTRASTW contrast{sizeof(contrast)};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
           (contrast.dwFlags & HCF_HIGHCONTRASTON);
}

void setDialogIcon(HWND dialog) {
    for (const auto type : {ICON_SMALL, ICON_BIG}) {
        const auto metric = type == ICON_SMALL ? SM_CXSMICON : SM_CXICON;
        const auto size = GetSystemMetricsForDpi(metric, GetDpiForWindow(dialog));
        const auto icon = LoadImageW(instance, MAKEINTRESOURCEW(IDI_STILL), IMAGE_ICON, size, size, LR_SHARED);
        SendMessageW(dialog, WM_SETICON, type, reinterpret_cast<LPARAM>(icon));
    }
}

void setDialogCaptionColors(HWND dialog, bool dark, COLORREF paper, COLORREF ink) {
    const BOOL immersiveDark = dark;
    if (FAILED(DwmSetWindowAttribute(dialog, 20, &immersiveDark, sizeof(immersiveDark))))
        DwmSetWindowAttribute(dialog, 19, &immersiveDark, sizeof(immersiveDark));
    DwmSetWindowAttribute(dialog, DWMWA_CAPTION_COLOR, &paper, sizeof(paper));
    DwmSetWindowAttribute(dialog, DWMWA_TEXT_COLOR, &ink, sizeof(ink));
}

void styleChromeButton(HWND button) {
    SetWindowSubclass(button, chromeButtonProcedure, 1, OwnerDrawButton);
}

void trackChromeHover(HWND control) {
    SetWindowSubclass(control, chromeButtonProcedure, 1, 0);
}

bool chromeButtonHovered(HWND button) {
    DWORD_PTR state = 0;
    return GetWindowSubclass(button, chromeButtonProcedure, 1, &state) && (state & Hovered);
}

void drawDialogButton(const DRAWITEMSTRUCT& button, const ChromePalette& palette, bool primary) {
    const bool disabled = (button.itemState & ODS_DISABLED) != 0;
    const bool pressed = !disabled && (button.itemState & ODS_SELECTED) != 0;
    const bool focused = !disabled && (button.itemState & ODS_FOCUS) != 0;
    const bool hot = !disabled && (pressed || chromeButtonHovered(button.hwndItem));
    const auto colors = palette.button(!disabled, hot, pressed, focused, primary);
    drawChromeButton(button, winColor(palette.panel), winColor(colors.fill), winColor(colors.edge), winColor(colors.ink));
}

void drawChromeButton(const DRAWITEMSTRUCT& button, COLORREF surface, COLORREF fill, COLORREF edge, COLORREF ink) {
    const auto dc = button.hDC;
    const auto saved = SaveDC(dc);
    if (!saved) return;
    auto rect = button.rcItem;
    const auto brush = reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc, surface);
    FillRect(dc, &rect, brush);
    SelectObject(dc, brush);
    SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, fill);
    SetDCPenColor(dc, edge);
    const int diameter = MulDiv(2 * ChromeMetrics::panelRadius, GetDpiForWindow(button.hwndItem), 96);
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, diameter, diameter);
    auto font = SendMessageW(button.hwndItem, WM_GETFONT, 0, 0);
    if (font) SelectObject(dc, reinterpret_cast<HFONT>(font));
    wchar_t label[64]{};
    GetWindowTextW(button.hwndItem, label, 64);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, ink);
    DrawTextW(dc, label, -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_CENTER |
              ((button.itemState & ODS_NOACCEL) ? DT_HIDEPREFIX : 0));
    RestoreDC(dc, saved);
}

ControlColors ChromePalette::editor(bool enabled, bool hot, bool focused) const {
    if (!enabled) return {field, disabled, disabled};
    return {!highContrast && (hot || focused) ? hover : field, ink, focused ? focus : edge};
}

ControlColors ChromePalette::tab(bool active, bool hot) const {
    return {active ? selected : hot ? hover : window, active ? selectedInk : muted, edge};
}

ControlColors ChromePalette::button(bool enabled, bool hot, bool down, bool focused, bool primary) const {
    if (!enabled) return {field, disabled, edge};
    if (highContrast && down) return {ink, window, window};
    const bool highlighted = hot || primary || down;
    const auto surface = down ? pressed : hot ? hover : primary ? selected : field;
    const auto outline = focused && highContrast && highlighted ? selectedInk : focused ? focus : edge;
    return {surface, highlighted ? selectedInk : ink, outline};
}

ControlColors ChromePalette::caption(bool close, bool hot, bool down, bool active) const {
    if (!hot && !down) return {window, active ? ink : muted, edge};
    if (close && !highContrast) return {SemanticPalette::danger, SemanticPalette::onDanger, edge};
    return button(true, hot, down, false, false);
}

uint32_t ChromePalette::scrollThumb(bool hot, bool down, bool focused) const {
    return down ? scrollPressed : hot ? scrollHot : focused ? scrollFocused : scroll;
}

void styleChromeLabel(HWND label) {
    if (label && (GetWindowLongPtrW(label, GWL_STYLE) & SS_TYPEMASK) != SS_OWNERDRAW)
        SetWindowSubclass(label, labelProc, 1, 0);
}

void styleChromeScroll(HWND control, const ChromePalette& palette, bool frame) {
    if (control) SetWindowSubclass(control, scrollProc, frame ? 2 : 1, reinterpret_cast<DWORD_PTR>(&palette));
}

int DialogChrome::height() const { return caption_ ? MulDiv(ChromeMetrics::captionHeight, GetDpiForWindow(dialog_), 96) : 0; }

void DialogChrome::attach(HWND dialog, const ThemeColors& theme, bool highContrast) {
    dialog_ = dialog;
    active_ = GetForegroundWindow() == dialog;
    palette_ = ChromePalette(theme, highContrast);
    caption_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
        0, 0, 0, 0, dialog, nullptr, instance, nullptr);
    const auto button = [&](const wchar_t* label, int id) {
        const auto child = CreateWindowExW(0, L"BUTTON", label,
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | BS_OWNERDRAW, 0, 0, 0, 0, dialog,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
        styleChromeButton(child);
        return child;
    };
    const auto style = GetWindowLongPtrW(dialog, GWL_STYLE);
    close_ = button(L"Close window", CaptionClose);
    if (style & WS_MAXIMIZEBOX) maximize_ = button(L"Maximize", CaptionMaximize);
    if (!caption_ || !close_ || ((style & WS_MAXIMIZEBOX) && !maximize_) ||
        !SetWindowSubclass(caption_, controlProc, 1, reinterpret_cast<DWORD_PTR>(this)) ||
        !SetWindowSubclass(dialog, dispatch, 1, reinterpret_cast<DWORD_PTR>(this))) {
        for (const auto child : {caption_, maximize_, close_}) if (child) DestroyWindow(child);
        caption_ = maximize_ = close_ = nullptr;
        return;
    }
    RECT before{}, after{}, bounds{};
    GetClientRect(dialog, &before);
    SetWindowPos(dialog, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                                               SWP_NOACTIVATE | SWP_FRAMECHANGED);
    GetClientRect(dialog, &after);
    GetWindowRect(dialog, &bounds);
    SetWindowPos(dialog, nullptr, 0, 0, bounds.right - bounds.left,
        bounds.bottom - bounds.top + before.bottom + height() - after.bottom,
        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    arrange();
}

void DialogChrome::update(const ThemeColors& theme, bool highContrast) {
    palette_ = ChromePalette(theme, highContrast);
    for (const auto control : {caption_, maximize_, close_}) if (control) InvalidateRect(control, nullptr, FALSE);
}

void DialogChrome::arrange() {
    RECT client{};
    GetClientRect(dialog_, &client);
    const int buttonWidth = MulDiv(ChromeMetrics::captionButton, GetDpiForWindow(dialog_), 96);
    const int heightPx = height();
    int right = client.right;
    auto positions = BeginDeferWindowPos(maximize_ ? 3 : 2);
    constexpr UINT flags = SWP_NOZORDER | SWP_NOACTIVATE;
    for (const auto button : {close_, maximize_}) {
        if (!button) continue;
        const auto width = std::min(std::max(0, right), buttonWidth);
        right -= width;
        if (positions) positions = DeferWindowPos(positions, button, nullptr, right, 0, width, heightPx, flags);
    }
    if (positions) positions = DeferWindowPos(positions, caption_, nullptr, 0, 0, right, heightPx, flags);
    if (positions) EndDeferWindowPos(positions);
    const bool maximized = IsZoomed(dialog_) != FALSE;
    if (maximize_ && maximized != maximized_) {
        maximized_ = maximized;
        SetWindowTextW(maximize_, maximized ? L"Restore window" : L"Maximize");
    }
}

void DialogChrome::paint(HWND control, HDC dc) {
    const auto saved = SaveDC(dc);
    if (!saved) return;
    RECT rect{};
    GetClientRect(control, &rect);
    const auto dpi = GetDpiForWindow(dialog_);
    const auto scale = [dpi](int value) { return MulDiv(value, dpi, 96); };
    const bool isCaption = control == caption_, isClose = control == close_;
    const bool pressed = !isCaption && (SendMessageW(control, BM_GETSTATE, 0, 0) & BST_PUSHED);
    const bool hot = !isCaption && (pressed || chromeButtonHovered(control));
    const bool focused = !isCaption && GetFocus() == control;
    const auto colors = palette_.caption(isClose, hot, pressed, active_);
    const auto ink = colors.ink;
    fill(dc, rect, colors.fill);
    fill(dc, {rect.left, rect.bottom - 1, rect.right, rect.bottom}, palette_.edge);
    if (isCaption) {
        const int iconSize = scale(16);
        const auto icon = reinterpret_cast<HICON>(SendMessageW(dialog_, WM_GETICON, ICON_SMALL, 0));
        if (icon) DrawIconEx(dc, scale(11), (rect.bottom - iconSize) / 2, icon, iconSize, iconSize, 0, nullptr, DI_NORMAL);
        const auto font = SendMessageW(dialog_, WM_GETFONT, 0, 0);
        if (font) SelectObject(dc, reinterpret_cast<HFONT>(font));
        SetTextColor(dc, winColor(ink));
        SetBkMode(dc, TRANSPARENT);
        wchar_t title[384]{};
        GetWindowTextW(dialog_, title, static_cast<int>(std::size(title)));
        rect.left += scale(icon ? 35 : 12);
        rect.right -= scale(6);
        DrawTextW(dc, title, -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    } else {
        SelectObject(dc, GetStockObject(DC_PEN));
        SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
        SetDCPenColor(dc, winColor(ink));
        drawCaptionGlyph(isClose ? HTCLOSE : HTMAXBUTTON, IsZoomed(dialog_) != FALSE,
            rect.right / 2, rect.bottom / 2, scale(ChromeMetrics::glyphRadius), scale(ChromeMetrics::restoreOffset),
            [dc](int x, int y, int endX, int endY) {
                MoveToEx(dc, x, y, nullptr);
                LineTo(dc, endX + (endX > x) - (endX < x), endY + (endY > y) - (endY < y));
            },
            [dc](int left, int top, int right, int bottom) { Rectangle(dc, left, top, right + 1, bottom + 1); });
        if (focused) {
            SetDCPenColor(dc, winColor(hot && palette_.highContrast ? ink : palette_.focus));
            InflateRect(&rect, -2, -2);
            Rectangle(dc, rect.left, rect.top, rect.right, rect.bottom);
        }
    }
    RestoreDC(dc, saved);
}

LRESULT CALLBACK DialogChrome::controlProc(HWND control, UINT message, WPARAM wparam, LPARAM lparam,
                                           UINT_PTR id, DWORD_PTR data) {
    auto& self = *reinterpret_cast<DialogChrome*>(data);
    if (message == WM_NCDESTROY) RemoveWindowSubclass(control, controlProc, id);
    if (message == WM_ERASEBKGND) return TRUE;
    if (message == WM_PAINT || message == WM_PRINTCLIENT)
        return paintClient(control, message, wparam, [&](HDC dc) { self.paint(control, dc); });
    return DefSubclassProc(control, message, wparam, lparam);
}

LRESULT CALLBACK DialogChrome::dispatch(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                                         UINT_PTR id, DWORD_PTR data) {
    auto& self = *reinterpret_cast<DialogChrome*>(data);
    switch (message) {
    case WM_NCCALCSIZE: {
        auto& client = wparam ? reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam)->rgrc[0] : *reinterpret_cast<RECT*>(lparam);
        const LONG top = client.top;
        // Retain the system resize frame and give the caption area to the client.
        DefSubclassProc(window, message, wparam, lparam);
        const auto dpi = GetDpiForWindow(window);
        client.top = IsZoomed(window) ? top + GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) +
            GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi) : top;
        return 0;
    }
    case WM_NCHITTEST: {
        const auto native = DefSubclassProc(window, message, wparam, lparam);
        if (native >= HTLEFT && native <= HTBOTTOMRIGHT && !IsZoomed(window)) return native;
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(window, &point);
        if (point.y < 0 || point.y >= self.height()) return native;
        if (point.y < MulDiv(4, GetDpiForWindow(window), 96) && self.maximize_ && !IsZoomed(window)) return HTTOP;
        return ChildWindowFromPointEx(window, point, CWP_SKIPINVISIBLE) == self.caption_ ? HTCAPTION : HTCLIENT;
    }
    case WM_COMMAND:
        if (HIWORD(wparam) == BN_CLICKED && LOWORD(wparam) == CaptionClose) {
            SendMessageW(window, WM_CLOSE, 0, 0);
            return 0;
        }
        if (HIWORD(wparam) == BN_CLICKED && LOWORD(wparam) == CaptionMaximize) {
            SendMessageW(window, WM_SYSCOMMAND, IsZoomed(window) ? SC_RESTORE : SC_MAXIMIZE, 0);
            return 0;
        }
        break;
    case WM_DRAWITEM:
        if (wparam == CaptionClose || wparam == CaptionMaximize) {
            const auto& item = *reinterpret_cast<const DRAWITEMSTRUCT*>(lparam);
            self.paint(item.hwndItem, item.hDC);
            return TRUE;
        }
        break;
    case WM_DPICHANGED:
        self.arrange();
        break;
    case WM_SIZE:
        if (wparam != SIZE_MINIMIZED) self.arrange();
        break;
    case WM_NCACTIVATE:
        self.active_ = wparam != 0;
        for (const auto control : {self.caption_, self.maximize_, self.close_})
            if (control) InvalidateRect(control, nullptr, FALSE);
        break;
    case WM_SETTEXT: case WM_SETICON:
        InvalidateRect(self.caption_, nullptr, FALSE);
        break;
    case WM_NCDESTROY:
        RemoveWindowSubclass(window, dispatch, id);
        break;
    }
    return DefSubclassProc(window, message, wparam, lparam);
}
}
