#include "window.h"
#include "resource.h"

#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <algorithm>
#include <cwchar>
#include <string_view>
#include <utility>

namespace still {
namespace {
using Text = std::wstring;
constexpr int Navigation = 100, Apply = 101, Reset = 102, Status = 103, Browse = 104, OpenFile = 105,
              ReloadFile = 106, ProfileList = 107, NewProfile = 108, CopyProfile = 109, DeleteProfile = 110,
              ShortcutList = 111, Record = 112, Preview = 113, BrowseBash = 114, CreateDefaults = 115,
              CustomizeColors = 116, ColorRole = 117, ResetColors = 118, PresetColor = 119, FirstField = 200;
enum class Page { Appearance, Startup, Profiles, Shortcuts, Terminal, File };
constexpr const wchar_t* pages[] = {L"Appearance", L"Startup", L"Profiles", L"Shortcuts", L"Terminal", L"Config file"};
constexpr const wchar_t* toggle[] = {L"on", L"off", nullptr};
constexpr const wchar_t* updateChannels[] = {updateChannelKey(UpdateChannel::Automatic),
    updateChannelKey(UpdateChannel::Stable), updateChannelKey(UpdateChannel::Prerelease), nullptr};
const wchar_t* const shells[] = {shellKey(Shell::PowerShell), shellKey(Shell::PowerShell7),
                                 shellKey(Shell::Cmd), shellKey(Shell::Bash), nullptr};
constexpr const wchar_t* presets[] = {L"mac", L"windows", L"tui", nullptr};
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

constexpr const wchar_t* themes[] = {L"still-dark", L"still-light", nullptr};
constexpr Field appearance[] = {
    {L"font", L"&Font family", DefaultTerminalFont}, {L"font-size", L"Font &size (pt)", L"12"},
    {L"font-ligatures", L"&Ligatures", L"on", toggle}, {L"padding", L"&Padding (DIP)", L"12"},
    {L"theme", L"&Theme", themes[0], themes},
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
constexpr Field profile[] = {
    {L"", L"&Name"}, {L"executable", L"&Executable"}, {L"arguments", L"&Arguments"}, {L"directory", L"&Folder"},
    {L"clipboard-write", L"Clipboard &write", L"", profileClipboardPolicies},
    {L"clipboard-read", L"Clipboard &read", L"", profileClipboardPolicies},
    {L"", L"En&vironment (KEY=value)"},
};
constexpr size_t ProfileEnvironment = std::size(profile) - 1;
constexpr Field shortcut[] = {{L"shortcut-style", L"&Preset", L"mac", presets}, {L"", L"&Binding (optional)"}};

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
    if (key == L"theme") return themes[config.lightTheme ? 1 : 0];
    if (key == L"shell") return shellKey(config.shell);
    if (key == L"default-profile") return config.defaultProfile;
    if (key == L"directory") return config.directory;
    if (key == L"bash") return config.bash;
    if (key == L"check-for-updates") return toggleValue(config.automaticUpdateChecks);
    if (key == L"update-channel") return updateChannelKey(config.updateChannel);
    if (key == L"shortcut-style") {
        if (config.shortcutStyle == ShortcutStyle::Windows) return L"windows";
        return config.shortcutStyle == ShortcutStyle::Tui ? L"tui" : L"mac";
    }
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
    if (value == L"still-dark") return L"Still Dark";
    if (value == L"still-light") return L"Still Light";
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
        SendMessageW(navigation, LB_SETITEMHEIGHT, 0, scale(32));
        for (const auto* label : pages) SendMessageW(navigation, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
        SendMessageW(navigation, LB_SETCURSEL, 0, 0);
        status = control(L"Static", L"", Status, 0, ContentLeft, 267, 301, 17);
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
        if (brush) DeleteObject(brush);
        if (fieldBrush) DeleteObject(fieldBrush);
        if (activeFieldBrush) DeleteObject(activeFieldBrush);
        brush = CreateSolidBrush(paper);
        fieldBrush = CreateSolidBrush(field);
        activeFieldBrush = CreateSolidBrush(winColor(highContrast ? palette.field : palette.hover));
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
            command(LOWORD(wparam), HIWORD(wparam));
            return TRUE;
        case WM_CLOSE: close(); return TRUE;
        case WM_SETTINGCHANGE:
        case WM_SYSCOLORCHANGE:
            updateTheme();
            break;
        case WM_DPICHANGED:
            PostMessageW(window, WM_APP + 1, 0, 0);
            break;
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
                SetTextColor(dc, IsWindowEnabled(child) ? ink : winColor(palette.disabled));
                const bool active = editActive(child) && !highContrast;
                SetBkColor(dc, active ? winColor(palette.hover) : field);
                return reinterpret_cast<INT_PTR>(active ? activeFieldBrush : fieldBrush);
            }
            auto dc = reinterpret_cast<HDC>(wparam);
            const bool editable = message == WM_CTLCOLOREDIT || message == WM_CTLCOLORLISTBOX ||
                                  isEdit(reinterpret_cast<HWND>(lparam));
            SetTextColor(dc, ink);
            SetBkColor(dc, editable ? field : paper);
            return reinterpret_cast<INT_PTR>(editable ? fieldBrush : brush);
        }
        case WM_DRAWITEM: {
            const auto& item = *reinterpret_cast<DRAWITEMSTRUCT*>(lparam);
            if (item.CtlID == Preview) drawPreview(item.hDC, item.rcItem);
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
            SendMessageW(child.window, CB_SETITEMHEIGHT, 0, scale(28));
        } else if (isEdit(child.window)) {
            SendMessageW(child.window, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(scale(8), scale(8)));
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
            styleChromeButton(child);
            SetWindowSubclass(child, editProcedure, 2, reinterpret_cast<DWORD_PTR>(this));
            if (style & WS_VSCROLL) styleChromeScroll(child, palette);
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
            WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS,
            x, y, width, 132);
        styleChromeButton(child);
        SetWindowSubclass(child, selectorProcedure, 2, reinterpret_cast<DWORD_PTR>(this));
        COMBOBOXINFO info{sizeof(info)};
        if (GetComboBoxInfo(child, &info)) styleChromeScroll(info.hwndList, palette, true);
        return child;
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
            message == WM_LBUTTONUP || message == WM_LBUTTONDOWN)
            InvalidateRect(combo, nullptr, FALSE);
        return result;
    }

    static LRESULT CALLBACK editProcedure(HWND edit, UINT message, WPARAM wparam, LPARAM lparam,
                                           UINT_PTR id, DWORD_PTR data) {
        auto& settings = *reinterpret_cast<SettingsWindow*>(data);
        if (message == WM_NCPAINT) {
            settings.drawEditFrame(edit);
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

    static bool editActive(HWND edit) {
        return IsWindowEnabled(edit) && (GetFocus() == edit || chromeButtonHovered(edit));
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
        SetDCBrushColor(dc, editActive(edit) && !highContrast ? winColor(palette.hover) : field);
        const bool focused = GetFocus() == edit;
        const bool enabled = IsWindowEnabled(edit) != FALSE;
        SetDCPenColor(dc, winColor(focused ? palette.focus : enabled ? palette.edge : palette.disabled));
        RoundRect(dc, frame.left, frame.top, frame.right, frame.bottom, scale(8), scale(8));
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

    void drawSelector(HWND combo, HDC dc) const {
        RECT rect{};
        GetClientRect(combo, &rect);
        const bool open = SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0) != 0;
        const bool focused = GetFocus() == combo || open;
        const bool enabled = IsWindowEnabled(combo) != FALSE;
        const auto edge = winColor(focused ? palette.focus : palette.edge);
        const auto textColor = enabled ? ink : winColor(palette.disabled);
        const int saved = SaveDC(dc);
        FillRect(dc, &rect, brush);
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(DC_PEN));
        SetDCBrushColor(dc, enabled && !highContrast && (focused || chromeButtonHovered(combo)) ? winColor(palette.hover) : field);
        SetDCPenColor(dc, edge);
        RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, scale(8), scale(8));
        SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(combo, WM_GETFONT, 0, 0)));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, textColor);
        auto label = rect;
        label.left += scale(9);
        label.right -= scale(28);
        const auto index = static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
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
        FillRect(dc, &rect, fieldBrush);
        const int saved = SaveDC(dc);
        if (selected) {
            InflateRect(&rect, -scale(3), -scale(2));
            SelectObject(dc, GetStockObject(DC_BRUSH));
            SelectObject(dc, GetStockObject(NULL_PEN));
            SetDCBrushColor(dc, winColor(palette.selected));
            RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, scale(8), scale(8));
            if (navigationItem) {
                SetDCBrushColor(dc, winColor(highContrast ? palette.selectedInk : palette.focus));
                const RECT mark{rect.left + scale(3), rect.top + scale(5), rect.left + scale(5), rect.bottom - scale(5)};
                FillRect(dc, &mark, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            }
            if (focused) {
                SetDCBrushColor(dc, winColor(highContrast ? palette.selectedInk : palette.focus));
                FrameRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            }
        }
        rect = item.rcItem;
        rect.left += scale(navigationItem ? 14 : 10);
        rect.right -= scale(8);
        const auto label = itemText(item.hwndItem, static_cast<int>(item.itemID),
            navigationItem ? LB_GETTEXTLEN : CB_GETLBTEXTLEN, navigationItem ? LB_GETTEXT : CB_GETLBTEXT);
        SetTextColor(dc, selected ? winColor(palette.selectedInk) : ink);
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

    void rebuild() {
        const auto focus = GetFocus();
        const int id = focus && IsChild(window, focus) ? GetDlgCtrlID(focus) : 0;
        createPage();
        if (auto restored = GetDlgItem(window, id); id && restored && IsWindowEnabled(restored)) SetFocus(restored);
        else if (id) SetFocus(navigation);
    }

    void createPage() {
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
            button(customizeColors ? L"&Hide colors" : L"&Customize colors…", CustomizeColors, ContentLeft, 149, 100);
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
        dynamic = false;
        updateActions();
        // Show the page after its controls are styled, populated, and positioned.
        auto after = navigation;
        for (const auto& child : pageControls) {
            if (GetDlgCtrlID(child.window) == Preview) continue;
            SetWindowPos(child.window, after, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            after = child.window;
        }
        loading = false;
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
        const auto customNames = profileNames();
        const bool custom = std::ranges::any_of(customNames, [&](const auto& name) { return same(name, selectedProfile); });
        EnableWindow(button(L"&Delete", DeleteProfile, 275, 65, 63), custom);
        if (custom) {
            specs = profile;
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
            const auto style = preset == L"windows" ? ShortcutStyle::Windows :
                               preset == L"tui" ? ShortcutStyle::Tui : ShortcutStyle::Mac;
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
            constexpr GhosttyMods mods[] = {GHOSTTY_MODS_CTRL, GHOSTTY_MODS_ALT, GHOSTTY_MODS_SHIFT,
                GHOSTTY_MODS_CTRL | GHOSTTY_MODS_SHIFT, GHOSTTY_MODS_ALT | GHOSTTY_MODS_SHIFT,
                GHOSTTY_MODS_CTRL | GHOSTTY_MODS_ALT};
            for (const auto chordMods : mods)
                for (WPARAM key = 1; key <= 0xfe; ++key)
                    if (shortcutFor(style, bindings, key, chordMods) == static_cast<ShortcutAction>(action))
                        if (const auto chord = shortcutChord(key, chordMods); !chord.empty()) return chord + L" (preset)";
            return L"No preset binding";
        }
        return {};
    }

    void updateColorSpec() {
        colorKey = colorRole < std::size(ThemeColorFields) ? ThemeColorFields[colorRole].key :
            ansiColorKey(colorRole - std::size(ThemeColorFields));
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
            if (spec.options) {
                entry = selector(id, FieldLeft, y);
                for (int option = 0; spec.options[option]; ++option) {
                    const auto* text = spec.options[option];
                    const auto* label = choiceLabel(text);
                    SendMessageW(entry, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
                    if (same(value, text)) SendMessageW(entry, CB_SETCURSEL, option, 0);
                }
            } else {
                entry = control(L"Edit", value.c_str(), id, WS_TABSTOP | WS_BORDER |
                    (multiline ? ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_VSCROLL : ES_AUTOHSCROLL),
                    FieldLeft, y, browse ? 129 : FieldWidth, multiline ? 25 : FieldHeight);
                SendMessageW(entry, EM_SETLIMITTEXT, multiline ? 32768 : 8192, 0);
                const auto cue = fieldCue(index);
                if (!cue.empty()) SendMessageW(entry, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(cue.c_str()));
            }
            fields.push_back(entry);
            y += page == Page::Profiles ? 19 : 21;
        }
    }

    Text readField(size_t index) const {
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

    bool capture() {
        if (fields.empty()) return true;
        if (page == Page::Profiles) {
            const auto name = readField(0);
            if (!same(name, selectedProfile) && (!profileNameValid(name) ||
                std::ranges::any_of(profileNames(), [&](const auto& existing) { return same(existing, name); }))) {
                setStatus(L"Enter a unique profile name without brackets.");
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
                        setStatus(L"Enter one KEY=value environment variable per line.");
                        return false;
                    }
                    const auto key = line.substr(0, equal);
                    if (key.find_first_of(L" \t") != key.npos || key.starts_with(L';') || key.starts_with(L'#') ||
                        key.starts_with(L'[') ||
                        std::ranges::any_of(variables, [&](const auto& pair) { return same(pair.first, key); })) {
                        setStatus(L"Environment variable names must be unique and contain no spaces.");
                        return false;
                    }
                    variables.emplace_back(key, line.substr(equal + 1));
                }
            }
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
            for (size_t index = 0; index < fields.size(); ++index) {
                auto value = readField(index);
                if (value == initial[index]) continue;
                if (page == Page::Shortcuts && index == 1)
                    editValue(L"shortcuts", Text(shortcutName(action)), value.empty() ? std::nullopt : std::optional(value));
                else if (value.empty() && (same(specs[index].key, L"font") ||
                         (page == Page::Appearance && isThemeColorKey(specs[index].key))))
                    editValue(Text(TerminalSection), specs[index].key, std::nullopt);
                else editValue(Text(TerminalSection), specs[index].key, std::move(value));
            }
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
                L"\r\nYour edit: " + display(edit.after) +
                L"\r\n\r\nChoose Yes to keep your edit or No to use the file value.";
            const auto response = MessageBoxW(window, description.c_str(), L"Settings changed on disk",
                                              MB_YESNOCANCEL | MB_ICONWARNING | MB_DEFBUTTON3);
            if (!IsWindow(window)) return false;
            if (response == IDYES) edit.before = std::move(conflict.onDisk);
            else if (response == IDNO) changes.erase(changes.begin() + conflict.index);
            else { setStatus(error); return false; }
        }
        const auto saveWarning = std::move(error);
        edits.clear();
        if (auto latest = readConfigDocument(configPath(), error)) source = std::move(*latest);
        missingFile = !source.exists;
        rebuild();
        setStatus(L"Settings saved. Applying…");
        requestConfigReload();
        if (!saveWarning.empty()) {
            const auto settingsWindow = window;
            MessageBoxW(settingsWindow, saveWarning.c_str(), L"Settings changed on disk", MB_OK | MB_ICONWARNING);
            if (!IsWindow(settingsWindow)) return false;
        }
        return true;
    }

    void close() {
        if (!capture() || !edits.empty()) {
            if (MessageBoxW(window, L"Discard unsaved settings?", L"Still Terminal Settings",
                            MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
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
            if (page == Page::Appearance && (event == EN_CHANGE || event == CBN_SELCHANGE))
                updatePreview();
            return;
        }
        if (id == Navigation && event == LBN_SELCHANGE) {
            if (!capture()) {
                SendMessageW(navigation, LB_SETCURSEL, static_cast<WPARAM>(page), 0);
                return;
            }
            page = static_cast<Page>(SendMessageW(navigation, LB_GETCURSEL, 0, 0));
            lastField = -1;
            createPage();
        } else if (id == CustomizeColors && event == BN_CLICKED) {
            if (!capture()) return;
            customizeColors = !customizeColors;
            lastField = -1;
            rebuild();
        } else if (id == ColorRole && event == CBN_SELCHANGE) {
            const auto selected = SendDlgItemMessageW(window, ColorRole, CB_GETCURSEL, 0, 0);
            if (selected == CB_ERR || !capture()) return;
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
            for (const auto& roleField : ThemeColorFields)
                editValue(Text(TerminalSection), roleField.key, std::nullopt);
            for (size_t index = 0; index < std::size(AnsiColorNames); ++index)
                editValue(Text(TerminalSection), ansiColorKey(index), std::nullopt);
            rebuild();
        } else if (id == ProfileList && event == CBN_SELCHANGE) {
            const auto index = SendDlgItemMessageW(window, ProfileList, CB_GETCURSEL, 0, 0);
            const auto names = availableProfiles();
            if (index >= 0 && static_cast<size_t>(index) < names.size() && capture()) {
                selectedProfile = names[index];
                rebuild();
            }
        } else if (id == ShortcutList && event == CBN_SELCHANGE) {
            if (!capture()) return;
            const auto index = SendDlgItemMessageW(window, ShortcutList, CB_GETCURSEL, 0, 0);
            if (index < 0) return;
            action = static_cast<size_t>(index);
            rebuild();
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
        else if (id == ReloadFile) requestConfigReload();
        else if (id == CreateDefaults) {
            if (ensureConfigFile(configPath())) {
                refresh(L"Configuration file created.");
                requestConfigReload();
            } else setStatus(L"Could not create config.ini.");
        }
        else if (id == Apply) save();
        else if (id == IDOK) { if (save()) DestroyWindow(window); }
        else if (id == IDCANCEL) close();
    }

    void updatePreview() {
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
        if (customizeColors) {
            Config preset;
            applyAppearance(preset, {{L"theme", readField(std::size(appearance) - 1)}});
            uint32_t inherited;
            if (colorRole < std::size(ThemeColorFields)) {
                inherited = preset.*ThemeColorFields[colorRole].member;
                if (inherited == DefaultThemeColor)
                    inherited = colorRole == 2 ? preset.foreground : preset.background;
            } else {
                const auto index = colorRole - std::size(ThemeColorFields);
                inherited = preset.ansi[index];
                if (inherited == DefaultThemeColor) {
                    std::array<GhosttyColorRgb, 256> ansiPalette{};
                    ghostty_color_palette_default(ansiPalette.data());
                    const auto value = ansiPalette[index];
                    inherited = (uint32_t{value.r} << 16) | (uint32_t{value.g} << 8) | value.b;
                }
            }
            wchar_t label[48]{};
            swprintf_s(label, L"Preset #%06X%s", inherited, readField(fields.size() - 1).empty() ? L"" : L"  ·  Override");
            SetDlgItemTextW(window, PresetColor, label);
        }
        Config draft;
        applyAppearance(draft, values);
        if (customizeColors) EnableWindow(GetDlgItem(window, ResetColors), !draft.colorOverrides.empty());
        const auto dpi = GetDpiForWindow(window);
        if (!previewText || previewDpi != dpi || previewStyle.font != draft.font ||
            previewStyle.points != draft.points || previewStyle.fontLigatures != draft.fontLigatures) {
            Graphics prepared;
            bool ready = prepared.prepareFont(draft, dpi, false);
            if (!ready) {
                auto fallback = draft;
                fallback.font = DefaultTerminalFont;
                ready = prepared.prepareFont(fallback, dpi, false);
            }
            if (ready) previewText = prepared.previewLayout(L"PS>  x => y   x != y");
        }
        previewStyle = std::move(draft);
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
        const auto systemColor = [](int id) {
            const auto color = GetSysColor(id);
            return (static_cast<uint32_t>(GetRValue(color)) << 16) | (GetGValue(color) << 8) | GetBValue(color);
        };
        const int inset = MulDiv(previewStyle.padding, previewDpi, 96);
        const int margin = MulDiv(12, previewDpi, 96);
        const int left = rect.left + margin, right = rect.right - margin;
        const bool showSwatches = right - left >= 32 && rect.bottom - rect.top >= 4 * margin;
        const auto background = highContrast ? systemColor(COLOR_WINDOW) : previewStyle.background;
        const auto foreground = highContrast ? systemColor(COLOR_WINDOWTEXT) : previewStyle.foreground;
        const auto swatchBrush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
        // Keep D2D's DC target above the GDI samples, including on a partial repaint.
        auto textArea = rect;
        const auto previous = SetDCBrushColor(dc, winColor(background));
        FillRect(dc, &rect, swatchBrush);
        SetDCBrushColor(dc, previous);
        if (showSwatches) textArea.bottom -= 2 * margin;
        previewGraphics.drawPreview(dc, textArea, inset, background, foreground, previewText.Get());
        if (!showSwatches) return;
        const auto saved = SaveDC(dc);
        if (!saved) return;
        SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(window, WM_GETFONT, 0, 0)));
        std::array<GhosttyColorRgb, 256> ansiPalette{};
        ghostty_color_palette_default(ansiPalette.data());
        for (size_t index = 0; index < previewStyle.ansi.size(); ++index) {
            const auto value = ansiPalette[index];
            const auto custom = previewStyle.ansi[index];
            const auto swatchColor = custom == DefaultThemeColor ? RGB(value.r, value.g, value.b) : winColor(custom);
            const int x = left + (right - left) * static_cast<int>(index) / 16;
            const RECT tile{x, rect.bottom - 2 * margin,
                            left + (right - left) * static_cast<int>(index + 1) / 16 - 1, rect.bottom - margin};
            SetDCBrushColor(dc, highContrast ? GetSysColor(index < 8 ? COLOR_WINDOWTEXT : COLOR_HIGHLIGHT) : swatchColor);
            FillRect(dc, &tile, swatchBrush);
        }
        const int y = rect.bottom - 4 * margin + MulDiv(5, previewDpi, 96);
        const auto sample = [&](const wchar_t* text, int x, COLORREF background, COLORREF foreground) {
            SetBkMode(dc, OPAQUE);
            SetBkColor(dc, background);
            SetTextColor(dc, foreground);
            TextOutW(dc, x, y, text, static_cast<int>(wcslen(text)));
        };
        sample(L" Selected ", left,
               highContrast ? GetSysColor(COLOR_HIGHLIGHT) : winColor(previewStyle.selectionBackground),
               highContrast ? GetSysColor(COLOR_HIGHLIGHTTEXT) : winColor(previewStyle.selectionForeground));
        sample(L" Cursor ", left + (right - left) / 2,
               highContrast ? GetSysColor(COLOR_WINDOWTEXT) :
                   winColor(previewStyle.cursor == DefaultThemeColor ? previewStyle.foreground : previewStyle.cursor),
               highContrast ? GetSysColor(COLOR_WINDOW) :
                   winColor(previewStyle.cursorText == DefaultThemeColor ? previewStyle.background : previewStyle.cursorText));
        RestoreDC(dc, saved);
    }

    void setStatus(const Text& message) {
        if (status) SetWindowTextW(status, message.c_str());
    }

    HWND owner;
    Config theme;
    ChromePalette palette;
    DialogChrome chrome;
    Config defaults;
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
    size_t action = 0;
    int lastField = -1;
    HWND navigation = nullptr, status = nullptr, heading = nullptr;
    HFONT headingFont = nullptr;
    HBRUSH brush = nullptr, fieldBrush = nullptr, activeFieldBrush = nullptr;
    COLORREF paper{}, field{}, ink{};
    bool dynamic = false, loading = false, highContrast = false, profilesDetected = false, missingFile = false;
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
