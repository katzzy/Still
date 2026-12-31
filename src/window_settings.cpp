#include "window.h"
#include "resource.h"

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
constexpr int Navigation = 100, Apply = 101, Reset = 102, Status = 103, Browse = 104, OpenFile = 105,
              ReloadFile = 106, ProfileList = 107, NewProfile = 108, CopyProfile = 109, DeleteProfile = 110,
              ShortcutList = 111, Record = 112, Preview = 113, BrowseBash = 114, CreateDefaults = 115,
              CustomizeColors = 116, ColorRole = 117, ResetColors = 118, PresetColor = 119, ExportTheme = 120, FontList = 121, FontScheme = 122, FirstField = 200;
enum class Page { Appearance, Startup, Profiles, Shortcuts, Terminal, File };
constexpr const wchar_t* pages[] = {L"Appearance", L"Startup", L"Profiles", L"Shortcuts", L"Terminal", L"Config file"};
constexpr const wchar_t* toggle[] = {L"on", L"off", nullptr};
constexpr const wchar_t* updateChannels[] = {updateChannelKey(UpdateChannel::Automatic),
    updateChannelKey(UpdateChannel::Stable), updateChannelKey(UpdateChannel::Prerelease), nullptr};
const wchar_t* const shells[] = {shellKey(Shell::PowerShell), shellKey(Shell::PowerShell7),
                                 shellKey(Shell::Cmd), shellKey(Shell::Bash), nullptr};
constexpr const wchar_t* clipboardPolicies[] = {L"ask", L"allow", L"deny", nullptr};
constexpr const wchar_t* confirmCloseModes[] = {L"true", L"false", L"always", nullptr};
constexpr const wchar_t* profileClipboardPolicies[] = {L"", L"ask", L"allow", L"deny", nullptr};
constexpr std::wstring_view TerminalSection = L"terminal";
constexpr int ContentLeft = 135, LabelWidth = 104, FieldLeft = 240, FieldWidth = 197, FieldHeight = 17;

struct Field {
    const wchar_t* key;
    const wchar_t* label;
    const wchar_t* fallback = L"";
    const wchar_t* const* options = nullptr;
};

constexpr Field appearance[] = {
    {L"font", L"&Font family", DefaultTerminalFont}, {L"font-size", L"Font &size (pt)", L"12"},
    {L"font-ligatures", L"&Ligatures", L"on", toggle}, {L"padding", L"&Padding (DIP)", L"12"},
    {L"theme", L"&Theme", L"still-dark"},
};
constexpr Field startup[] = {
    {L"shell", L"Default &shell", L"powershell", shells}, {L"default-profile", L"Default &profile"},
    {L"directory", L"Starting &folder", L"%USERPROFILE%"}, {L"bash", L"Git &Bash executable"},
    {L"check-for-updates", L"Check for &updates", L"on", toggle},
    {L"update-channel", L"Update &channel", updateChannels[0], updateChannels},
};
constexpr Field terminal[] = {
    {L"bell", L"&Bell", L"on", toggle},
    {L"scroll-on-input", L"&Scroll on input", L"on", toggle}, {L"scrollback-mib", L"Scroll&back (MiB)", L"16"},
    {L"shell-integration", L"Shell inte&gration", L"on", toggle},
    {L"shell-integration-cursor", L"Integration &cursor", L"on", toggle},
    {L"kitty-image-previews", L"&Kitty image previews", L"on", toggle},
    {L"clipboard-read", L"Clipboard &read", L"ask", clipboardPolicies},
    {L"clipboard-write", L"Clipboard &write", L"ask", clipboardPolicies},
    {L"confirm-close-surface", L"Confirm c&lose", L"true", confirmCloseModes},
};
constexpr Field profileFields[] = {
    {L"", L"&Name"}, {L"executable", L"&Executable"}, {L"arguments", L"&Arguments"}, {L"directory", L"&Folder"},
    {L"clipboard-write", L"Clipboard &write", L"", profileClipboardPolicies},
    {L"clipboard-read", L"Clipboard &read", L"", profileClipboardPolicies},
    {L"", L"En&vironment (KEY=value)"},
};
constexpr size_t ProfileEnvironment = std::size(profileFields) - 1;
constexpr Field shortcut[] = {{L"shortcut-style", L"&Preset", L"mac"}, {L"", L"&Binding (optional)"}};

Text getText(HWND control) {
    Text text(static_cast<size_t>(GetWindowTextLengthW(control)) + 1, L'\0');
    text.resize(GetWindowTextW(control, text.data(), static_cast<int>(text.size())));
    return text;
}

bool same(const Text& a, const Text& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }

Text terminalValue(const Config& config, std::wstring_view key) {
    const auto toggleValue = [](bool enabled) { return enabled ? L"on" : L"off"; };
    if (key == L"font") return config.font;
    if (key == L"font-size") return std::to_wstring(static_cast<int>(config.points));
    if (key == L"font-ligatures") return toggleValue(config.fontLigatures);
    if (key == L"padding") return std::to_wstring(config.padding);
    if (key == L"theme") return config.preset().key;
    if (key == L"shell") return shellKey(config.shell);
    if (key == L"default-profile") return config.defaultProfile;
    if (key == L"directory") return config.directory;
    if (key == L"bash") return config.bash;
    if (key == L"check-for-updates") return toggleValue(config.automaticUpdateChecks);
    if (key == L"update-channel") return updateChannelKey(config.updateChannel);
    if (key == L"shortcut-style") return config.shortcutStyle.key;
    if (key == L"bell") return toggleValue(config.bell);
    if (key == L"confirm-close-surface") {
        switch (config.confirmCloseSurface) {
        case ConfirmCloseSurface::Running: return L"true";
        case ConfirmCloseSurface::Never: return L"false";
        case ConfirmCloseSurface::Always: return L"always";
        }
    }
    if (key == L"scroll-on-input") return toggleValue(config.scrollOnInput);
    if (key == L"scrollback-mib") return std::to_wstring(config.scrollback / (1024 * 1024));
    if (key == L"shell-integration") return toggleValue(config.shellIntegration);
    if (key == L"shell-integration-cursor") return toggleValue(config.shellIntegrationCursor);
    if (key == L"kitty-image-previews") return toggleValue(config.kittyImagePreviews);
    if (key == L"clipboard-read") return clipboardPolicyName(config.clipboardRead);
    if (key == L"clipboard-write") return clipboardPolicyName(config.clipboardWrite);
    return {};
}

const wchar_t* choiceLabel(std::wstring_view value) {
    if (value.empty()) return L"Inherit";
    if (value == L"on") return L"On";
    if (value == L"off") return L"Off";
    if (value == L"auto") return L"Automatic (match installed version)";
    if (value == L"stable") return L"Stable only";
    if (value == L"prerelease") return L"Stable and prerelease";
    if (value == L"ask") return L"Ask";
    if (value == L"allow") return L"Allow";
    if (value == L"deny") return L"Deny";
    if (value == L"true") return L"When a command may be running";
    if (value == L"false") return L"Never";
    if (value == L"always") return L"Always for active sessions";
    if (value == L"mac") return L"Still";
    if (value == L"windows") return L"Windows";
    if (value == L"tui") return L"Terminal apps first";
    if (const auto shell = parseShell(value)) return shellName(*shell);
    return value.data();
}

bool profileNameValid(const Text& name) {
    return !name.empty() && name.size() <= 128 && name.find_first_of(L"[]\r\n") == name.npos &&
           name.front() != L' ' && name.front() != L'\t' && name.back() != L' ' && name.back() != L'\t';
}

struct Control {
    HWND window;
    RECT position;
};

class SettingsWindow {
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
        chrome.attach(window, theme, highContrast);

        navigation = control(L"ListBox", L"", Navigation,
            WS_TABSTOP | LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT, 11, 16, 107, 248);
        SetWindowSubclass(navigation, navigationProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
        SendMessageW(navigation, LB_SETITEMHEIGHT, 0, scale(32));
        for (const auto* label : pages) SendMessageW(navigation, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
        SendMessageW(navigation, LB_SETCURSEL, 0, 0);
        status = control(L"Static", L"", Status, 0, ContentLeft, 267, 301, 13);
        button(L"&Reset field", Reset, 11, 287, 76);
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
            if (lparam && (HIWORD(wparam) == CBN_CLOSEUP || HIWORD(wparam) == CBN_DROPDOWN))
                InvalidateRect(reinterpret_cast<HWND>(lparam), nullptr, FALSE);
            command(LOWORD(wparam), HIWORD(wparam));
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
                GetWindowRect(fields.front(), &fieldRect) && GetWindowRect(info.hwndList, &listRect))
                SetWindowPos(info.hwndList, nullptr, fieldRect.left, listRect.top, 0, 0,
                             SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER);
            return TRUE;
        }
        case WM_APP + 1:
            setDialogIcon(window);
            SendMessageW(navigation, LB_SETITEMHEIGHT, 0, scale(32));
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
            else if (item.CtlType == ODT_COMBOBOX || item.CtlID == Navigation) drawChoice(item);
            else if (item.CtlType == ODT_BUTTON) drawDialogButton(item, palette, item.CtlID == IDOK);
            else return FALSE;
            return TRUE;
        }
        }
        return FALSE;
    }

private:
    int scale(int dip) const { return MulDiv(dip, GetDpiForWindow(window), 96); }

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
        const auto label = itemText(item.hwndItem, static_cast<int>(item.itemID),
            navigationItem ? LB_GETTEXTLEN : CB_GETLBTEXTLEN, navigationItem ? LB_GETTEXT : CB_GETLBTEXT);
        SetTextColor(dc, selected || hot ? winColor(palette.selectedInk) : ink);
        SetBkMode(dc, TRANSPARENT);
        DrawTextW(dc, label.c_str(), -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        RestoreDC(dc, saved);
    }

    std::optional<Text> draftValue(const Text& section, const Text& key) const {
        if (const auto* edit = findEdit(section, key)) return edit->after;
        return source.value(section, key);
    }

    const ConfigEdit* findEdit(const Text& section, const Text& key) const {
        for (const auto& edit : edits) if (same(edit.section, section) && same(edit.key, key)) return &edit;
        return nullptr;
    }

    void editValue(const Text& section, const Text& key, std::optional<Text> value) {
        auto it = std::ranges::find_if(edits, [&](const auto& edit) {
            return same(edit.section, section) && same(edit.key, key);
        });
        if (it == edits.end()) {
            auto original = source.value(section, key);
            if (original != value) edits.push_back({section, key, std::move(original), std::move(value)});
        } else if (it->before == value) {
            edits.erase(it);
        } else {
            it->after = std::move(value);
        }
    }

    Settings draftSection(const Text& name) const {
        auto data = source.section(name);
        for (const auto& edit : edits) {
            if (!same(edit.section, name)) continue;
            std::erase_if(data, [&](const auto& pair) { return same(pair.first, edit.key); });
            if (edit.after) data.emplace_back(edit.key, *edit.after);
        }
        return data;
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
        if (same(spec.key, L"shortcut-style")) {
            SendMessageW(entry, CB_RESETCONTENT, 0, 0);
            for (const auto& item : theme.keymaps->entries) {
                const auto label = item.label + (item.builtin ? L"" : L" (user)");
                const auto index = SendMessageW(entry, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
                if (same(value, item.key)) SendMessageW(entry, CB_SETCURSEL, index, 0);
            }
            return true;
        }
        if (!same(spec.key, L"theme")) return false;
        SendMessageW(entry, CB_RESETCONTENT, 0, 0);
        for (const auto& item : theme.themes->entries) {
            const auto label = item.label + (item.builtin ? L"" : L" (user)");
            const auto index = SendMessageW(entry, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
            if (same(value, item.key)) SendMessageW(entry, CB_SETCURSEL, index, 0);
        }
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
            initial[i] = fieldValue(i);
            if (populateResource(fields[i], specs[i], initial[i])) continue;
            if (initial[i] == readField(i)) continue;
            if (const auto options = specs[i].options) {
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
            buildFields(43);
            const auto fonts = selector(FontList, FieldLeft + 174, 43, 23);
            SendMessageW(fonts, CB_SETDROPPEDWIDTH, scale(340), 0);
            if (!customizeColors) {
                control(L"Static", L"Font &profile", -1, 0, ContentLeft, 174, LabelWidth, 13);
                selector(FontScheme, FieldLeft, 171);
            }
            populateFonts();
            button(customizeColors ? L"&Hide colors" : L"&Customize colors…", CustomizeColors, ContentLeft, 149, 100);
            if (!customizeColors) button(L"Save theme &copy", ExportTheme, FieldLeft, 149, 100);
            if (customizeColors) {
                const auto role = selector(ColorRole, FieldLeft, 149);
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
                buildFields(171, 0, std::size(appearance));
                button(L"Reset all &colors", ResetColors, ContentLeft, 193, 100);
            }
            control(L"Static", customizeColors ? L"" : L"Terminal preview", customizeColors ? PresetColor : -1,
                    0, customizeColors ? FieldLeft : ContentLeft, 197, 197, 13);
            control(L"Static", L"", Preview, SS_OWNERDRAW, ContentLeft, 213, 302, 51);
            updatePreview();
        } else if (page == Page::Startup) {
            specs = startup;
            buildFields(43);
            button(L"&Browse…", Browse, 377, 85, 60);
            button(L"Browse…", BrowseBash, 377, 106, 60);
            control(L"Static", L"Check GitHub for new releases in the background.",
                    -1, 0, ContentLeft, 172, 302, 13);
            control(L"Static", L"New tabs can inherit the active terminal’s folder.",
                    -1, 0, ContentLeft, 196, 295, 24);
        } else if (page == Page::Terminal) {
            specs = terminal;
            buildFields(43);
            control(L"Static", L"Scrollback, shell integration, images, and clipboard settings apply to new sessions.",
                    -1, 0, ContentLeft, 252, 302, 13);
        } else if (page == Page::Profiles) {
            buildProfiles();
        } else if (page == Page::Shortcuts) {
            specs = shortcut;
            control(L"Static", L"&Action", -1, 0, ContentLeft, 67, LabelWidth, 13);
            auto list = selector(ShortcutList, FieldLeft, 64);
            for (size_t i = 0; !shortcutName(i).empty(); ++i)
                SendMessageW(list, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(shortcutName(i).data()));
            SendMessageW(list, CB_SETCURSEL, action, 0);
            buildFields(43, 21);
            button(L"&Record", Record, FieldLeft, 111, 72);
            control(L"Static", L"Clear the binding to use the preset. Enter “none” to disable it.",
                    -1, 0, ContentLeft, 139, 295, 25);
        } else {
            control(L"Edit", configPath().c_str(), -1, WS_TABSTOP | WS_BORDER | ES_READONLY | ES_AUTOHSCROLL,
                    ContentLeft, 43, 302, FieldHeight);
            button(L"&Open in Notepad", OpenFile, ContentLeft, 68, 97);
            button(L"&Reload now", ReloadFile, 239, 68, 84);
            EnableWindow(button(L"&Create defaults", CreateDefaults, 331, 68, 106), missingFile);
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

    void buildProfiles() {
        if (!profilesDetected) {
            profilesDetected = true;
            for (const auto* name : {CodexProfileName, ClaudeProfileName})
                if (auto detected = detectLaunchProfile(name)) detectedProfiles.push_back(std::move(*detected));
        }
        const auto names = availableProfiles();
        if (std::ranges::none_of(names, [&](const auto& name) { return same(name, selectedProfile); }))
            selectedProfile = names.empty() ? Text{} : names.front();
        control(L"Static", L"&Profile", -1, 0, ContentLeft, 46, LabelWidth, 13);
        const auto list = selector(ProfileList, FieldLeft, 43);
        for (size_t i = 0; i < names.size(); ++i) {
            SendMessageW(list, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(names[i].c_str()));
            if (same(names[i], selectedProfile)) SendMessageW(list, CB_SETCURSEL, i, 0);
        }
        if (names.empty()) {
            SendMessageW(list, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"No profiles"));
            SendMessageW(list, CB_SETCURSEL, 0, 0);
            EnableWindow(list, FALSE);
        }
        button(L"&New", NewProfile, ContentLeft, 65, 63);
        EnableWindow(button(L"&Copy", CopyProfile, 205, 65, 63), !selectedProfile.empty());
        button(L"&Delete", DeleteProfile, 275, 65, 63);
        profileBody = pageControls.size();
        buildProfileBody(customProfile());
    }

    bool customProfile() const {
        return std::ranges::any_of(profileNames(), [&](const auto& name) { return same(name, selectedProfile); });
    }

    void buildProfileBody(bool custom) {
        EnableWindow(GetDlgItem(window, DeleteProfile), custom);
        if (custom) {
            specs = profileFields;
            buildFields(88);
        } else if (!selectedProfile.empty()) {
            control(L"Static", L"Detected on this computer. Copy this profile to customize it.",
                    -1, 0, ContentLeft, 92, 300, 25);
        }
    }

    Settings effectiveEnvironment() const {
        return draftSection(L"environment:" + selectedProfile);
    }

    Text fieldValue(size_t index) const {
        const auto& spec = specs[index];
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
        if (page == Page::Startup) {
            if (index == 1) return L"Use the default shell";
            if (index == 3) {
                const auto bash = shellPath(Shell::Bash, theme);
                return bash.empty() ? L"Git Bash not detected" : bash;
            }
        }
        if (page == Page::Profiles) {
            if (index == 1) return L"Required";
            if (index == 2) return L"No arguments";
            if (index == 3) return L"Inherit the terminal’s starting folder";
        }
        if (page == Page::Shortcuts && index == 1) {
            const auto preset = fields.empty() ? fieldValue(0) : readField(0);
            const auto* style = theme.keymaps->find(preset);
            if (!style) return {};
            auto bindings = readBindings(theme.shortcuts);
            std::erase_if(bindings, [&](const auto& binding) {
                return binding.action == static_cast<ShortcutAction>(action) ||
                       findEdit(L"shortcuts", Text(shortcutName(static_cast<size_t>(binding.action))));
            });
            for (const auto& edit : edits) {
                if (!same(edit.section, L"shortcuts") || !edit.after ||
                    same(edit.key, Text(shortcutName(action)))) continue;
                if (const auto binding = readBinding(edit.key, *edit.after)) bindings.push_back(*binding);
            }
            const auto command = static_cast<ShortcutAction>(action);
            if (auto it = style->chords.find(command); it != style->chords.end())
                for (const auto& [key, mods] : it->second)
                    if (shortcutFor(*style, bindings, key, mods) == command)
                        return shortcutChord(key, mods) + L" (preset)";
            return L"No preset binding";
        }
        return {};
    }

    void updateColorSpec() {
        colorKey = themeColorKey(colorRole);
        colorSpecs.back() = {colorKey.c_str(), L"Override (#RRGGBB)"};
    }

    void buildFields(int y, int gap = 0, size_t first = 0) {
        for (size_t index = first; index < specs.size(); ++index) {
            const auto& spec = specs[index];
            if (index == 1) y += gap;
            const auto value = fieldValue(index);
            initial.push_back(value);
            const int id = FirstField + static_cast<int>(index);
            control(L"Static", spec.label, -1, 0, ContentLeft, y + 3, LabelWidth, 13);
            const bool multiline = page == Page::Profiles && index == ProfileEnvironment;
            const bool browse = page == Page::Startup && index >= 2;
            HWND entry;
            if (same(spec.key, L"theme") || same(spec.key, L"shortcut-style")) {
                entry = selector(id, FieldLeft, y);
                populateResource(entry, spec, value);
            } else if (spec.options) {
                entry = selector(id, FieldLeft, y);
                for (int option = 0; spec.options[option]; ++option) {
                    const auto* text = spec.options[option];
                    const auto* label = choiceLabel(text);
                    SendMessageW(entry, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
                    if (same(value, text)) SendMessageW(entry, CB_SETCURSEL, option, 0);
                }
            } else {
                entry = control(L"Edit", value.c_str(), id, WS_TABSTOP | WS_BORDER |
                    (multiline ? ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN : ES_AUTOHSCROLL),
                    FieldLeft, y, browse ? 129 : same(spec.key, L"font") ? 171 : FieldWidth, multiline ? 44 : FieldHeight);
                SendMessageW(entry, EM_SETLIMITTEXT, multiline ? 32768 : 8192, 0);
                const auto cue = fieldCue(index);
                if (!cue.empty()) SendMessageW(entry, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(cue.c_str()));
            }
            fields.push_back(entry);
            y += 21;
        }
    }

    Text readField(size_t index) const {
        if (same(specs[index].key, L"shortcut-style")) {
            const auto selected = static_cast<size_t>(SendMessageW(fields[index], CB_GETCURSEL, 0, 0));
            return selected < theme.keymaps->entries.size() ? theme.keymaps->entries[selected].key : initial[index];
        }
        if (same(specs[index].key, L"theme")) {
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
            dirty = readField(index) != initial[index];
        EnableWindow(GetDlgItem(window, Apply), dirty);
        EnableWindow(GetDlgItem(window, Reset),
            lastField >= 0 && static_cast<size_t>(lastField) < fields.size() &&
            (page != Page::Profiles || (lastField >= 2 && static_cast<size_t>(lastField) < ProfileEnvironment)));
    }

    void captureField(size_t index) {
        const auto value = readField(index);
        if (value == initial[index]) return;
        const auto* key = specs[index].key;
        if (page == Page::Shortcuts && index == 1)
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
            if (environment != initial[ProfileEnvironment]) {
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
                auto value = readField(index);
                if (value != initial[index]) editValue(L"profile:" + selectedProfile, specs[index].key, std::move(value));
            }
            if (environment != initial[ProfileEnvironment]) {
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
        rebuild();
        SetFocus(fields.front());
        SendMessageW(fields.front(), EM_SETSEL, 0, -1);
    }

    void removeProfile() {
        if (selectedProfile.empty() || !capture()) return;
        const auto removed = selectedProfile;
        transferProfile(removed, {}, true);
        if (const auto name = draftValue(Text(TerminalSection), L"default-profile"); name && same(*name, removed))
            editValue(Text(TerminalSection), L"default-profile", std::nullopt);
        selectedProfile.clear();
        rebuild();
    }

    void resetField() {
        if (lastField < 0 || static_cast<size_t>(lastField) >= fields.size() || !capture()) {
            setStatus(L"Focus a field first, then choose Reset field.");
            return;
        }
        const auto index = static_cast<size_t>(lastField);
        if (page == Page::Profiles) {
            if (index < 2 || index == ProfileEnvironment) return;
            editValue(L"profile:" + selectedProfile, specs[index].key, std::nullopt);
        } else if (page == Page::Shortcuts && index == 1) {
            editValue(L"shortcuts", Text(shortcutName(action)), std::nullopt);
        } else {
            editValue(Text(TerminalSection), specs[index].key, std::nullopt);
        }
        rebuild();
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
        if (id >= FirstField && id < FirstField + static_cast<int>(fields.size())) {
            if (event == EN_SETFOCUS || event == CBN_SETFOCUS) {
                lastField = id - FirstField;
                updateActions();
            }
            if (event == EN_CHANGE || event == CBN_SELCHANGE) updateActions();
            if (page == Page::Shortcuts && id == FirstField && event == CBN_SELCHANGE) {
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
                        const bool fontSize = index == 1;
                        if (end == value.c_str() || *end || number < (fontSize ? MinFontPoints : 0) ||
                            number > (fontSize ? MaxFontPoints : 40)) return;
                    }
                }
                updatePreview();
            }
            return;
        }
        if (id == Navigation && event == LBN_SELCHANGE) {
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
            const auto folder = std::filesystem::path(configPath()).parent_path() / L"themes";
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
        } else if (id == ProfileList && event == CBN_SELCHANGE) {
            const auto index = SendDlgItemMessageW(window, ProfileList, CB_GETCURSEL, 0, 0);
            const auto names = availableProfiles();
            if (index < 0 || static_cast<size_t>(index) >= names.size() || same(names[index], selectedProfile)) return;
            const auto previous = selectedProfile;
            if (!capture()) {
                const auto old = std::ranges::find_if(names, [&](const auto& name) { return same(name, previous); });
                SendDlgItemMessageW(window, ProfileList, CB_SETCURSEL, old - names.begin(), 0);
                return;
            }
            const bool renamed = !same(previous, selectedProfile);
            selectedProfile = names[index];
            lastField = -1;
            const bool custom = customProfile();
            if (renamed) rebuild();
            else if (custom == !fields.empty()) refreshFields();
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
        } else if (id == ShortcutList && event == CBN_SELCHANGE) {
            const auto index = SendDlgItemMessageW(window, ShortcutList, CB_GETCURSEL, 0, 0);
            if (index < 0 || static_cast<size_t>(index) == action) return;
            // Keep the open list, keyboard focus and preset intact while browsing actions.
            captureField(1);
            action = static_cast<size_t>(index);
            recording = false;
            initial[1] = fieldValue(1);
            const auto cue = fieldCue(1);
            loading = true;
            SetWindowTextW(fields[1], initial[1].c_str());
            SendMessageW(fields[1], EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(cue.c_str()));
            loading = false;
            updateActions();
        } else if (id == Browse) {
            const auto path = chooseFolder(window);
            if (!path.empty() && IsWindow(window) && page == Page::Startup) SetWindowTextW(fields[2], path.c_str());
        } else if (id == BrowseBash) {
            std::wstring path(32768, L'\0');
            OPENFILENAMEW picker{sizeof(picker)};
            picker.hwndOwner = window;
            picker.lpstrFile = path.data();
            picker.nMaxFile = static_cast<DWORD>(path.size());
            picker.lpstrTitle = L"Locate Git for Windows bin\\bash.exe";
            picker.lpstrFilter = L"Git Bash (bash.exe)\0bash.exe\0\0";
            picker.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (GetOpenFileNameW(&picker) && IsWindow(window) && page == Page::Startup)
                SetWindowTextW(fields[3], path.c_str());
        } else if (id == NewProfile) createProfile(false);
        else if (id == CopyProfile) createProfile(true);
        else if (id == DeleteProfile) removeProfile();
        else if (id == Record) { recording = true; setStatus(L"Press the key combination. Press Esc to cancel."); }
        else if (id == Reset) resetField();
        else if (id == OpenFile) openConfigFile(window);
        else if (id == ReloadFile) {
            if (!requestConfigReload()) setStatus(L"Reload unavailable. Restart Still Terminal to reload settings.");
        }
        else if (id == CreateDefaults) {
            if (ensureConfigFile(configPath())) {
                refresh(requestConfigReload() ? L"Configuration file created." :
                    L"Configuration file created. Restart Still Terminal to load it.");
            } else setStatus(L"Could not create config.ini.");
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
        const bool fontChanged = !previewText || previewDpi != dpi || previewStyle.font != draft.font ||
                                 previewStyle.fonts->files != draft.fonts->files || previewStyle.fontFallback != draft.fontFallback ||
                                 previewStyle.points != draft.points || previewStyle.fontLigatures != draft.fontLigatures;
        if (!fontChanged && previewStyle.padding == draft.padding &&
            static_cast<const ThemeColors&>(previewStyle) == static_cast<const ThemeColors&>(draft)) return;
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
    ConfigDocument source;
    std::vector<ConfigEdit> edits;
    std::vector<LaunchProfile> detectedProfiles;
    std::vector<Control> fixed, pageControls;
    std::vector<HWND> fields;
    std::vector<Text> initial;
    std::span<const Field> specs;
    Text selectedProfile;
    Page page = Page::Appearance;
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

HWND openSettings(HWND owner, const Config& config) {
    if (settings) {
        ShowWindow(settings->window, SW_RESTORE);
        SetForegroundWindow(settings->window);
        return settings->window;
    }
    settings = std::make_shared<SettingsWindow>(owner, config);
    const auto dialog = CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_SETTINGS), owner, settingsProcedure, 0);
    if (dialog && settings) {
        if (!lastStatus.empty()) settings->refresh(lastStatus);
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
