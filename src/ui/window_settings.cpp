#include "window.h"
#include "resource.h"
#include "updates.h"
#include "settings_draft.h"
#include "settings_schema.h"
#include "setting_limits.h"

#include <commctrl.h>
#include <commdlg.h>
#include <windowsx.h>
#include <algorithm>
#include <cwchar>
#include <string_view>
#include <utility>

namespace still {
namespace {
using Text = std::wstring;
constexpr UINT_PTR PreviewTimer = 1;
constexpr int Navigation = 100, Apply = 101, Status = 103, Browse = 104, OpenFile = 105,
              ReloadFile = 106, ProfileList = 107, NewProfile = 108, CopyProfile = 109, DeleteProfile = 110,
              ShortcutList = 111, Record = 112, Preview = 113, BrowseBash = 114, CreateDefaults = 115,
              CustomizeColors = 116, ColorRole = 117, ResetColors = 118, PresetColor = 119, ExportTheme = 120, FontList = 121, FontScheme = 122,
              CheckNow = 123, Filter = 124, DisableBinding = 125, SetDefault = 126, Advanced = 127, ImportFile = 128,
              FirstField = 200, ResetBase = 300, StepBase = 400;
using namespace settings_schema;

bool rebuildsPage(int id) {
    return id == NewProfile || id == CopyProfile || id == DeleteProfile || id == Advanced ||
           id == SetDefault || id == CustomizeColors || id == ResetColors || (id >= ResetBase && id < StepBase);
}

Text getText(HWND control) {
    Text text(static_cast<size_t>(GetWindowTextLengthW(control)) + 1, L'\0');
    text.resize(GetWindowTextW(control, text.data(), static_cast<int>(text.size())));
    return text;
}


bool profileNameValid(const Text& name) {
    return !name.empty() && name.size() <= 128 && name.find_first_of(L"[]\r\n") == name.npos &&
           name.front() != L' ' && name.front() != L'\t' && name.back() != L' ' && name.back() != L'\t';
}

struct Control {
    HWND window;
    RECT position;
};

class SettingsWindow : private SettingsDraft {
public:
    SettingsWindow(HWND owner, const Config& config) : owner(owner), theme(config) {}
    ~SettingsWindow() {
        if (brush) DeleteObject(brush);
        if (fieldBrush) DeleteObject(fieldBrush);
        if (activeFieldBrush) DeleteObject(activeFieldBrush);
        if (headingFont) DeleteObject(headingFont);
        if (previewDc) DeleteDC(previewDc);
        if (previewBitmap) DeleteObject(previewBitmap);
    }

    HWND window = nullptr;
    bool recording = false;

    void navigate(SettingsTarget target) {
        if (target == SettingsTarget::Default) return;
        const auto next = target == SettingsTarget::Profiles ? Page::Profiles : Page::File;
        SendMessageW(navigation, LB_SETCURSEL, static_cast<WPARAM>(next), 0);
        command(Navigation, LBN_SELCHANGE);
    }

    void initialize(HWND dialog) {
        window = dialog;
        setDialogIcon(window);
        std::wstring error;
        defaults = parseConfig(ConfigDocument{}, error, false).value_or(Config{});
        if (auto document = readConfigDocument(configPath(), error)) {
            missingFile = !document->exists;
            source = std::move(*document);
        }
        updateTheme();
        chrome.attach(window, theme, highContrast, FrameMaterial::Mica);

        navigation = control(L"ListBox", L"", Navigation,
            WS_TABSTOP | LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT, 11, 16, 107, 248);
        SetWindowSubclass(navigation, navigationProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
        SendMessageW(navigation, LB_SETITEMHEIGHT, 0, scale(ChromeMetrics::compactHeight));
        for (const auto* label : pages) SendMessageW(navigation, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
        SendMessageW(navigation, LB_SETCURSEL, 0, 0);
        status = control(L"Static", L"", Status, 0, ContentLeft, 267, 301, 13);
        control(L"Static", L"↺  Reset to default", -1, 0, 14, 290, 112, 14);
        button(L"&Apply", Apply, 245, 287, 60);
        button(L"&OK", IDOK, 311, 287, 60);
        button(L"&Cancel", IDCANCEL, 377, 287, 60);
        SendMessageW(window, DM_SETDEFID, IDOK, 0);
        createPage();
        setStatus(error);
    }

    void updateTheme() {
        highContrast = highContrastEnabled();
        palette = ChromePalette(theme, highContrast);
        paper = winColor(palette.panel);
        field = winColor(palette.field);
        ink = winColor(palette.ink);
        const auto updateBrush = [](HBRUSH& current, COLORREF color) {
            LOGBRUSH info{};
            if (current && GetObjectW(current, sizeof(info), &info) && info.lbColor == color) return;
            if (auto replacement = CreateSolidBrush(color)) {
                if (current) DeleteObject(current);
                current = replacement;
            }
        };
        updateBrush(brush, paper);
        updateBrush(fieldBrush, field);
        updateBrush(activeFieldBrush, winColor(palette.editor(true, true, false).fill));
        chrome.update(theme, highContrast);
        previewDirty = true;
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
    }

    void refresh(const Text& message) {
        if (loading) return;
        if (!capture()) return;
        Text error;
        if (const auto latest = readConfigDocument(configPath(), error)) {
            // Keep each edit's original value for conflict detection. Refresh the other fields.
            missingFile = !latest->exists;
            source = *latest;
        }
        if (auto config = Window::settingsConfig(owner)) {
            detectedProfiles.clear();
            profilesDetected = false;
            theme = std::move(*config);
            updateTheme();
        }
        rebuild();
        setStatus(message);
    }

    bool key(const MSG& message) {
        if (!recording || (message.message != WM_KEYDOWN && message.message != WM_SYSKEYDOWN)) return false;
        if (message.wParam == VK_ESCAPE) {
            recording = false;
            setStatus(L"Shortcut recording canceled.");
            return true;
        }
        if (auto chord = shortcutChord(message.wParam, modifiers()); !chord.empty()) {
            recording = false;
            SetWindowTextW(fields[1], chord.c_str());
            SetFocus(fields[1]);
        }
        return true;
    }

    INT_PTR handle(UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_COMMAND:
            // The native button still uses its HWND after BN_CLICKED returns (including during BM_CLICK).
            // Let it finish before rebuilding the page destroys the sending control.
            if (lparam && HIWORD(wparam) == BN_CLICKED && rebuildsPage(LOWORD(wparam))) {
                if (!loading && !PostMessageW(window, SettingsPageCommand, wparam, lparam))
                    setStatus(L"Could not queue the settings action. Try again.");
                return TRUE;
            }
            if (lparam && (HIWORD(wparam) == CBN_CLOSEUP || HIWORD(wparam) == CBN_DROPDOWN))
                InvalidateRect(reinterpret_cast<HWND>(lparam), nullptr, FALSE);
            command(LOWORD(wparam), HIWORD(wparam));
            return TRUE;
        case SettingsPageCommand:
            // A page change can replace the button with another control using the same ID.
            if (lparam && GetDlgItem(window, LOWORD(wparam)) == reinterpret_cast<HWND>(lparam))
                command(LOWORD(wparam), BN_CLICKED);
            return TRUE;
        case WM_CLOSE: close(); return TRUE;
        case WM_TIMER:
            if (wparam != PreviewTimer) return FALSE;
            updatePreview();
            return TRUE;
        case WM_FONTCHANGE:
            families.clear();
            break;
        case WM_SETTINGCHANGE:
        case WM_SYSCOLORCHANGE:
        case WM_THEMECHANGED:
            updateTheme();
            break;
        case WM_DPICHANGED:
            PostMessageW(window, WM_APP + 1, 0, 0);
            break;
        case WM_APP + 2: {
            const auto picker = GetDlgItem(window, FontList);
            COMBOBOXINFO info{sizeof(info)};
            RECT fieldRect{}, listRect{};
            if (picker && SendMessageW(picker, CB_GETDROPPEDSTATE, 0, 0) && GetComboBoxInfo(picker, &info) &&
                info.hwndList && GetWindowRect(fields.front(), &fieldRect) && GetWindowRect(info.hwndList, &listRect))
                SetWindowPos(info.hwndList, nullptr, fieldRect.left, listRect.top, 0, 0,
                             SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER);
            return TRUE;
        }
        case WM_APP + 1:
            setDialogIcon(window);
            SendMessageW(navigation, LB_SETITEMHEIGHT, 0, scale(ChromeMetrics::compactHeight));
            updateHeading();
            for (const auto& child : fixed) place(child);
            for (const auto& child : pageControls) place(child);
            updatePreview();
            break;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            const auto dc = BeginPaint(window, &paint);
            const auto preview = previewRect();
            RECT clipped{};
            if (dc && IntersectRect(&clipped, &preview, &paint.rcPaint)) drawPreview(dc, preview);
            EndPaint(window, &paint);
            return TRUE;
        }
        case WM_ERASEBKGND: {
            const auto dc = reinterpret_cast<HDC>(wparam);
            RECT client{}, divider{11, 281, 437, 281};
            GetClientRect(window, &client);
            FillRect(dc, &client, brush);
            MapDialogRect(window, &divider);
            OffsetRect(&divider, 0, chrome.height());
            divider.bottom = divider.top + 1;
            const auto previous = SetDCBrushColor(dc, winColor(palette.edge));
            FillRect(dc, &divider, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            SetDCBrushColor(dc, previous);
            return TRUE;
        }
        case WM_CTLCOLORDLG:
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX: {
            const auto child = reinterpret_cast<HWND>(lparam);
            if ((message == WM_CTLCOLORSTATIC || message == WM_CTLCOLOREDIT) && isEdit(child)) {
                auto dc = reinterpret_cast<HDC>(wparam);
                const auto colors = editorColors(child);
                SetTextColor(dc, winColor(colors.ink));
                SetBkColor(dc, winColor(colors.fill));
                return reinterpret_cast<INT_PTR>(colors.fill == palette.field ? fieldBrush : activeFieldBrush);
            }
            auto dc = reinterpret_cast<HDC>(wparam);
            const bool editable = message == WM_CTLCOLOREDIT || (message == WM_CTLCOLORLISTBOX && child != navigation) ||
                                  isEdit(reinterpret_cast<HWND>(lparam));
            SetTextColor(dc, ink);
            SetBkColor(dc, editable ? field : paper);
            return reinterpret_cast<INT_PTR>(editable ? fieldBrush : brush);
        }
        case WM_DRAWITEM: {
            const auto& item = *reinterpret_cast<DRAWITEMSTRUCT*>(lparam);
            if (item.CtlID == Preview) drawPreview(item.hDC, item.rcItem);
            else if (item.CtlType == ODT_COMBOBOX && (item.itemState & ODS_COMBOBOXEDIT))
                drawSelector(item.hwndItem, item.hDC);
            else if (item.CtlType == ODT_COMBOBOX || item.CtlType == ODT_LISTBOX) drawChoice(item);
            else if (item.CtlType == ODT_BUTTON) drawDialogButton(item, palette, item.CtlID == IDOK);
            else return FALSE;
            return TRUE;
        }
        }
        return FALSE;
    }

private:
    int scale(int dip) const { return pixels(dip, GetDpiForWindow(window)); }

    static bool isEdit(HWND control) {
        wchar_t name[8]{};
        return GetClassNameW(control, name, static_cast<int>(std::size(name))) && _wcsicmp(name, L"Edit") == 0;
    }

    void updateHeading() {
        if (headingFont) DeleteObject(headingFont);
        LOGFONTW font{};
        const auto base = reinterpret_cast<HFONT>(SendMessageW(window, WM_GETFONT, 0, 0));
        GetObjectW(base, sizeof(font), &font);
        font.lfHeight = -scale(22);
        font.lfWeight = FW_SEMIBOLD;
        headingFont = CreateFontIndirectW(&font);
        if (heading) SendMessageW(heading, WM_SETFONT, reinterpret_cast<WPARAM>(headingFont), TRUE);
    }

    void place(const Control& child) const {
        auto rectangle = child.position;
        MapDialogRect(window, &rectangle);
        OffsetRect(&rectangle, 0, chrome.height());
        wchar_t klass[16]{};
        GetClassNameW(child.window, klass, static_cast<int>(std::size(klass)));
        if (_wcsicmp(klass, L"ComboBox") == 0) {
            RECT fieldSize{0, 0, 0, FieldHeight};
            MapDialogRect(window, &fieldSize);
            SendMessageW(child.window, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1),
                         std::max(1L, fieldSize.bottom - scale(6)));
            SendMessageW(child.window, CB_SETITEMHEIGHT, 0, scale(ChromeMetrics::compactHeight));
        } else if (_wcsicmp(klass, L"ListBox") == 0 && GetDlgCtrlID(child.window) != Navigation) {
            const int rows = GetDlgCtrlID(child.window) == ProfileList ? 4 : 8;
            const int height = std::max(1L, (rectangle.bottom - rectangle.top) / rows);
            rectangle.bottom = rectangle.top + rows * height;
            SendMessageW(child.window, LB_SETITEMHEIGHT, 0, height);
        } else if (isEdit(child.window)) {
            SendMessageW(child.window, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(scale(ChromeMetrics::gap), scale(ChromeMetrics::gap)));
        }
        SetWindowPos(child.window, nullptr, rectangle.left, rectangle.top, rectangle.right - rectangle.left,
                     rectangle.bottom - rectangle.top, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    HWND control(const wchar_t* klass, const wchar_t* label, int id, DWORD style, int x, int y, int w, int h) {
        const auto visibility = dynamic ? 0 : WS_VISIBLE;
        const bool edit = _wcsicmp(klass, L"Edit") == 0;
        if (edit) style &= ~WS_BORDER;
        const auto child = CreateWindowExW(0, klass, label, WS_CHILD | visibility | style, 0, 0, 0, 0,
                                           window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
        SendMessageW(child, WM_SETFONT, SendMessageW(window, WM_GETFONT, 0, 0), FALSE);
        if (edit) {
            styleChromeEdit(child, palette);
            trackChromeHover(child);
            if (style & ES_MULTILINE) styleChromeScroll(child, palette);
            SetWindowSubclass(child, editProcedure, 2, reinterpret_cast<DWORD_PTR>(this));
        } else if (_wcsicmp(klass, L"Static") == 0) {
            styleChromeLabel(child);
        }
        auto& controls = dynamic ? pageControls : fixed;
        controls.push_back({child, {x, y, x + w, y + h}});
        place(controls.back());
        return child;
    }

    HWND button(const wchar_t* label, int id, int x, int y, int w) {
        auto child = control(L"Button", label, id, WS_TABSTOP | BS_OWNERDRAW, x, y, w, FieldHeight);
        styleChromeButton(child);
        return child;
    }

    HWND selector(int id, int x = FieldLeft, int y = 0, int width = FieldWidth) {
        const auto child = control(L"ComboBox", L"", id,
            WS_TABSTOP | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS,
            x, y, width, 132);
        trackChromeHover(child);
        SetWindowSubclass(child, selectorProcedure, 2, reinterpret_cast<DWORD_PTR>(this));
        COMBOBOXINFO info{sizeof(info)};
        if (GetComboBoxInfo(child, &info)) styleChromeScroll(info.hwndList, palette, ScrollControl::Dropdown);
        return child;
    }

    static LRESULT CALLBACK navigationProcedure(HWND list, UINT message, WPARAM wparam, LPARAM lparam,
                                                 UINT_PTR id, DWORD_PTR data) {
        auto& settings = *reinterpret_cast<SettingsWindow*>(data);
        if (message == WM_MOUSEMOVE || message == WM_MOUSELEAVE) {
            int next = LB_ERR;
            if (message == WM_MOUSEMOVE) {
                const auto hit = SendMessageW(list, LB_ITEMFROMPOINT, 0, lparam);
                RECT row{};
                if (!HIWORD(hit) && SendMessageW(list, LB_GETITEMRECT, LOWORD(hit), reinterpret_cast<LPARAM>(&row)) != LB_ERR &&
                    PtInRect(&row, {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)})) next = LOWORD(hit);
            }
            if (next != settings.hotPage) {
                if (settings.hotPage == LB_ERR) {
                    TRACKMOUSEEVENT leave{sizeof(leave), TME_LEAVE, list, 0};
                    TrackMouseEvent(&leave);
                }
                for (int index : {settings.hotPage, next}) {
                    RECT row{};
                    if (index != LB_ERR && SendMessageW(list, LB_GETITEMRECT, index, reinterpret_cast<LPARAM>(&row)) != LB_ERR)
                        InvalidateRect(list, &row, FALSE);
                }
                settings.hotPage = next;
            }
        }
        if (message == WM_NCDESTROY) RemoveWindowSubclass(list, navigationProcedure, id);
        return DefSubclassProc(list, message, wparam, lparam);
    }

    static LRESULT CALLBACK selectorProcedure(HWND combo, UINT message, WPARAM wparam, LPARAM lparam,
                                               UINT_PTR id, DWORD_PTR data) {
        auto& settings = *reinterpret_cast<SettingsWindow*>(data);
        if (message == WM_ERASEBKGND) return TRUE; // drawSelector paints the entire client area.
        if (message == WM_PAINT) {
            PAINTSTRUCT paint{};
            const auto dc = BeginPaint(combo, &paint);
            if (dc) settings.drawSelector(combo, dc);
            EndPaint(combo, &paint);
            return 0;
        }
        if (message == WM_PRINTCLIENT) {
            settings.drawSelector(combo, reinterpret_cast<HDC>(wparam));
            return 0;
        }
        if (message == WM_NCDESTROY) RemoveWindowSubclass(combo, selectorProcedure, id);
        const auto result = DefSubclassProc(combo, message, wparam, lparam);
        if (message == WM_SETFOCUS || message == WM_KILLFOCUS || message == WM_ENABLE ||
            message == CB_SHOWDROPDOWN || message == CB_SETCURSEL || message == WM_KEYDOWN ||
            message == WM_MOUSEWHEEL || message == WM_LBUTTONUP || message == WM_LBUTTONDOWN)
            InvalidateRect(combo, nullptr, FALSE);
        return result;
    }

    static LRESULT CALLBACK editProcedure(HWND edit, UINT message, WPARAM wparam, LPARAM lparam,
                                           UINT_PTR id, DWORD_PTR data) {
        auto& settings = *reinterpret_cast<SettingsWindow*>(data);
        if (message == WM_NCPAINT) {
            settings.drawEditFrame(edit);
            // Layer the themed scrollbar over the field fill.
            if (GetWindowLongPtrW(edit, GWL_STYLE) & ES_MULTILINE)
                return DefSubclassProc(edit, message, wparam, lparam);
            return 0;
        }
        const bool trackHover = message == WM_MOUSEMOVE || message == WM_MOUSELEAVE;
        const bool wasHovered = trackHover && chromeButtonHovered(edit);
        if (message == WM_NCDESTROY) RemoveWindowSubclass(edit, editProcedure, id);
        const auto result = DefSubclassProc(edit, message, wparam, lparam);
        if (message == WM_NCCALCSIZE) {
            auto& client = wparam ? reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam)->rgrc[0] :
                                    *reinterpret_cast<RECT*>(lparam);
            if (GetWindowLongPtrW(edit, GWL_STYLE) & ES_MULTILINE) {
                client.top += settings.scale(5);
                client.bottom -= settings.scale(5);
            } else if (const auto dc = GetDC(edit)) {
                const auto font = reinterpret_cast<HFONT>(SendMessageW(edit, WM_GETFONT, 0, 0));
                const auto previous = font ? SelectObject(dc, font) : nullptr;
                TEXTMETRICW metrics{};
                if (GetTextMetricsW(dc, &metrics)) {
                    const auto inset = std::max(1L, (client.bottom - client.top - metrics.tmHeight) / 2);
                    client.top += inset;
                    client.bottom -= inset;
                }
                if (previous) SelectObject(dc, previous);
                ReleaseDC(edit, dc);
            }
            ++client.left;
            --client.right;
        } else if (message == WM_SETFOCUS || message == WM_KILLFOCUS || message == WM_ENABLE ||
                   (trackHover && wasHovered != chromeButtonHovered(edit))) {
            RedrawWindow(edit, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME | RDW_ERASE);
        }
        return result;
    }

    ControlColors editorColors(HWND control, bool open = false) const {
        return palette.editor(IsWindowEnabled(control) != FALSE, chromeButtonHovered(control),
                              open || GetFocus() == control);
    }

    void drawEditFrame(HWND edit) const {
        const auto dc = GetWindowDC(edit);
        if (!dc) return;
        RECT frame{}, client{};
        GetWindowRect(edit, &frame);
        GetClientRect(edit, &client);
        MapWindowPoints(edit, HWND_DESKTOP, reinterpret_cast<POINT*>(&client), 2);
        OffsetRect(&client, -frame.left, -frame.top);
        OffsetRect(&frame, -frame.left, -frame.top);
        ExcludeClipRect(dc, client.left, client.top, client.right, client.bottom);
        FillRect(dc, &frame, brush);
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(DC_PEN));
        const auto colors = editorColors(edit);
        SetDCBrushColor(dc, winColor(colors.fill));
        SetDCPenColor(dc, winColor(colors.edge));
        RoundRect(dc, frame.left, frame.top, frame.right, frame.bottom, scale(2 * ChromeMetrics::fieldRadius), scale(2 * ChromeMetrics::fieldRadius));
        ReleaseDC(edit, dc);
    }

    static Text itemText(HWND control, int index, UINT length, UINT text) {
        if (index < 0) return {};
        const auto count = SendMessageW(control, length, index, 0);
        if (count <= 0) return {};
        Text value(static_cast<size_t>(count) + 1, L'\0');
        SendMessageW(control, text, index, reinterpret_cast<LPARAM>(value.data()));
        value.resize(static_cast<size_t>(count));
        return value;
    }

    void drawColorSample(HDC dc, RECT& label, size_t index) const {
        if (index >= ThemeColorCount || highContrast) return;
        const int side = scale(12), top = (label.top + label.bottom - side) / 2;
        const auto saved = SaveDC(dc);
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(DC_PEN));
        SetDCBrushColor(dc, winColor(themeColorAt(previewStyle, index)));
        SetDCPenColor(dc, winColor(palette.edge));
        RoundRect(dc, label.left, top, label.left + side, top + side, scale(4), scale(4));
        RestoreDC(dc, saved);
        label.left += side + scale(ChromeMetrics::gap);
    }

    void drawSelector(HWND combo, HDC dc) const {
        RECT rect{};
        GetClientRect(combo, &rect);
        const bool open = SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0) != 0;
        const auto colors = editorColors(combo, open);
        const auto edge = winColor(colors.edge);
        const auto textColor = winColor(colors.ink);
        const int saved = SaveDC(dc);
        FillRect(dc, &rect, brush);
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(DC_PEN));
        SetDCBrushColor(dc, winColor(colors.fill));
        SetDCPenColor(dc, edge);
        RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, scale(2 * ChromeMetrics::fieldRadius), scale(2 * ChromeMetrics::fieldRadius));
        SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(combo, WM_GETFONT, 0, 0)));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, textColor);
        auto label = rect;
        label.left += scale(9);
        label.right -= scale(ChromeMetrics::compactHeight);
        const auto index = static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
        if (GetDlgCtrlID(combo) == ColorRole && index >= 0) drawColorSample(dc, label, index);
        const auto value = index == CB_ERR ? getText(combo) : itemText(combo, index, CB_GETLBTEXTLEN, CB_GETLBTEXT);
        DrawTextW(dc, value.c_str(), -1, &label, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SetDCPenColor(dc, textColor);
        const int x = rect.right - scale(14), y = (rect.bottom + rect.top) / 2;
        const int offset = scale(4), bend = open ? -scale(2) : scale(2);
        POINT arrow[]{{x - offset, y - bend}, {x, y + bend}, {x + offset, y - bend}};
        Polyline(dc, arrow, static_cast<int>(std::size(arrow)));
        RestoreDC(dc, saved);
    }

    void drawChoice(const DRAWITEMSTRUCT& item) const {
        const bool navigationItem = item.CtlID == Navigation;
        const bool selected = item.itemID != static_cast<UINT>(-1) && (item.itemState & ODS_SELECTED);
        const bool focused = (item.itemState & ODS_FOCUS) != 0;
        const auto dc = item.hDC;
        auto rect = item.rcItem;
        FillRect(dc, &rect, navigationItem ? brush : fieldBrush);
        const int saved = SaveDC(dc);
        const bool hot = navigationItem && hotPage >= 0 && item.itemID == static_cast<UINT>(hotPage);
        if (selected || hot) {
            InflateRect(&rect, -scale(3), -scale(2));
            SelectObject(dc, GetStockObject(DC_BRUSH));
            SelectObject(dc, GetStockObject(NULL_PEN));
            SetDCBrushColor(dc, winColor(selected ? palette.selected : palette.hover));
            if (focused) {
                SelectObject(dc, GetStockObject(DC_PEN));
                SetDCPenColor(dc, winColor(highContrast ? palette.selectedInk : palette.focus));
            }
            const int diameter = scale(2 * ChromeMetrics::fieldRadius);
            RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, diameter, diameter);
            if (navigationItem && selected) {
                SetDCBrushColor(dc, winColor(highContrast ? palette.selectedInk : palette.focus));
                const RECT mark{rect.left + scale(3), rect.top + scale(5), rect.left + scale(5), rect.bottom - scale(5)};
                FillRect(dc, &mark, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            }
        }
        rect = item.rcItem;
        rect.left += scale(navigationItem ? 14 : 10);
        rect.right -= scale(ChromeMetrics::gap);
        if (item.CtlID == ColorRole) drawColorSample(dc, rect, item.itemID);
        const bool list = item.CtlType == ODT_LISTBOX;
        auto label = itemText(item.hwndItem, static_cast<int>(item.itemID),
            list ? LB_GETTEXTLEN : CB_GETLBTEXTLEN, list ? LB_GETTEXT : CB_GETLBTEXT);
        SetTextColor(dc, selected || hot ? winColor(palette.selectedInk) : ink);
        SetBkMode(dc, TRANSPARENT);
        if (const auto split = label.rfind(L'\t'); list && split != Text::npos) {
            auto hint = rect;
            hint.left = rect.left + (rect.right - rect.left) / 2;
            SetTextColor(dc, selected ? winColor(palette.selectedInk) : winColor(palette.muted));
            DrawTextW(dc, label.c_str() + split + 1, -1, &hint, DT_SINGLELINE | DT_RIGHT | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
            rect.right = hint.left - scale(4);
            label.resize(split);
            SetTextColor(dc, selected ? winColor(palette.selectedInk) : ink);
        }
        DrawTextW(dc, label.c_str(), -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        RestoreDC(dc, saved);
    }

    std::vector<Text> profileNames() const {
        std::vector<Text> names;
        for (const auto& item : theme.profiles) {
            const auto* edit = findEdit(L"profile:" + item.name, L"executable");
            if (!edit || edit->after) names.push_back(item.name);
        }
        for (const auto& edit : edits) {
            if (edit.section.size() <= 8 || _wcsnicmp(edit.section.c_str(), L"profile:", 8) != 0 ||
                !same(edit.key, L"executable") || !edit.after) continue;
            auto name = edit.section.substr(8);
            if (std::ranges::none_of(names, [&](const auto& existing) { return same(name, existing); }))
                names.push_back(std::move(name));
        }
        return names;
    }

    std::vector<Text> availableProfiles() const {
        auto names = profileNames();
        for (const auto& detected : detectedProfiles)
            if (std::ranges::none_of(names, [&](const auto& name) { return same(name, detected.name); }))
                names.push_back(detected.name);
        return names;
    }

    bool populateResource(HWND entry, const Field& spec, const Text& value) const {
        if (spec.choices == Choices::Static) return false;
        SendMessageW(entry, CB_RESETCONTENT, 0, 0);
        const auto populate = [&](const auto& entries) {
            for (const auto& item : entries) {
                const auto label = item.label + (item.builtin ? L"" : L" (user)");
                const auto index = SendMessageW(entry, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
                if (same(value, item.key)) SendMessageW(entry, CB_SETCURSEL, index, 0);
            }
        };
        if (spec.choices == Choices::Keymaps) populate(theme.keymaps->entries);
        else populate(theme.themes->entries);
        return true;
    }

    Text selectedFontProfile() const {
        if (const auto* edit = findEdit(Text(TerminalSection), L"font-profile"))
            return edit->after.value_or(L"default");
        return theme.fontProfile;
    }

    void populateFonts() {
        if (auto list = GetDlgItem(window, FontScheme)) {
            SendMessageW(list, CB_RESETCONTENT, 0, 0);
            const auto selected = selectedFontProfile();
            for (const auto& profile : theme.fonts->profiles) {
                const auto index = SendMessageW(list, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(profile.label.c_str()));
                if (same(profile.key, selected)) SendMessageW(list, CB_SETCURSEL, index, 0);
            }
        }
        if (fontFiles != theme.fonts->files) {
            fontFiles = theme.fonts->files;
            families.clear();
            SendDlgItemMessageW(window, FontList, CB_RESETCONTENT, 0, 0);
        }
    }

    void refreshFields() {
        loading = true;
        if (page == Page::Appearance) populateFonts();
        for (size_t i = 0; i < fields.size(); ++i) {
            if (!fields[i]) continue;
            initial[i] = fieldValue(i);
            if (populateResource(fields[i], specs[i], initial[i])) continue;
            if (initial[i] == readField(i)) continue;
            if (specs[i].options == toggle) {
                SendMessageW(fields[i], BM_SETCHECK, initial[i] == L"on" ? BST_CHECKED : BST_UNCHECKED, 0);
            } else if (const auto options = specs[i].options) {
                for (int index = 0; options[index]; ++index) {
                    if (same(initial[i], options[index])) SendMessageW(fields[i], CB_SETCURSEL, index, 0);
                }
            } else {
                SetWindowTextW(fields[i], initial[i].c_str());
            }
        }
        loading = false;
        updatePreview();
        updateActions();
    }

    void rebuild() {
        // Reset, save and external reload keep the same Appearance controls and focus.
        if (page == Page::Appearance && fields.size() == std::size(appearance) + (customizeColors ? 1 : 0)) {
            refreshFields();
            return;
        }
        const auto focus = GetFocus();
        const int id = focus && IsChild(window, focus) ? GetDlgCtrlID(focus) : 0;
        createPage();
        if (auto restored = GetDlgItem(window, id); id && restored && IsWindowEnabled(restored)) SetFocus(restored);
        else if (id) SetFocus(navigation);
    }

    void createPage() {
        KillTimer(window, PreviewTimer);
        loading = true;
        recording = false;
        const auto oldPreview = previewRect();
        if (!IsRectEmpty(&oldPreview)) InvalidateRect(window, &oldPreview, TRUE);
        for (const auto& child : pageControls) DestroyWindow(child.window);
        pageControls.clear();
        fields.clear();
        initial.clear();
        specs = {};
        dynamic = true;
        heading = control(L"Static", pages[static_cast<size_t>(page)], -1, 0, ContentLeft, 13, 300, 23);
        if (headingFont) SendMessageW(heading, WM_SETFONT, reinterpret_cast<WPARAM>(headingFont), TRUE);
        else updateHeading();
        if (page == Page::Appearance) {
            specs = appearance;
            buildFields(43, 0, 4);
            button(customizeColors ? L"Back to &appearance" : L"&Customize colors…", CustomizeColors, ContentLeft, 64, 100);
            if (!customizeColors) {
                button(L"Save theme &copy", ExportTheme, FieldLeft, 64, 100);
                control(L"Static", L"Font &profile", -1, 0, ContentLeft, 93, LabelWidth, 13);
                selector(FontScheme, FieldLeft, 90);
                buildFields(111, 0, 0, 4);
                const auto fonts = selector(FontList, FieldLeft + 174, 111, 23);
                SendMessageW(fonts, CB_SETDROPPEDWIDTH, scale(340), 0);
                populateFonts();
            } else {
                SetWindowTextW(heading, L"Theme colors");
                control(L"Static", L"Color &role", -1, 0, ContentLeft, 97, LabelWidth, 13);
                const auto role = selector(ColorRole, FieldLeft, 94);
                for (const auto& roleField : ThemeColorFields)
                    SendMessageW(role, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(roleField.label));
                for (const auto* name : AnsiColorNames) {
                    const auto label = Text(L"ANSI · ") + name;
                    SendMessageW(role, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
                }
                SendMessageW(role, CB_SETCURSEL, colorRole, 0);
                std::ranges::copy(appearance, colorSpecs.begin());
                specs = colorSpecs;
                updateColorSpec();
                buildFields(117, 0, std::size(appearance));
                button(L"Reset all &colors", ResetColors, ContentLeft, 146, 100);
            }
            control(L"Static", customizeColors ? L"" : L"Terminal preview", customizeColors ? PresetColor : -1,
                    0, customizeColors ? FieldLeft : ContentLeft, customizeColors ? 149 : 197, 197, 13);
            control(L"Static", L"", Preview, SS_OWNERDRAW, ContentLeft, 213, 302, 51);
            updatePreview();
        } else if (page == Page::General) {
            detectProfiles();
            specs = general;
            buildFields(43);
            button(L"&Browse…", Browse, 377, 64, 60);
            control(L"Static", L"New tabs inherit the active folder when the shell reports it. "
                    L"A profile can specify its own starting folder.", -1, 0, ContentLeft, 144, 300, 32);
            control(L"Static", L"Automatic titles follow the focused pane. Renaming a tab overrides this setting.",
                    -1, 0, ContentLeft, 183, 300, 32);
        } else if (page == Page::Updates) {
            specs = updates;
            buildFields(43);
            control(L"Static", L"Still Terminal  " STILL_VERSION, -1, 0, ContentLeft, 108, 300, 15);
            button(L"Check for &updates…", CheckNow, ContentLeft, 130, 125);
            control(L"Static", L"Manual checks use the saved update channel.", -1, 0, ContentLeft, 157, 302, 22);
        } else if (page == Page::Interaction) {
            specs = interaction;
            buildFields(43);
            control(L"Static", L"Clipboard permissions apply to programs in new sessions. "
                    L"Individual profiles can override them.", -1, 0, ContentLeft, 122, 302, 32);
        } else if (page == Page::Terminal) {
            specs = terminal;
            buildFields(43);
            control(L"Static", L"Scrollback, shell integration and image previews apply to new sessions.",
                    -1, 0, ContentLeft, 165, 302, 26);
        } else if (page == Page::Profiles) {
            buildProfiles();
        } else if (page == Page::Shortcuts) {
            specs = shortcut;
            buildFields(43, 0, 0, 1);
            const auto filter = control(L"Edit", L"", Filter, WS_TABSTOP | ES_AUTOHSCROLL, ContentLeft, 65, 302, FieldHeight);
            SendMessageW(filter, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Search actions or shortcuts"));
            choiceList(ShortcutList, 87, 302, 117);
            buildFields(211, 0, 1);
            button(L"&Record", Record, FieldLeft, 234, 92);
            button(L"&Disable", DisableBinding, 339, 234, 98);
            filterActions();
        } else {
            control(L"Edit", configPath().c_str(), -1, WS_TABSTOP | WS_BORDER | ES_READONLY | ES_AUTOHSCROLL,
                    ContentLeft, 43, 302, FieldHeight);
            button(L"&Open in Notepad", OpenFile, ContentLeft, 68, 97);
            button(L"&Reload now", ReloadFile, 239, 68, 84);
            EnableWindow(button(L"&Create defaults", CreateDefaults, 331, 68, 106), missingFile);
            button(L"&Import legacy INI…", ImportFile, ContentLeft, 94, 116);
        }
        showPageControls(0);
    }

    void showPageControls(size_t first) {
        dynamic = false;
        updateActions();
        // Show the page after its controls are styled, populated, and positioned.
        auto after = first ? pageControls[first - 1].window : navigation;
        for (const auto& child : std::span(pageControls).subspan(first)) {
            if (GetDlgCtrlID(child.window) == Preview) continue;
            SetWindowPos(child.window, after, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOREDRAW);
            after = child.window;
        }
        loading = false;
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
    }

    void loadAction(size_t next) {
        action = next;
        recording = false;
        initial[1] = fieldValue(1);
        const auto cue = fieldCue(1);
        const auto previous = std::exchange(loading, true);
        SetWindowTextW(fields[1], initial[1].c_str());
        SendMessageW(fields[1], EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(cue.c_str()));
        loading = previous;
        updateActions();
    }

    void filterActions() {
        const auto list = GetDlgItem(window, ShortcutList);
        if (!list || fields.size() != 2) return;
        const auto query = getText(GetDlgItem(window, Filter));
        const auto* style = theme.keymaps->find(readField(0));
        if (!style) return;
        auto overrides = draftSection(L"shortcuts");
        const Text current(shortcutName(action));
        std::erase_if(overrides, [&](const auto& entry) { return same(entry.first, current); });
        const auto pending = readField(1);
        if (!pending.empty()) overrides.emplace_back(current, pending);
        const auto bindings = readBindings(overrides);
        const auto top = SendMessageW(list, LB_GETTOPINDEX, 0, 0);
        SendMessageW(list, LB_RESETCONTENT, 0, 0);
        int selected = -1;
        for (size_t i = 0; i < std::size(commandRegistry); ++i) {
            const auto& definition = commandRegistry[i];
            if (definition.context == CommandContext::Menu) continue;
            auto label = Text(definition.label);
            const auto command = definition.action;
            auto hint = actionHint(*style, bindings, command);
            const auto custom = std::ranges::find(bindings, command, &ShortcutBinding::action);
            if (custom != bindings.end()) hint = custom->key ? hint + L"  ·  Custom" : L"Disabled";
            label += L"\t" + (hint.empty() ? Text(L"—") : hint);
            if (!query.empty() &&
                FindStringOrdinal(FIND_FROMSTART, definition.id.data(), -1, query.c_str(), -1, TRUE) < 0 &&
                FindStringOrdinal(FIND_FROMSTART, label.c_str(), -1, query.c_str(), -1, TRUE) < 0)
                continue;
            const auto row = SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
            SendMessageW(list, LB_SETITEMDATA, row, i);
            if (i == action) selected = static_cast<int>(row);
        }
        const bool found = SendMessageW(list, LB_GETCOUNT, 0, 0) > 0;
        for (int id : {FirstField + 1, Record, DisableBinding, ResetBase + 1})
            EnableWindow(GetDlgItem(window, id), found);
        if (found) {
            if (selected < 0) {
                selected = 0;
                captureField(1);
                loadAction(static_cast<size_t>(SendMessageW(list, LB_GETITEMDATA, 0, 0)));
            }
            SendMessageW(list, LB_SETTOPINDEX, top, 0);
            SendMessageW(list, LB_SETCURSEL, selected, 0);
        }
        RedrawWindow(list, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME);
    }

    void checkBinding() {
        const auto value = readField(1);
        const auto parsed = readBinding(Text(shortcutName(action)), value);
        Text message;
        if (!value.empty() && !parsed) message = L"Enter a valid shortcut or use Record.";
        if (parsed && parsed->key) {
            for (const auto& other : readBindings(draftSection(L"shortcuts"))) {
                if (other.action != parsed->action && other.key == parsed->key && other.mods == parsed->mods)
                    message = L"Already assigned to " + Text(shortcutName(static_cast<size_t>(other.action))) + L".";
            }
        }
        setStatus(message);
    }

    HWND choiceList(int id, int y, int width, int height) {
        const auto list = control(L"ListBox", L"", id, WS_TABSTOP | LBS_NOTIFY |
            LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT, ContentLeft, y, width, height);
        styleChromeScroll(list, palette, ScrollControl::Menu);
        return list;
    }

    void detectProfiles() {
        if (!profilesDetected) {
            profilesDetected = true;
            for (const auto shell : BuiltinShells)
                if (availableShellPath(shell, theme, true)) detectedProfiles.push_back(shellProfile(shell));
            for (const auto* name : {CodexProfileName, ClaudeProfileName})
                if (auto detected = detectLaunchProfile(name)) detectedProfiles.push_back(std::move(*detected));
        }
    }

    Text defaultLaunch() const {
        auto value = draftValue(Text(TerminalSection), L"default-profile").value_or(L"");
        return value.empty() ? draftValue(Text(TerminalSection), L"shell").value_or(shellKey(defaults.shell)) : value;
    }

    void setLaunch(const Text& value) {
        if (auto shell = parseShell(value); shell && !draftValue(L"profile:" + value, L"executable")) {
            editValue(Text(TerminalSection), L"shell", shellKey(*shell));
            editValue(Text(TerminalSection), L"default-profile", std::nullopt);
        } else editValue(Text(TerminalSection), L"default-profile", value);
    }

    Text profileKey(const Text& name) const {
        if (std::ranges::any_of(profileNames(), [&](const auto& entry) { return same(entry, name); })) return name;
        for (const auto& item : detectedProfiles)
            if (item.shell && same(item.name, name)) return shellKey(*item.shell);
        return name;
    }

    void buildProfiles() {
        detectProfiles();
        const auto names = availableProfiles();
        if (std::ranges::none_of(names, [&](const auto& name) { return same(name, selectedProfile); }))
            selectedProfile = names.empty() ? Text{} : names.front();
        const auto list = choiceList(ProfileList, 39, 196, 62);
        const auto current = defaultLaunch();
        const auto custom = profileNames();
        for (size_t i = 0; i < names.size(); ++i) {
            const auto key = profileKey(names[i]);
            const bool user = std::ranges::find(custom, names[i]) != custom.end();
            Text label = names[i] + L"\t";
            if (same(current, key)) label += L"✓ ";
            label += user ? L"Custom" : key == names[i] ? L"Detected" : L"Built-in";
            SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
            if (same(names[i], selectedProfile)) SendMessageW(list, LB_SETCURSEL, i, 0);
        }
        button(L"&New", NewProfile, 337, 39, 48);
        EnableWindow(button(L"&Copy", CopyProfile, 389, 39, 48), !selectedProfile.empty());
        button(L"Set as &default", SetDefault, 337, 61, 100);
        button(L"Locate Git Bash…", BrowseBash, 337, 83, 100);
        profileBody = pageControls.size();
        buildProfileBody(customProfile());
    }

    bool customProfile() const {
        return std::ranges::any_of(profileNames(), [&](const auto& name) { return same(name, selectedProfile); });
    }

    void buildProfileBody(bool custom) {
        EnableWindow(GetDlgItem(window, SetDefault), !selectedProfile.empty() &&
                     !same(defaultLaunch(), profileKey(selectedProfile)));
        if (custom) {
            specs = profileFields;
            buildFields(109, 0, 0, 4);
            if (permissions) buildFields(193, 0, 4, ProfileEnvironment);
            else buildFields(193, 0, ProfileEnvironment);
            button(permissions ? L"&Environment" : L"Clipboard &permissions", Advanced, ContentLeft, 242, 128);
            button(L"&Delete", DeleteProfile, 355, 242, 82);
        } else if (!selectedProfile.empty()) {
            const auto found = std::ranges::find_if(detectedProfiles, [&](const auto& item) {
                return same(item.name, selectedProfile);
            });
            if (found != detectedProfiles.end()) {
                const auto executable = found->shell ? shellPath(*found->shell, theme) : found->executable;
                control(L"Static", L"Executable", -1, 0, ContentLeft, 117, 300, 13);
                control(L"Edit", executable.c_str(), -1, WS_TABSTOP | ES_READONLY | ES_AUTOHSCROLL,
                        ContentLeft, 133, 302, FieldHeight);
            }
            control(L"Static", L"Copy this read-only profile to customize it.",
                    -1, 0, ContentLeft, 163, 300, 25);
        }
    }

    Settings effectiveEnvironment() const {
        return draftSection(L"environment:" + selectedProfile);
    }

    Text fieldValue(size_t index) const {
        const auto& spec = specs[index];
        if (page == Page::General && index == 0) return defaultLaunch();
        if (page == Page::Profiles) {
            if (index == 0) return selectedProfile;
            const auto* current = findLaunchProfile(theme, selectedProfile);
            if (index == ProfileEnvironment) {
                Text variables;
                for (const auto& [key, value] : effectiveEnvironment())
                    variables += key + L"=" + value + L"\r\n";
                return variables;
            }
            if (const auto* edit = findEdit(L"profile:" + selectedProfile, spec.key))
                return edit->after.value_or(spec.fallback);
            if (!current) return spec.fallback;
            if (index == 1) return current->executable;
            if (index == 2) return current->arguments;
            if (index == 3) return current->directory;
            if (index == 4 && current->clipboardWrite) return clipboardPolicyName(*current->clipboardWrite);
            if (index == 5 && current->clipboardRead) return clipboardPolicyName(*current->clipboardRead);
            return spec.fallback;
        }
        if (page == Page::Shortcuts && index == 1) {
            const auto name = Text(shortcutName(action));
            if (const auto* edit = findEdit(L"shortcuts", name)) return edit->after.value_or(L"");
            for (const auto& binding : readBindings(theme.shortcuts))
                if (binding.action == static_cast<ShortcutAction>(action))
                    return binding.key ? shortcutChord(binding.key, binding.mods) : L"none";
            return {};
        }
        if (page == Page::Appearance && index < 3) {
            const auto* edit = findEdit(Text(TerminalSection), spec.key);
            if (edit && edit->after && !edit->after->empty()) return *edit->after;
            if (!edit && !findEdit(Text(TerminalSection), L"font-profile")) return terminalValue(theme, spec.key);
            if (const auto* profile = theme.fonts->find(selectedFontProfile())) {
                if (index == 0) return profile->family;
                if (index == 1) return std::to_wstring(profile->size);
                return profile->ligatures ? L"on" : L"off";
            }
        }
        if (page == Page::Appearance && isThemeColorKey(spec.key)) {
            if (const auto* edit = findEdit(Text(TerminalSection), spec.key)) return edit->after.value_or(L"");
            const auto override = std::ranges::find_if(theme.colorOverrides,
                [&](const auto& entry) { return same(entry.first, spec.key); });
            return override == theme.colorOverrides.end() ? Text{} : override->second;
        }
        if (const auto* edit = findEdit(Text(TerminalSection), spec.key))
            return edit->after.value_or(terminalValue(defaults, spec.key));
        const auto value = terminalValue(theme, spec.key);
        return value.empty() ? terminalValue(defaults, spec.key) : value;
    }

    Text fieldCue(size_t index) const {
        if (page == Page::Profiles) {
            if (index == 1) return L"Required";
            if (index == 2) return L"No arguments";
            if (index == 3) return L"Inherit the terminal’s starting folder";
        }
        if (page == Page::Shortcuts && index == 1) {
            const auto preset = fields.empty() || !fields[0] ? fieldValue(0) : readField(0);
            const auto* style = theme.keymaps->find(preset);
            if (!style) return {};
            auto overrides = draftSection(L"shortcuts");
            std::erase_if(overrides, [&](const auto& item) { return same(item.first, Text(shortcutName(action))); });
            const auto hint = actionHint(*style, readBindings(overrides), static_cast<ShortcutAction>(action));
            if (!hint.empty()) return hint + L" (preset)";
            return L"No preset binding";
        }
        return {};
    }

    void updateColorSpec() {
        colorKey = themeColorKey(colorRole);
        colorSpecs.back() = {colorKey.c_str(), L"Override (#RRGGBB)"};
    }

    void buildFields(int y, int gap = 0, size_t first = 0, size_t end = SIZE_MAX) {
        fields.resize(specs.size());
        initial.resize(specs.size());
        for (size_t index = first; index < std::min(end, specs.size()); ++index) {
            const auto& spec = specs[index];
            if (index == 1) y += gap;
            const auto value = fieldValue(index);
            initial[index] = value;
            const int id = FirstField + static_cast<int>(index);
            const bool reset = page != Page::Profiles || (index >= 2 && index < ProfileEnvironment);
            control(L"Static", spec.label, -1, 0, ContentLeft, y + 3, reset ? 84 : LabelWidth, 13);
            const bool multiline = page == Page::Profiles && index == ProfileEnvironment;
            const bool browse = page == Page::General && index == 1;
            HWND entry;
            if (page == Page::General && index == 0) {
                entry = selector(id, FieldLeft, y);
                launchValues.clear();
                const auto add = [&](const Text& key, const Text& label) {
                    const auto row = SendMessageW(entry, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
                    launchValues.push_back(key);
                    if (same(key, value)) SendMessageW(entry, CB_SETCURSEL, row, 0);
                };
                for (const auto& item : detectedProfiles)
                    if (item.shell) add(shellKey(*item.shell), item.name);
                for (const auto& name : availableProfiles())
                    if (profileKey(name) == name) add(name, name);
                if (SendMessageW(entry, CB_GETCURSEL, 0, 0) == CB_ERR) add(value, value + L" (unavailable)");
            } else if (spec.options == toggle) {
                entry = control(L"Button", L"", id, WS_TABSTOP | BS_AUTOCHECKBOX | BS_NOTIFY,
                                FieldLeft, y, 20, FieldHeight);
                styleChromeCheckbox(entry, palette);
                SendMessageW(entry, BM_SETCHECK, value == L"on" ? BST_CHECKED : BST_UNCHECKED, 0);
            } else if (spec.choices != Choices::Static) {
                entry = selector(id, FieldLeft, y);
                populateResource(entry, spec, value);
            } else if (spec.options) {
                entry = selector(id, FieldLeft, y);
                for (int option = 0; spec.options[option]; ++option) {
                    const auto* text = spec.options[option];
                    static constexpr const wchar_t* titleLabels[] = {
                        L"Automatic", L"Working directory", L"Profile name", L"Application title"
                    };
                    const auto* label = spec.options == titles ? titleLabels[option] : choiceLabel(text);
                    SendMessageW(entry, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
                    if (same(value, text)) SendMessageW(entry, CB_SETCURSEL, option, 0);
                }
            } else {
                entry = control(L"Edit", value.c_str(), id, WS_TABSTOP | WS_BORDER |
                    (multiline ? ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN : ES_AUTOHSCROLL),
                    FieldLeft, y, browse ? 129 : same(spec.key, L"font") ? 171 : settingRange(spec.key) ? 156 : FieldWidth, multiline ? 42 : FieldHeight);
                SendMessageW(entry, EM_SETLIMITTEXT, multiline ? 32768 : 8192, 0);
                const auto cue = fieldCue(index);
                if (!cue.empty()) SendMessageW(entry, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(cue.c_str()));
            }
            fields[index] = entry;
            if (settingRange(spec.key)) {
                const int step = StepBase + 2 * static_cast<int>(index);
                button(L"−", step, FieldLeft + 160, y, 17);
                button(L"+", step + 1, FieldLeft + 180, y, 17);
            }
            if (reset) button(L"↺", ResetBase + static_cast<int>(index), FieldLeft - 20, y, 17);
            y += 21;
        }
    }

    Text readField(size_t index) const {
        if (!fields[index]) return fieldValue(index);
        if (page == Page::General && index == 0) {
            const auto row = static_cast<size_t>(SendMessageW(fields[index], CB_GETCURSEL, 0, 0));
            return row < launchValues.size() ? launchValues[row] : initial[index];
        }
        if (specs[index].options == toggle)
            return SendMessageW(fields[index], BM_GETCHECK, 0, 0) == BST_CHECKED ? L"on" : L"off";
        if (specs[index].choices == Choices::Keymaps) {
            const auto selected = static_cast<size_t>(SendMessageW(fields[index], CB_GETCURSEL, 0, 0));
            return selected < theme.keymaps->entries.size() ? theme.keymaps->entries[selected].key : initial[index];
        }
        if (specs[index].choices == Choices::Themes) {
            const auto selected = static_cast<size_t>(SendMessageW(fields[index], CB_GETCURSEL, 0, 0));
            return selected < theme.themes->entries.size() ? theme.themes->entries[selected].key : initial[index];
        }
        if (const auto* options = specs[index].options) {
            const auto selected = SendMessageW(fields[index], CB_GETCURSEL, 0, 0);
            return selected == CB_ERR ? initial[index] : Text(options[selected]);
        }
        return getText(fields[index]);
    }

    void updateActions() const {
        bool dirty = !edits.empty();
        for (size_t index = 0; !dirty && index < fields.size(); ++index)
            dirty = fields[index] && readField(index) != initial[index];
        EnableWindow(GetDlgItem(window, Apply), dirty);
    }

    void captureField(size_t index) {
        if (!fields[index]) return;
        const auto value = readField(index);
        if (value == initial[index]) return;
        const auto* key = specs[index].key;
        if (page == Page::General && index == 0) setLaunch(value);
        else if (page == Page::Shortcuts && index == 1)
            editValue(L"shortcuts", Text(shortcutName(action)), value.empty() ? std::nullopt : std::optional(value));
        else if (value.empty() && (same(key, L"font") || (page == Page::Appearance && isThemeColorKey(key))))
            editValue(Text(TerminalSection), key, std::nullopt);
        else editValue(Text(TerminalSection), key, value);
        initial[index] = value;
    }

    bool capture() {
        if (fields.empty()) return true;
        if (page == Page::Profiles) {
            const auto name = readField(0);
            if (!same(name, selectedProfile) && (!profileNameValid(name) ||
                std::ranges::any_of(profileNames(), [&](const auto& existing) { return same(existing, name); }))) {
                setStatus(L"Enter a unique profile name without brackets.", true);
                return false;
            }
            const auto environment = readField(ProfileEnvironment);
            Settings variables;
            if (fields[ProfileEnvironment] && environment != initial[ProfileEnvironment]) {
                for (size_t offset = 0; offset < environment.size();) {
                    const auto end = environment.find(L'\n', offset);
                    auto line = environment.substr(offset, end == Text::npos ? Text::npos : end - offset);
                    if (line.ends_with(L'\r')) line.pop_back();
                    offset = end == Text::npos ? environment.size() : end + 1;
                    if (line.empty()) continue;
                    const auto equal = line.find(L'=');
                    if (!equal || equal == Text::npos) {
                        setStatus(L"Enter one KEY=value environment variable per line.", true);
                        return false;
                    }
                    const auto key = line.substr(0, equal);
                    if (key.find_first_of(L" \t") != key.npos || key.starts_with(L';') || key.starts_with(L'#') ||
                        key.starts_with(L'[') ||
                        std::ranges::any_of(variables, [&](const auto& pair) { return same(pair.first, key); })) {
                        setStatus(L"Environment variable names must be unique and contain no spaces.", true);
                        return false;
                    }
                    variables.emplace_back(key, line.substr(equal + 1));
                }
            }
            if (profileError) setStatus(L"");
            if (!same(name, selectedProfile)) {
                const auto old = selectedProfile;
                transferProfile(old, name, true);
                if (const auto selection = draftValue(Text(TerminalSection), L"default-profile");
                    selection && same(*selection, old)) editValue(Text(TerminalSection), L"default-profile", name);
                selectedProfile = name;
            }
            for (size_t index = 1; index < ProfileEnvironment; ++index) {
                if (!fields[index]) continue;
                auto value = readField(index);
                if (value != initial[index]) editValue(L"profile:" + selectedProfile, specs[index].key, std::move(value));
            }
            if (fields[ProfileEnvironment] && environment != initial[ProfileEnvironment]) {
                const auto environmentSection = L"environment:" + selectedProfile;
                const auto previous = effectiveEnvironment();
                for (const auto& [key, value] : previous)
                    if (std::ranges::none_of(variables, [&](const auto& pair) { return same(pair.first, key); }))
                        editValue(environmentSection, key, std::nullopt);
                for (const auto& [key, value] : variables)
                    if (std::ranges::none_of(previous, [&](const auto& pair) {
                            return same(pair.first, key) && pair.second == value;
                        })) editValue(environmentSection, key, value);
            }
        } else {
            for (size_t index = 0; index < fields.size(); ++index) captureField(index);
        }
        return true;
    }

    void transferProfile(const Text& old, const Text& name, bool remove) {
        for (const Text& prefix : {Text(L"profile:"), Text(L"environment:")}) {
            const auto previous = prefix + old;
            for (const auto& [key, value] : draftSection(previous)) {
                if (!name.empty()) editValue(prefix + name, key, value);
                if (remove) editValue(previous, key, std::nullopt);
            }
        }
    }

    void createProfile(bool copy) {
        if (!capture()) return;
        const auto names = availableProfiles();
        if (profileNames().size() >= 32) { setStatus(L"Still supports up to 32 launch profiles."); return; }
        const auto base = copy ? selectedProfile.substr(0, 118) + L" copy" : L"New profile";
        auto name = base;
        for (int sequence = 2; std::ranges::any_of(names, [&](const auto& current) { return same(current, name); }); ++sequence)
            name = base + L" " + std::to_wstring(sequence);
        if (copy && draftValue(L"profile:" + selectedProfile, L"executable")) {
            transferProfile(selectedProfile, name, false);
        } else {
            const auto detected = std::ranges::find_if(detectedProfiles, [&](const auto& item) {
                return copy && same(item.name, selectedProfile);
            });
            const auto section = L"profile:" + name;
            editValue(section, L"executable", detected == detectedProfiles.end() ? Text{} : detected->executable);
            if (detected != detectedProfiles.end()) {
                if (!detected->arguments.empty()) editValue(section, L"arguments", detected->arguments);
                if (!detected->directory.empty()) editValue(section, L"directory", detected->directory);
                if (detected->clipboardWrite)
                    editValue(section, L"clipboard-write", clipboardPolicyName(*detected->clipboardWrite));
                if (detected->clipboardRead)
                    editValue(section, L"clipboard-read", clipboardPolicyName(*detected->clipboardRead));
                for (const auto& [key, value] : detected->environment) editValue(L"environment:" + name, key, value);
            }
        }
        selectedProfile = name;
        permissions = false;
        rebuild();
        SetFocus(fields.front());
        SendMessageW(fields.front(), EM_SETSEL, 0, -1);
    }

    void removeProfile() {
        if (selectedProfile.empty() || !capture()) return;
        const auto removed = selectedProfile;
        if (same(defaultLaunch(), removed)) {
            const auto fallback = draftValue(Text(TerminalSection), L"shell").value_or(shellKey(defaults.shell));
            const Text message = Text(L"New tabs will use ") + choiceLabel(fallback) + L".";
            if (!showNotice(window, L"Delete the default profile?", message.c_str(), L"&Delete") || !IsWindow(window)) return;
        }
        transferProfile(removed, {}, true);
        if (const auto name = draftValue(Text(TerminalSection), L"default-profile"); name && same(*name, removed))
            editValue(Text(TerminalSection), L"default-profile", std::nullopt);
        selectedProfile.clear();
        rebuild();
    }

    void resetField() {
        if (lastField < 0 || static_cast<size_t>(lastField) >= fields.size() || !fields[lastField] || !capture()) {
            setStatus(L"Focus a field first, then choose Reset field.");
            return;
        }
        const auto index = static_cast<size_t>(lastField);
        if (page == Page::Profiles) {
            if (index < 2 || index == ProfileEnvironment) return;
            editValue(L"profile:" + selectedProfile, specs[index].key, std::nullopt);
        } else if (page == Page::Shortcuts && index == 1) {
            editValue(L"shortcuts", Text(shortcutName(action)), std::nullopt);
            loadAction(action);
            checkBinding();
            filterActions();
            return;
        } else {
            if (page == Page::General && index == 0) editValue(Text(TerminalSection), L"shell", std::nullopt);
            editValue(Text(TerminalSection), specs[index].key, std::nullopt);
        }
        rebuild();
    }

    void importSettings() {
        if (!capture() || !edits.empty()) {
            setStatus(L"Apply or discard pending edits before importing.");
            return;
        }
        const auto dialog = window;
        const auto legacy = environment(L"LOCALAPPDATA") + L"\\Still Terminal";
        Text path(32768, L'\0');
        OPENFILENAMEW picker{sizeof(picker)};
        picker.hwndOwner = dialog;
        picker.lpstrTitle = L"Choose a legacy Still configuration";
        picker.lpstrFilter = L"INI files (*.ini)\0*.ini\0All files\0*.*\0";
        picker.lpstrInitialDir = legacy.c_str();
        picker.lpstrFile = path.data();
        picker.nMaxFile = static_cast<DWORD>(path.size());
        picker.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (!GetOpenFileNameW(&picker) || !IsWindow(dialog)) return;
        path.resize(std::wcslen(path.c_str()));
        Text error;
        const auto preview = previewConfigImport(path, error);
        if (!preview || !preview->ready) {
            showNotice(dialog, L"Cannot import settings", preview ? preview->report.c_str() : error.c_str());
            return;
        }
        if (!showNotice(dialog, L"Review legacy settings", preview->report.c_str(), L"&Import") ||
            !IsWindow(dialog) || page != Page::File || !edits.empty()) return;
        if (!confirmConfigImport(*preview, error, Window::configSaveError)) {
            showNotice(dialog, L"Import failed", error.c_str());
            return;
        }
        const bool requested = requestConfigReload();
        refresh(!error.empty() ? error : requested ? L"Imported settings. Reload requested." :
                                                   L"Imported settings. Restart Still Terminal to reload.");
    }

    bool save() {
        if (!capture()) return false;
        if (edits.empty()) return true;
        for (const auto& edit : edits) {
            if (_wcsnicmp(edit.section.c_str(), L"profile:", 8) == 0 && same(edit.key, L"executable") &&
                edit.after && edit.after->empty()) {
                setStatus(L"Enter an executable for profile “" + edit.section.substr(8) + L"”.");
                return false;
            }
        }
        auto changes = edits;
        const auto display = [](const std::optional<Text>& value) -> Text {
            if (!value) return L"(removed)";
            if (value->empty()) return L"(empty)";
            return value->size() <= 180 ? *value : value->substr(0, 180) + L"…";
        };
        Text error;
        for (;;) {
            ConfigConflict conflict{changes.size()};
            if (saveConfigEdits(changes, error, ConfigSave::CheckConflicts, &conflict, Window::configSaveError)) break;
            if (conflict.index >= changes.size()) {
                setStatus(error);
                return false;
            }
            auto& edit = changes[conflict.index];
            const auto description = error + L"\r\n\r\nOn disk: " + display(conflict.onDisk) +
                L"\r\nYour edit: " + display(edit.after);
            const auto response = reviewSettingsConflict(window, description.c_str());
            if (!IsWindow(window)) return false;
            if (response == IDOK) edit.before = std::move(conflict.onDisk);
            else if (response == IDNO) changes.erase(changes.begin() + conflict.index);
            else { setStatus(error); return false; }
        }
        const auto saveWarning = std::move(error);
        edits.clear();
        if (auto latest = readConfigDocument(configPath(), error)) source = std::move(*latest);
        missingFile = !source.exists;
        rebuild();
        const bool applying = requestConfigReload();
        setStatus(applying ? L"Settings saved. Applying…" :
                             L"Settings saved. Restart Still Terminal to apply them.");
        if (!saveWarning.empty()) {
            const auto settingsWindow = window;
            showNotice(settingsWindow, L"Settings changed on disk", saveWarning.c_str());
            if (!IsWindow(settingsWindow)) return false;
        }
        return applying;
    }

    void close() {
        if (!capture() || !edits.empty()) {
            if (!showNotice(window, L"Discard unsaved settings?", L"Changes since the last save will be lost.",
                            L"&Discard") || !IsWindow(window)) return;
        }
        DestroyWindow(window);
    }

    void command(int id, int event) {
        if (loading) return;
        if (id >= StepBase && id < StepBase + 2 * static_cast<int>(fields.size())) {
            const auto index = (id - StepBase) / 2;
            if (const auto range = settingRange(specs[index].key)) {
                const auto number = _wtoi(readField(index).c_str());
                const int current = std::clamp(number, range->minimum, range->maximum);
                const int step = (id - StepBase) % 2 == 0 ? -1 : 1;
                const int next = std::clamp(current + step, range->minimum, range->maximum);
                SetWindowTextW(fields[index], std::to_wstring(next).c_str());
            }
            return;
        }
        if (id >= ResetBase && id < ResetBase + static_cast<int>(fields.size())) {
            lastField = id - ResetBase;
            resetField();
            return;
        }
        if (id >= FirstField && id < FirstField + static_cast<int>(fields.size())) {
            if (event == EN_SETFOCUS || event == CBN_SETFOCUS) {
                lastField = id - FirstField;
                updateActions();
            }
            if (event == BN_CLICKED && specs[id - FirstField].options == toggle) {
                updateActions();
                updatePreview();
                return;
            }
            if (event == EN_CHANGE || event == CBN_SELCHANGE) updateActions();
            if (page == Page::Shortcuts && id == FirstField + 1 && event == EN_KILLFOCUS)
                filterActions();
            if (page == Page::Shortcuts && id == FirstField + 1 && event == EN_CHANGE) {
                checkBinding();
                if (getText(GetDlgItem(window, Filter)).empty()) filterActions();
            }
            if (page == Page::Shortcuts && id == FirstField && event == CBN_SELCHANGE) {
                filterActions();
                const auto cue = fieldCue(1);
                SendMessageW(fields[1], EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(cue.c_str()));
            }
            if (page == Page::Appearance && (event == EN_CHANGE || event == CBN_SELCHANGE)) {
                // Font discovery is expensive while a family name is still being typed.
                if (event == EN_CHANGE && id == FirstField && SetTimer(window, PreviewTimer, 120, nullptr)) return;
                if (event == EN_CHANGE && id != FirstField) {
                    const auto index = static_cast<size_t>(id - FirstField);
                    const auto value = readField(index);
                    if (isThemeColorKey(specs[index].key)) {
                        if (!value.empty() && parseThemeColor(value) == DefaultThemeColor) return;
                    } else {
                        wchar_t* end = nullptr;
                        const auto number = std::wcstol(value.c_str(), &end, 10);
                        const auto* range = settingRange(specs[index].key);
                        if (end == value.c_str() || *end || !range || !range->contains(number)) return;
                    }
                }
                updatePreview();
            }
            return;
        }
        if (id == Filter && event == EN_CHANGE) {
            recording = false;
            filterActions();
        } else if (id == DisableBinding) {
            recording = false;
            SetWindowTextW(fields[1], L"none");
            filterActions();
        } else if (id == Navigation && event == LBN_SELCHANGE) {
            const auto index = SendMessageW(navigation, LB_GETCURSEL, 0, 0);
            if (index == LB_ERR || static_cast<Page>(index) == page) return;
            if (!capture()) {
                SendMessageW(navigation, LB_SETCURSEL, static_cast<WPARAM>(page), 0);
                return;
            }
            page = static_cast<Page>(index);
            lastField = -1;
            createPage();
        } else if (id == FontScheme && event == CBN_SELCHANGE) {
            const auto index = static_cast<size_t>(SendDlgItemMessageW(window, FontScheme, CB_GETCURSEL, 0, 0));
            if (index >= theme.fonts->profiles.size() || !capture()) return;
            editValue(Text(TerminalSection), L"font-profile", theme.fonts->profiles[index].key);
            for (const auto key : {L"font", L"font-size", L"font-ligatures"})
                editValue(Text(TerminalSection), key, std::nullopt);
            refreshFields();
        } else if (id == FontList && event == CBN_DROPDOWN) {
            const auto list = GetDlgItem(window, FontList);
            PostMessageW(window, WM_APP + 2, 0, 0);
            if (families.empty()) families = terminalFamilies(*theme.fonts);
            SendMessageW(list, CB_RESETCONTENT, 0, 0);
            const auto query = getText(fields.front());
            const bool exact = std::ranges::any_of(families, [&](const auto& name) { return same(name, query); });
            for (const auto& name : families) {
                if (!exact && !query.empty() && FindStringOrdinal(FIND_FROMSTART, name.c_str(), -1,
                    query.c_str(), -1, TRUE) < 0) continue;
                SendMessageW(list, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
            }
        } else if (id == FontList && event == CBN_SELCHANGE) {
            const auto list = GetDlgItem(window, FontList);
            const auto index = static_cast<int>(SendMessageW(list, CB_GETCURSEL, 0, 0));
            if (index >= 0) SetWindowTextW(fields.front(), itemText(list, index, CB_GETLBTEXTLEN, CB_GETLBTEXT).c_str());
        } else if (id == ExportTheme && event == BN_CLICKED) {
            updatePreview();
            const auto folder = configPaths().themes();
            std::error_code ec;
            std::filesystem::create_directories(folder, ec);
            const auto idText = L"copy-" + std::to_wstring(GetTickCount64());
            const auto path = folder / (idText + L".ini");
            std::wstring data = L"\ufeff[theme]\r\nversion = 1\r\nid = " + idText +
                L"\r\nname = " + previewStyle.preset().label + L" (" + idText + L")\r\n\r\n[terminal]\r\n";
            const auto append = [&](const Text& key, uint32_t rgb) {
                wchar_t hex[12]{};
                swprintf_s(hex, L"#%06X", rgb);
                data += key + L" = " + hex + L"\r\n";
            };
            for (size_t i = 0; i < ThemeColorCount; ++i) append(themeColorKey(i), themeColorAt(previewStyle, i));
            const auto colors = ChromePalette(previewStyle, false).semantic;
            data += L"\r\n[semantic]\r\n";
            append(L"error", colors.error);
            append(L"warning", colors.warning);
            append(L"success", colors.success);
            const auto file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            DWORD written = 0;
            const auto size = static_cast<DWORD>(data.size() * sizeof(wchar_t));
            const bool saved = file != INVALID_HANDLE_VALUE && WriteFile(file, data.data(), size, &written, nullptr) &&
                               written == size;
            if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
            if (saved) requestConfigReload();
            setStatus(saved ? L"Saved " + path.wstring() : L"Could not save theme copy.");
        } else if (id == CustomizeColors && event == BN_CLICKED) {
            if (!capture()) return;
            customizeColors = !customizeColors;
            lastField = -1;
            rebuild();
        } else if (id == ColorRole && event == CBN_SELCHANGE) {
            const auto selected = SendDlgItemMessageW(window, ColorRole, CB_GETCURSEL, 0, 0);
            if (selected == CB_ERR) return;
            // Only the override control is being rebound. Leave the other live fields alone.
            captureField(fields.size() - 1);
            lastField = static_cast<int>(fields.size()) - 1;
            colorRole = static_cast<size_t>(selected);
            updateColorSpec();
            initial.back() = fieldValue(fields.size() - 1);
            loading = true;
            SetWindowTextW(fields.back(), initial.back().c_str());
            loading = false;
            updatePreview();
            updateActions();
        } else if (id == ResetColors && event == BN_CLICKED) {
            if (!capture()) return;
            for (size_t index = 0; index < ThemeColorCount; ++index)
                editValue(Text(TerminalSection), themeColorKey(index), std::nullopt);
            rebuild();
        } else if (id == ProfileList && event == LBN_SELCHANGE) {
            const auto index = SendDlgItemMessageW(window, ProfileList, LB_GETCURSEL, 0, 0);
            const auto names = availableProfiles();
            if (index < 0 || static_cast<size_t>(index) >= names.size() || same(names[index], selectedProfile)) return;
            const auto previous = selectedProfile;
            if (!capture()) {
                const auto old = std::ranges::find_if(names, [&](const auto& name) { return same(name, previous); });
                SendDlgItemMessageW(window, ProfileList, LB_SETCURSEL, old - names.begin(), 0);
                return;
            }
            const bool renamed = !same(previous, selectedProfile);
            selectedProfile = names[index];
            lastField = -1;
            const bool custom = customProfile();
            if (renamed) rebuild();
            else if (custom && !fields.empty()) {
                EnableWindow(GetDlgItem(window, SetDefault), !same(defaultLaunch(), selectedProfile));
                refreshFields();
            }
            else {
                // Only the body changes between detected and editable profiles.
                loading = dynamic = true;
                while (pageControls.size() > profileBody) {
                    DestroyWindow(pageControls.back().window);
                    pageControls.pop_back();
                }
                fields.clear();
                initial.clear();
                specs = {};
                buildProfileBody(custom);
                showPageControls(profileBody);
            }
        } else if (id == ShortcutList && event == LBN_SELCHANGE) {
            const auto row = SendDlgItemMessageW(window, ShortcutList, LB_GETCURSEL, 0, 0);
            if (row == LB_ERR) return;
            const auto next = SendDlgItemMessageW(window, ShortcutList, LB_GETITEMDATA, row, 0);
            if (next == LB_ERR || static_cast<size_t>(next) == action) return;
            captureField(1);
            loadAction(static_cast<size_t>(next));
            checkBinding();
            filterActions();
        } else if (id == Browse) {
            const auto path = chooseFolder(window);
            if (!path.empty() && IsWindow(window) && page == Page::General) SetWindowTextW(fields[1], path.c_str());
        } else if (id == BrowseBash) {
            std::wstring path(32768, L'\0');
            OPENFILENAMEW picker{sizeof(picker)};
            picker.hwndOwner = window;
            picker.lpstrFile = path.data();
            picker.nMaxFile = static_cast<DWORD>(path.size());
            picker.lpstrTitle = L"Locate Git for Windows bin\\bash.exe";
            picker.lpstrFilter = L"Git Bash (bash.exe)\0bash.exe\0\0";
            picker.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (GetOpenFileNameW(&picker) && IsWindow(window) && page == Page::Profiles && capture()) {
                path.resize(std::wcslen(path.c_str()));
                editValue(Text(TerminalSection), L"bash", path);
                updateActions();
                setStatus(L"Git Bash path selected. Apply to use it.");
            }
        } else if (id == Advanced) {
            if (!capture()) return;
            permissions = !permissions;
            rebuild();
        } else if (id == SetDefault) {
            if (capture() && !selectedProfile.empty()) {
                setLaunch(profileKey(selectedProfile));
                rebuild();
                SetFocus(GetDlgItem(window, ProfileList));
            }
        } else if (id == NewProfile) createProfile(false);
        else if (id == CopyProfile) createProfile(true);
        else if (id == DeleteProfile) removeProfile();
        else if (id == Record) { recording = true; setStatus(L"Press the key combination. Press Esc to cancel."); }
        else if (id == CheckNow) checkForUpdates(window);
        else if (id == OpenFile) openConfigFile(window);
        else if (id == ImportFile && page == Page::File) importSettings();
        else if (id == ReloadFile) {
            if (!requestConfigReload()) setStatus(L"Reload unavailable. Restart Still Terminal to reload settings.");
        }
        else if (id == CreateDefaults) {
            if (ensureConfigFile(configPath())) {
                refresh(requestConfigReload() ? L"Configuration file created." :
                    L"Configuration file created. Restart Still Terminal to load it.");
            } else setStatus(L"Could not create config.toml.");
        }
        else if (id == Apply) save();
        else if (id == IDOK) { if (save()) DestroyWindow(window); }
        else if (id == IDCANCEL) close();
    }

    void updatePreview() {
        KillTimer(window, PreviewTimer);
        if (page != Page::Appearance || fields.size() != specs.size()) return;
        auto values = theme.colorOverrides;
        for (const auto& edit : edits) {
            if (!same(edit.section, Text(TerminalSection)) || !isThemeColorKey(edit.key)) continue;
            std::erase_if(values, [&](const auto& value) { return same(value.first, edit.key); });
            if (edit.after) values.emplace_back(edit.key, *edit.after);
        }
        for (size_t index = 0; index < fields.size(); ++index) {
            const auto* key = specs[index].key;
            std::erase_if(values, [&](const auto& value) { return same(value.first, key); });
            values.emplace_back(key, readField(index));
        }
        Config draft;
        draft.themes = theme.themes;
        draft.fonts = theme.fonts;
        values.emplace_back(L"font-profile", selectedFontProfile());
        applyAppearance(draft, values);
        if (customizeColors) {
            const auto inherited = themeColorAt(draft.preset().colors, colorRole);
            wchar_t label[48]{};
            swprintf_s(label, L"Preset #%06X%s", inherited, readField(fields.size() - 1).empty() ? L"" : L"  ·  Override");
            SetDlgItemTextW(window, PresetColor, label);
            const bool hasOverrides = std::ranges::any_of(values, [](const auto& entry) {
                return isThemeColorKey(entry.first) && !entry.second.empty();
            });
            EnableWindow(GetDlgItem(window, ResetColors), hasOverrides);
        }
        const auto dpi = GetDpiForWindow(window);
        const ConfigDiff changes(previewStyle, draft);
        const bool fontChanged = !previewText || previewDpi != dpi || changes.typography;
        if (!fontChanged && !changes.layout && !changes.colors && previewStyle.themeId == draft.themeId) return;
        if (fontChanged) {
            Graphics prepared;
            const bool ready = prepared.prepareFont(draft, dpi, true);
            if (ready) previewText = prepared.previewLayout(L"PS>  x => y   x != y");
        }
        previewStyle = std::move(draft);
        if (customizeColors) {
            const auto role = GetDlgItem(window, ColorRole);
            COMBOBOXINFO info{sizeof(info)};
            if (role) InvalidateRect(role, nullptr, FALSE);
            if (role && GetComboBoxInfo(role, &info) && info.hwndList && IsWindowVisible(info.hwndList))
                InvalidateRect(info.hwndList, nullptr, FALSE);
        }
        previewDpi = dpi;
        previewDirty = true;
        const auto preview = previewRect();
        if (!IsRectEmpty(&preview)) InvalidateRect(window, &preview, FALSE);
    }

    RECT previewRect() const {
        RECT area{};
        if (const auto preview = GetDlgItem(window, Preview); preview && GetWindowRect(preview, &area))
            MapWindowPoints(nullptr, window, reinterpret_cast<POINT*>(&area), 2);
        return area;
    }

    void drawPreview(HDC target, const RECT& rect) {
        const SIZE size{rect.right - rect.left, rect.bottom - rect.top};
        if (size.cx <= 0 || size.cy <= 0) return;
        if (!previewDc) previewDc = CreateCompatibleDC(target);
        if (previewDc && (previewSize.cx != size.cx || previewSize.cy != size.cy)) {
            BITMAPINFO info{{sizeof(BITMAPINFOHEADER), size.cx, -size.cy, 1, 32, BI_RGB}};
            void* pixels = nullptr;
            const auto bitmap = CreateDIBSection(target, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
            if (bitmap) {
                SelectObject(previewDc, bitmap);
                if (previewBitmap) DeleteObject(previewBitmap);
                previewBitmap = bitmap;
                previewSize = size;
                previewDirty = true;
            }
        }
        if (!previewBitmap || previewSize.cx != size.cx || previewSize.cy != size.cy) {
            drawPreviewSurface(target, rect);
            return;
        }
        if (previewDirty) {
            drawPreviewSurface(previewDc, {0, 0, size.cx, size.cy});
            previewDirty = false;
        }
        if (!BitBlt(target, rect.left, rect.top, size.cx, size.cy, previewDc, 0, 0, SRCCOPY))
            drawPreviewSurface(target, rect);
    }

    void drawPreviewSurface(HDC dc, const RECT& rect) {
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

    void setStatus(const Text& message, bool validationError = false) {
        profileError = validationError;
        if (status) SetWindowTextW(status, message.c_str());
    }

    HWND owner;
    Config theme;
    ChromePalette palette;
    DialogChrome chrome;
    Config defaults;
    std::vector<Text> families;
    std::vector<FontCatalog::File> fontFiles;
    Config previewStyle;
    bool customizeColors = false;
    size_t colorRole = 0;
    Text colorKey;
    std::array<Field, std::size(appearance) + 1> colorSpecs{};
    UINT previewDpi = 96;
    Graphics previewGraphics;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> previewText;
    HDC previewDc{};
    HBITMAP previewBitmap{};
    SIZE previewSize{};
    bool previewDirty = true;
    std::vector<LaunchProfile> detectedProfiles;
    std::vector<Control> fixed, pageControls;
    std::vector<HWND> fields;
    std::vector<Text> initial;
    std::span<const Field> specs;
    Text selectedProfile;
    bool permissions = false;
    Page page = Page::General;
    std::vector<Text> launchValues;
    size_t action = 0, profileBody = 0;
    int lastField = -1, hotPage = LB_ERR;
    HWND navigation = nullptr, status = nullptr, heading = nullptr;
    HFONT headingFont = nullptr;
    HBRUSH brush = nullptr, fieldBrush = nullptr, activeFieldBrush = nullptr;
    COLORREF paper{}, field{}, ink{};
    bool dynamic = false, loading = false, highContrast = false, profilesDetected = false, missingFile = false;
    bool profileError = false;
};

std::shared_ptr<SettingsWindow> settings;
Text lastStatus;

INT_PTR CALLBACK settingsProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) try {
    if (message == WM_INITDIALOG) {
        settings->initialize(window);
        return TRUE;
    }
    if (message == WM_NCDESTROY) {
        settings.reset();
        return FALSE;
    }
    const auto current = settings;
    return current ? current->handle(message, wparam, lparam) : FALSE;
} catch (...) {
    OutputDebugStringW(L"Still Terminal: unexpected settings window error.\n");
    return FALSE;
}
}

HWND openSettings(HWND owner, const Config& config, SettingsTarget target) {
    if (settings) {
        settings->navigate(target);
        ShowWindow(settings->window, SW_RESTORE);
        SetForegroundWindow(settings->window);
        return settings->window;
    }
    settings = std::make_shared<SettingsWindow>(owner, config);
    const auto dialog = CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_SETTINGS), owner, settingsProcedure, 0);
    if (dialog && settings) {
        if (!lastStatus.empty()) settings->refresh(lastStatus);
        settings->navigate(target);
        ShowWindow(dialog, SW_SHOWNORMAL);
    } else {
        settings.reset();
    }
    return dialog;
}

bool translateSettings(MSG& message) {
    if (!settings || (message.hwnd != settings->window && !IsChild(settings->window, message.hwnd))) return false;
    return settings->key(message) || IsDialogMessageW(settings->window, &message);
}

void refreshSettings(const Text& status) {
    lastStatus = status;
    if (settings) settings->refresh(status);
}

}
