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

// Keep the checkbox's native keyboard, accessibility and BM_* semantics.
LRESULT CALLBACK checkboxProc(HWND box, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR data) {
    if (message == WM_NCDESTROY) RemoveWindowSubclass(box, checkboxProc, id);
    if (message == WM_ERASEBKGND) return TRUE;
    if (message != WM_PAINT && message != WM_PRINTCLIENT) {
        const auto result = DefSubclassProc(box, message, wparam, lparam);
        if (message == BM_SETCHECK || message == BM_SETSTATE || message == WM_ENABLE ||
            message == WM_SETFOCUS || message == WM_KILLFOCUS) InvalidateRect(box, nullptr, FALSE);
        return result;
    }
    return paintClient(box, message, wparam, [&](HDC dc) {
        const auto& palette = *reinterpret_cast<const ChromePalette*>(data);
        const auto state = SendMessageW(box, BM_GETSTATE, 0, 0);
        const bool checked = (state & BST_CHECKED) != 0;
        const auto colors = palette.button(IsWindowEnabled(box) != FALSE, chromeButtonHovered(box),
                                           (state & BST_PUSHED) != 0, GetFocus() == box, checked);
        RECT area{};
        GetClientRect(box, &area);
        const auto saved = SaveDC(dc);
        fill(dc, area, palette.panel);
        const auto dip = [&](int value) { return pixels(value, GetDpiForWindow(box)); };
        const int size = dip(17), x = dip(1), y = (area.bottom - size) / 2;
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(DC_PEN));
        SetDCBrushColor(dc, winColor(colors.fill));
        SetDCPenColor(dc, winColor(colors.edge));
        RoundRect(dc, x, y, x + size, y + size, dip(8), dip(8));
        if (checked) {
            const auto pen = CreatePen(PS_SOLID, dip(2), winColor(colors.ink));
            const auto old = SelectObject(dc, pen);
            const POINT mark[]{{x + dip(4), y + dip(8)}, {x + dip(7), y + dip(11)}, {x + dip(13), y + dip(5)}};
            Polyline(dc, mark, 3);
            SelectObject(dc, old);
            DeleteObject(pen);
        }
        RestoreDC(dc, saved);
    });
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

constexpr UINT_PTR ScrollRepeat = 0x5354;

struct ScrollState {
    ScrollState(const ChromePalette& palette, ScrollControl kind) : palette(palette), kind(kind) {}
    const ChromePalette& palette;
    ScrollControl kind;
    ChromeBuffer buffer;
    int width = 0;
    int wheel = 0;
    int step = 0;
    int grab = -1;
    bool ownsCapture = false;
    bool hovering = false;

    RECT lane(HWND control) const {
        RECT client{};
        GetClientRect(control, &client);
        return {client.right, 0, client.right + width, client.bottom};
    }

    bool tracking() const { return grab >= 0 || step != 0; }
};

struct ScrollMetrics {
    RECT lane{}, track{}, thumb{};
    int first = 0, page = 0, last = 0;

    int stepAt(POINT point) const {
        if (!last || !PtInRect(&lane, point)) return 0;
        if (point.y < track.top) return -1;
        if (point.y >= track.bottom) return 1;
        if (point.y < thumb.top) return -page;
        if (point.y >= thumb.bottom) return page;
        return 0;
    }
};

int scrollWidth(HWND control, ScrollControl kind, const RECT& client) {
    if (kind == ScrollControl::Dropdown) {
        const auto count = SendMessageW(control, LB_GETCOUNT, 0, 0);
        const auto height = SendMessageW(control, LB_GETITEMHEIGHT, 0, 0);
        if (count * height <= client.bottom - client.top) return 0;
    }
    return GetSystemMetricsForDpi(SM_CXVSCROLL, GetDpiForWindow(control));
}

// Keep the lane outside the client area. WS_VSCROLL lets USER32 draw directly
// during tracking, even when the control handles WM_NCPAINT itself.
ScrollMetrics scrollMetrics(HWND control, const ScrollState& state) {
    ScrollMetrics bar;
    bar.lane = state.lane(control);
    if (!state.width || bar.lane.bottom < 4) return bar;
    int total = 0;
    if (state.kind == ScrollControl::Edit) {
        RECT format{};
        SendMessageW(control, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&format));
        const auto dc = GetDC(control);
        if (!dc) return bar;
        const auto font = reinterpret_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0));
        const auto previous = font ? SelectObject(dc, font) : nullptr;
        TEXTMETRICW metrics{};
        GetTextMetricsW(dc, &metrics);
        if (previous) SelectObject(dc, previous);
        ReleaseDC(control, dc);
        if (!metrics.tmHeight) return bar;
        bar.page = std::max(1L, (format.bottom - format.top) / metrics.tmHeight);
        total = static_cast<int>(SendMessageW(control, EM_GETLINECOUNT, 0, 0));
        bar.first = static_cast<int>(SendMessageW(control, EM_GETFIRSTVISIBLELINE, 0, 0));
    } else {
        const int height = static_cast<int>(SendMessageW(control, LB_GETITEMHEIGHT, 0, 0));
        if (height <= 0) return bar;
        bar.page = bar.lane.bottom / height;
        total = static_cast<int>(SendMessageW(control, LB_GETCOUNT, 0, 0));
        bar.first = static_cast<int>(SendMessageW(control, LB_GETTOPINDEX, 0, 0));
    }
    if (bar.page <= 0 || total <= bar.page) return bar;
    bar.last = total - bar.page;
    bar.track = bar.lane;
    InflateRect(&bar.track, 0, -std::min<LONG>(state.width, bar.lane.bottom / 4));
    const int height = bar.track.bottom - bar.track.top;
    const int length = std::clamp(MulDiv(height, bar.page, total), std::min(state.width, height / 2), height - 1);
    const int top = bar.track.top + MulDiv(height - length, std::clamp(bar.first, 0, bar.last), bar.last);
    bar.thumb = {bar.track.left, top, bar.track.right, top + length};
    return bar;
}

void paintScroll(HWND control, ScrollState& state, HDC target = nullptr) {
    if (!target && !IsWindowVisible(control)) return;
    const auto bar = scrollMetrics(control, state);
    const auto& palette = state.palette;
    RECT bounds{};
    POINT origin{}, pointer{};
    GetWindowRect(control, &bounds);
    ClientToScreen(control, &origin);
    GetCursorPos(&pointer);
    ScreenToClient(control, &pointer);
    const auto output = target ? target : GetWindowDC(control);
    if (!output) return;
    const auto saved = SaveDC(output);
    if (saved) {
        if (state.kind == ScrollControl::Dropdown) {
            const RECT outline{0, 0, bounds.right - bounds.left, bounds.bottom - bounds.top};
            SetDCBrushColor(output, winColor(palette.edge));
            FrameRect(output, &outline, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        }
        OffsetViewportOrgEx(output, origin.x - bounds.left, origin.y - bounds.top, nullptr);
        const auto buffer = state.buffer.prepare(output, state.width, bar.lane.bottom);
        const auto dc = buffer ? buffer : output;
        const auto previous = buffer ? SaveDC(buffer) : 0;
        if (buffer) SetViewportOrgEx(buffer, -bar.lane.left, 0, nullptr);
        // Use the editor's actual fill, including focus, hover and read-only states.
        if (state.kind == ScrollControl::Edit) {
            const auto message = GetWindowLongPtrW(control, GWL_STYLE) & ES_READONLY ? WM_CTLCOLORSTATIC : WM_CTLCOLOREDIT;
            const auto brush = reinterpret_cast<HBRUSH>(SendMessageW(GetParent(control), message,
                reinterpret_cast<WPARAM>(dc), reinterpret_cast<LPARAM>(control)));
            FillRect(dc, &bar.lane, brush);
        } else {
            fill(dc, bar.lane, state.kind == ScrollControl::Menu ? palette.panel : palette.field);
        }
        if (bar.last) {
            const int x = (bar.lane.left + bar.lane.right) / 2;
            const int radius = std::max(2, pixels(3, GetDpiForWindow(control)));
            SelectObject(dc, GetStockObject(DC_PEN));
            for (const auto direction : {-1, 1}) {
                auto button = bar.lane;
                if (direction < 0) button.bottom = bar.track.top;
                else button.top = bar.track.bottom;
                const bool hot = PtInRect(&button, pointer);
                if (hot) fill(dc, button, state.step == direction ? palette.pressed : palette.hover);
                SetDCPenColor(dc, winColor(hot ? palette.selectedInk : palette.muted));
                const int y = (button.top + button.bottom) / 2;
                const int bend = -direction * (radius / 2);
                const POINT arrow[]{{x - radius, y + bend}, {x, y - bend}, {x + radius, y + bend}};
                Polyline(dc, arrow, 3);
            }
            SelectObject(dc, GetStockObject(NULL_PEN));
            SelectObject(dc, GetStockObject(DC_BRUSH));
            SetDCBrushColor(dc, winColor(palette.scrollThumb(PtInRect(&bar.thumb, pointer) != FALSE,
                state.grab >= 0, GetFocus() == control)));
            RoundRect(dc, x - radius, bar.thumb.top, x + radius, bar.thumb.bottom, radius * 2, radius * 2);
        }
        if (buffer) {
            BitBlt(output, bar.lane.left, 0, state.width, bar.lane.bottom, buffer, bar.lane.left, 0, SRCCOPY);
            RestoreDC(buffer, previous);
        }
        RestoreDC(output, saved);
    }
    if (!target) ReleaseDC(control, output);
}

void scrollToRow(HWND control, const ScrollState& state, const ScrollMetrics& bar, int row) {
    row = std::clamp(row, 0, bar.last);
    if (row == bar.first) return;
    if (state.kind == ScrollControl::Edit) SendMessageW(control, EM_LINESCROLL, 0, row - bar.first);
    else SendMessageW(control, LB_SETTOPINDEX, row, 0);
}

LRESULT CALLBACK scrollProc(HWND control, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR data) {
    auto& state = *reinterpret_cast<ScrollState*>(data);
    switch (message) {
    case WM_NCDESTROY:
        RemoveWindowSubclass(control, scrollProc, id);
        delete &state;
        return DefSubclassProc(control, message, wparam, lparam);
    case WM_WINDOWPOSCHANGING: {
        // A combo can reuse the size calculated before the list was populated.
        // Re-evaluate the lane on open even if the popup only moves.
        auto& position = *reinterpret_cast<WINDOWPOS*>(lparam);
        if (state.kind == ScrollControl::Dropdown && (position.flags & SWP_SHOWWINDOW))
            position.flags |= SWP_FRAMECHANGED;
        break;
    }
    case WM_NCCALCSIZE: {
        const auto result = DefSubclassProc(control, message, wparam, lparam);
        auto& rect = wparam ? reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam)->rgrc[0] : *reinterpret_cast<RECT*>(lparam);
        state.width = scrollWidth(control, state.kind, rect);
        rect.right = std::max(rect.left, rect.right - state.width);
        return result;
    }
    case WM_NCPAINT:
        paintScroll(control, state);
        return 0;
    case WM_NCHITTEST: {
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(control, &point);
        const auto lane = state.lane(control);
        if (PtInRect(&lane, point)) return HTCLIENT;
        break;
    }
    case WM_SETCURSOR: {
        POINT point{};
        GetCursorPos(&point);
        ScreenToClient(control, &point);
        const auto lane = state.lane(control);
        if (!PtInRect(&lane, point)) break;
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        return TRUE;
    }
    case WM_MOUSEWHEEL: {
        const auto bar = scrollMetrics(control, state);
        if (!bar.last) break;
        UINT lines = 3;
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
        state.wheel += GET_WHEEL_DELTA_WPARAM(wparam);
        const int ticks = state.wheel / WHEEL_DELTA;
        state.wheel %= WHEEL_DELTA;
        scrollToRow(control, state, bar, bar.first - ticks * static_cast<int>(std::min<UINT>(lines, bar.page)));
        return 0;
    }
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_MOUSEMOVE: {
        const POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        const auto lane = state.lane(control);
        if (!state.tracking() && !PtInRect(&lane, point)) {
            if (std::exchange(state.hovering, false)) paintScroll(control, state);
            break;
        }
        if (!state.hovering) {
            TRACKMOUSEEVENT leave{sizeof(leave), TME_LEAVE, control, 0};
            state.hovering = TrackMouseEvent(&leave) != FALSE;
        }
        const auto bar = scrollMetrics(control, state);
        if (!bar.last) return 0;
        if (message != WM_MOUSEMOVE) {
            // A dropped combo already owns capture and needs it to select the next item.
            state.ownsCapture = GetCapture() != control;
            if (state.ownsCapture) SetCapture(control);
            if (PtInRect(&bar.thumb, point)) state.grab = point.y - bar.thumb.top;
            else {
                state.step = bar.stepAt(point);
                SetTimer(control, ScrollRepeat, GetDoubleClickTime(), nullptr);
                scrollToRow(control, state, bar, bar.first + state.step);
            }
        } else if (state.grab >= 0) {
            const int travel = bar.track.bottom - bar.track.top - (bar.thumb.bottom - bar.thumb.top);
            const int offset = std::clamp<int>(point.y - bar.track.top - state.grab, 0, travel);
            // The row change already paints the new thumb via LB_SETTOPINDEX / EM_LINESCROLL.
            scrollToRow(control, state, bar, MulDiv(offset, bar.last, travel));
            return 0;
        }
        paintScroll(control, state);
        return 0;
    }
    case WM_MOUSELEAVE:
        state.hovering = false;
        break;
    case WM_TIMER:
        if (wparam == ScrollRepeat && state.step) {
            POINT point{};
            GetCursorPos(&point);
            ScreenToClient(control, &point);
            SetTimer(control, ScrollRepeat, 60, nullptr);
            const auto bar = scrollMetrics(control, state);
            if (bar.stepAt(point) == state.step) scrollToRow(control, state, bar, bar.first + state.step);
            return 0;
        }
        break;
    case WM_LBUTTONUP: case WM_CANCELMODE: case WM_CAPTURECHANGED:
        if (state.tracking()) {
            KillTimer(control, ScrollRepeat);
            state.grab = -1;
            state.step = 0;
            paintScroll(control, state);
            if (message != WM_CAPTURECHANGED && state.ownsCapture && GetCapture() == control) ReleaseCapture();
            if (message == WM_LBUTTONUP) return 0;
        }
        break;
    }
    const auto result = DefSubclassProc(control, message, wparam, lparam);
    switch (message) {
    case WM_PRINT:
        if (!(lparam & PRF_NONCLIENT)) break;
        [[fallthrough]];
    case WM_PAINT: case WM_WINDOWPOSCHANGED: case WM_VSCROLL: case WM_SETFOCUS: case WM_KILLFOCUS:
    case WM_MOUSELEAVE: case WM_CHAR: case WM_KEYDOWN: case WM_SETTEXT:
    case EM_LINESCROLL: case EM_SCROLLCARET: case LB_SETTOPINDEX: case LB_SETCURSEL:
        if (GetWindowSubclass(control, scrollProc, id, &data))
            paintScroll(control, *reinterpret_cast<ScrollState*>(data),
                        message == WM_PRINT ? reinterpret_cast<HDC>(wparam) : nullptr);
        break;
    }
    return result;
}
}

COLORREF winColor(uint32_t color) {
    return RGB(color >> 16, color >> 8, color);
}

ChromeBuffer::~ChromeBuffer() {
    if (dc_) DeleteDC(dc_);
    if (bitmap_) DeleteObject(bitmap_);
}

HDC ChromeBuffer::prepare(HDC target, int width, int height) {
    if (width <= 0 || height <= 0) return nullptr;
    if (bitmap_ && width == width_ && height == height_) return dc_;
    if (!dc_) dc_ = CreateCompatibleDC(target);
    if (!dc_) return nullptr;
    const BITMAPINFO info{{sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB}};
    void* bits = nullptr;
    const auto next = CreateDIBSection(target, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!next) return nullptr;
    if (!SelectObject(dc_, next)) {
        DeleteObject(next);
        return nullptr;
    }
    if (bitmap_) DeleteObject(bitmap_);
    bitmap_ = next;
    pixels_ = static_cast<uint32_t*>(bits);
    width_ = width;
    height_ = height;
    return dc_;
}

bool highContrastEnabled() {
#ifdef STILL_WINDOW_TESTS
    if (GetEnvironmentVariableW(L"STILL_TEST_SYSTEM_COLORS", nullptr, 0)) return true;
#endif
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

bool chromeAnimationsEnabled(const ChromePalette& palette) {
    BOOL enabled = FALSE;
    return !palette.highContrast && SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0) && enabled;
}

static bool allowBackdrop() {
    BOOL enabled = FALSE, disabled = FALSE;
    if (GetSystemMetrics(SM_REMOTESESSION) || FAILED(DwmIsCompositionEnabled(&enabled)) || !enabled ||
        !SystemParametersInfoW(SPI_GETDISABLEOVERLAPPEDCONTENT, 0, &disabled, 0) || disabled) return false;
    DWORD transparency = 1, size = sizeof(transparency);
    const auto status = RegGetValueW(HKEY_CURRENT_USER,
        LR"(Software\Microsoft\Windows\CurrentVersion\Themes\Personalize)", L"EnableTransparency",
        RRF_RT_REG_DWORD, nullptr, &transparency, &size);
    return status == ERROR_FILE_NOT_FOUND || (status == ERROR_SUCCESS && transparency != 0);
}

bool styleWindowFrame(HWND dialog, const ChromePalette& palette, FrameMaterial material) {
    const auto color = palette.window;
    const BOOL immersiveDark = !palette.highContrast &&
        299 * (color >> 16) + 587 * ((color >> 8) & 255) + 114 * (color & 255) < 128000;
    DwmSetWindowAttribute(dialog, DWMWA_USE_IMMERSIVE_DARK_MODE, &immersiveDark, sizeof(immersiveDark));
    const auto corners = palette.highContrast ? DWMWCP_DEFAULT : DWMWCP_ROUND;
    DwmSetWindowAttribute(dialog, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));
    const COLORREF border = DWMWA_COLOR_NONE;
    DwmSetWindowAttribute(dialog, DWMWA_BORDER_COLOR, &border, sizeof(border));
    auto backdrop = DWMSBT_NONE;
    if (!palette.highContrast && material != FrameMaterial::Solid && allowBackdrop())
        backdrop = material == FrameMaterial::MicaAlt ? DWMSBT_TABBEDWINDOW : DWMSBT_MAINWINDOW;
    MARGINS margins{};
    margins.cyTopHeight = pixels(ChromeMetrics::captionHeight, GetDpiForWindow(dialog));
    const bool applied = backdrop != DWMSBT_NONE &&
        SUCCEEDED(DwmSetWindowAttribute(dialog, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop))) &&
        SUCCEEDED(DwmExtendFrameIntoClientArea(dialog, &margins));
    if (!applied) {
        backdrop = DWMSBT_NONE;
        margins = {};
        DwmSetWindowAttribute(dialog, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));
        DwmExtendFrameIntoClientArea(dialog, &margins);
    }
    paintWindowFrame(dialog, palette);
    return applied;
}

// Reserve just the visible pixel outside the client so child controls and GPU
// surfaces cannot paint over it. Use a wider hit target for resizing.
void paintWindowFrame(HWND window, const ChromePalette& palette) {
    if (!IsWindowVisible(window) || IsZoomed(window) || IsIconic(window)) return;
    RECT client{}, outer{};
    if (!GetClientRect(window, &client) || !GetWindowRect(window, &outer)) return;
    MapWindowPoints(window, nullptr, reinterpret_cast<POINT*>(&client), 2);
    OffsetRect(&client, -outer.left, -outer.top);
    InflateRect(&client, 1, 1);
    if (const auto dc = GetWindowDC(window)) {
        SetDCBrushColor(dc, winColor(palette.edge));
        FrameRect(dc, &client, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        ReleaseDC(window, dc);
    }
}

void adjustChromeClient(HWND window, WPARAM wparam, LPARAM lparam) {
    auto& client = wparam ? reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam)->rgrc[0] : *reinterpret_cast<RECT*>(lparam);
    if (!IsZoomed(window)) {
        InflateRect(&client, -1, -1);
    } else if (GetWindowLongPtrW(window, GWL_STYLE) & WS_CAPTION) {
        // Native dialog maximization includes the invisible resize frame. The main window uses rcWork.
        const auto dpi = GetDpiForWindow(window);
        const int margin = GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
        InflateRect(&client, -margin, -margin);
    }
}

int chromeHitTest(HWND window, POINT point, int height, int target) {
    const int hit = point.y >= 0 && point.y < height ? target : HTCLIENT;
    if (IsZoomed(window) || !(GetWindowLongPtrW(window, GWL_STYLE) & WS_THICKFRAME)) return hit;
    RECT client{};
    GetClientRect(window, &client);
    const int edge = pixels(4, GetDpiForWindow(window));
    const bool left = point.x < edge, right = point.x >= client.right - edge;
    if (point.y < edge) return left ? HTTOPLEFT : right ? HTTOPRIGHT : HTTOP;
    if (point.y >= client.bottom - edge) return left ? HTBOTTOMLEFT : right ? HTBOTTOMRIGHT : HTBOTTOM;
    return left ? HTLEFT : right ? HTRIGHT : hit;
}

void styleChromeButton(HWND button) {
    SetWindowSubclass(button, chromeButtonProcedure, 1, OwnerDrawButton);
}

void styleChromeCheckbox(HWND box, const ChromePalette& palette) {
    trackChromeHover(box);
    SetWindowSubclass(box, checkboxProc, 1, reinterpret_cast<DWORD_PTR>(&palette));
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
    const int diameter = pixels(2 * ChromeMetrics::panelRadius, GetDpiForWindow(button.hwndItem));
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

void styleChromeScroll(HWND control, const ChromePalette& palette, ScrollControl kind) {
    if (!control) return;
    auto state = std::make_unique<ScrollState>(palette, kind);
    if (!SetWindowSubclass(control, scrollProc, 1, reinterpret_cast<DWORD_PTR>(state.get()))) return;
    state.release();
    SetWindowPos(control, nullptr, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void arrangeChildren(std::initializer_list<ChildBounds> children) {
    // Commit sibling geometry together. MoveWindow(TRUE) paints intermediate layouts.
    constexpr UINT flags = SWP_NOZORDER | SWP_NOACTIVATE;
    auto batch = BeginDeferWindowPos(static_cast<int>(children.size()));
    for (const auto& child : children) {
        if (!batch) break;
        if (child.window) batch = DeferWindowPos(batch, child.window, nullptr, child.x, child.y,
                                                child.width, child.height, flags);
    }
    if (batch && EndDeferWindowPos(batch)) return;
    for (const auto& child : children)
        if (child.window) SetWindowPos(child.window, nullptr, child.x, child.y, child.width, child.height, flags);
}

int DialogChrome::height() const { return caption_ ? pixels(ChromeMetrics::captionHeight, GetDpiForWindow(dialog_)) : 0; }

void DialogChrome::applyFrame() {
    backdrop_ = styleWindowFrame(dialog_, palette_, material_);
    for (const auto control : {caption_, maximize_, close_}) if (control) InvalidateRect(control, nullptr, FALSE);
}

void DialogChrome::attach(HWND dialog, const ThemeColors& theme, bool highContrast, FrameMaterial material) {
    material_ = material;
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
        (maximize_ && !SetWindowSubclass(maximize_, controlProc, 1, reinterpret_cast<DWORD_PTR>(this))) ||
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
    applyFrame();
    SetWindowPos(dialog, nullptr, 0, 0, bounds.right - bounds.left + before.right - after.right,
        bounds.bottom - bounds.top + before.bottom + height() - after.bottom,
        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    arrange();
}

void DialogChrome::update(const ThemeColors& theme, bool highContrast) {
    palette_ = ChromePalette(theme, highContrast);
    if (dialog_ && caption_) applyFrame();
}

void DialogChrome::arrange() {
    RECT client{};
    GetClientRect(dialog_, &client);
    const int buttonWidth = pixels(ChromeMetrics::captionButton, GetDpiForWindow(dialog_));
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

void DialogChrome::paint(HWND control, HDC target) {
    RECT rect{};
    GetClientRect(control, &rect);
    const int width = rect.right, height = rect.bottom;
    const auto surface = backdrop_ ? captionBuffer_.prepare(target, width, height) : nullptr;
    const auto dc = surface ? surface : target;
    const auto saved = SaveDC(dc);
    if (!saved) return;
    const auto dpi = GetDpiForWindow(dialog_);
    const auto scale = [dpi](int value) { return pixels(value, dpi); };
    const bool isCaption = control == caption_, isClose = control == close_;
    const bool pressed = !isCaption && (SendMessageW(control, BM_GETSTATE, 0, 0) & BST_PUSHED);
    const bool hot = !isCaption && (pressed || (isClose ? chromeButtonHovered(control) : maximizeHot_));
    const bool focused = !isCaption && GetFocus() == control;
    const auto palette = material_ != FrameMaterial::Solid && !backdrop_ ? ChromePalette({}, true) : palette_;
    const auto colors = palette.caption(isClose, hot, pressed, active_);
    const auto ink = colors.ink;
    fill(dc, rect, colors.fill);
    fill(dc, {rect.left, rect.bottom - 1, rect.right, rect.bottom}, palette.edge);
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
            SetDCPenColor(dc, winColor(hot && palette.highContrast ? ink : palette.focus));
            InflateRect(&rect, -2, -2);
            Rectangle(dc, rect.left, rect.top, rect.right, rect.bottom);
        }
    }
    RestoreDC(dc, saved);
    if (surface) {
        // GDI does not maintain alpha. Keep title text, the icon, borders and hot buttons opaque.
        GdiFlush();
        auto* bits = captionBuffer_.pixels();
        for (size_t i = 0; i < static_cast<size_t>(width) * height; ++i) {
            const auto rgb = bits[i] & 0xffffff;
            bits[i] = !hot && rgb == colors.fill ? 0 : rgb | 0xff000000;
        }
        BitBlt(target, 0, 0, width, height, surface, 0, 0, SRCCOPY);
    }
}

LRESULT CALLBACK DialogChrome::controlProc(HWND control, UINT message, WPARAM wparam, LPARAM lparam,
                                           UINT_PTR id, DWORD_PTR data) {
    auto& self = *reinterpret_cast<DialogChrome*>(data);
    if (message == WM_NCHITTEST) return HTTRANSPARENT;
    if (message == WM_NCDESTROY) RemoveWindowSubclass(control, controlProc, id);
    if (control == self.maximize_) return DefSubclassProc(control, message, wparam, lparam);
    if (message == WM_ERASEBKGND) return TRUE;
    if (message == WM_PAINT || message == WM_PRINTCLIENT)
        return paintClient(control, message, wparam, [&](HDC dc) { self.paint(control, dc); });
    return DefSubclassProc(control, message, wparam, lparam);
}

LRESULT CALLBACK DialogChrome::dispatch(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                                         UINT_PTR id, DWORD_PTR data) {
    auto& self = *reinterpret_cast<DialogChrome*>(data);
    switch (message) {
    case WM_NCCALCSIZE:
        adjustChromeClient(window, wparam, lparam);
        return 0;
    case WM_NCPAINT:
        paintWindowFrame(window, self.palette_);
        return 0;
    case WM_NCHITTEST: {
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(window, &point);
        const auto child = ChildWindowFromPointEx(window, point, CWP_SKIPINVISIBLE);
        const int target = child == self.caption_ ? HTCAPTION :
            self.maximize_ && child == self.maximize_ ? HTMAXBUTTON : HTCLIENT;
        return chromeHitTest(window, point, self.height(), target);
    }
    case WM_NCMOUSEMOVE: case WM_NCMOUSELEAVE: {
        const bool hot = message == WM_NCMOUSEMOVE && wparam == HTMAXBUTTON;
        if (self.maximize_ && self.maximizeHot_ != hot) {
            self.maximizeHot_ = hot;
            if (hot) {
                TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE | TME_NONCLIENT, window, 0};
                TrackMouseEvent(&tracking);
            }
            InvalidateRect(self.maximize_, nullptr, FALSE);
        }
        break; // Keep native maximize tracking and Snap Layouts.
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
    case WM_DISPLAYCHANGE: case WM_DWMCOMPOSITIONCHANGED:
        self.applyFrame();
        break;
    case WM_DPICHANGED:
        self.applyFrame();
        self.arrange();
        break;
    case WM_SIZE:
        if (wparam != SIZE_MINIMIZED) self.arrange();
        break;
    case WM_NCACTIVATE:
        self.active_ = wparam != 0;
        for (const auto control : {self.caption_, self.maximize_, self.close_})
            if (control) InvalidateRect(control, nullptr, FALSE);
        return DefSubclassProc(window, message, wparam, -1);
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
