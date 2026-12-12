#include "window.h"
#include "resource.h"

#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <algorithm>
#include <string_view>
#include <utility>

namespace still {
namespace {
using Text = std::wstring;
constexpr int Navigation = 100, Apply = 101, Reset = 102, Status = 103, Browse = 104, OpenFile = 105,
              ReloadFile = 106, ProfileList = 107, NewProfile = 108, CopyProfile = 109, DeleteProfile = 110,
              ShortcutList = 111, Record = 112, Preview = 113, BrowseBash = 114, CreateDefaults = 115, FirstField = 200;
enum class Page { Appearance, Startup, Profiles, Shortcuts, Terminal, File };
constexpr const wchar_t* pages[] = {L"Appearance", L"Startup", L"Profiles", L"Shortcuts", L"Terminal", L"Config file"};
constexpr const wchar_t* toggle[] = {L"on", L"off", nullptr};
constexpr const wchar_t* keyboard[] = {L"native", L"vt", nullptr};
constexpr const wchar_t* profileKeyboard[] = {L"", L"native", L"vt", nullptr};
constexpr const wchar_t* shells[] = {L"powershell", L"pwsh", L"cmd", L"bash", nullptr};
constexpr const wchar_t* presets[] = {L"mac", L"windows", L"tui", nullptr};
constexpr const wchar_t* shiftEnter[] = {L"", L"ctrl-j", nullptr};
constexpr std::wstring_view TerminalSection = L"terminal";

struct Field {
    const wchar_t* key;
    const wchar_t* label;
    const wchar_t* fallback = L"";
    const wchar_t* const* options = nullptr;
};

constexpr Field appearance[] = {
    {L"font", L"&Font family", DefaultTerminalFont}, {L"font-size", L"Font &size (pt)", L"12"},
    {L"font-ligatures", L"&Ligatures", L"on", toggle}, {L"padding", L"&Padding (DIP)", L"12"},
    {L"foreground", L"Fore&ground (#RRGGBB)", L"#e2e4e9"}, {L"background", L"&Background (#RRGGBB)", L"#15171b"},
};
constexpr Field startup[] = {
    {L"shell", L"Default &shell", L"powershell", shells}, {L"default-profile", L"Default &profile"},
    {L"directory", L"Starting &folder", L"%USERPROFILE%"}, {L"bash", L"Git &Bash executable"},
};
constexpr Field terminal[] = {
    {L"input-mode", L"&Input mode", L"native", keyboard}, {L"bell", L"&Bell", L"on", toggle},
    {L"scroll-on-input", L"&Scroll on input", L"on", toggle}, {L"scrollback-mib", L"Scroll&back (MiB)", L"16"},
    {L"shell-integration", L"Shell inte&gration", L"on", toggle},
    {L"shell-integration-cursor", L"Integration &cursor", L"on", toggle},
    {L"kitty-image-previews", L"&Kitty image previews", L"on", toggle},
};
constexpr Field profile[] = {
    {L"", L"&Name"}, {L"executable", L"&Executable"}, {L"arguments", L"&Arguments"}, {L"directory", L"&Folder"},
    {L"input-mode", L"&Input mode (optional)", L"", profileKeyboard},
    {L"shift-enter", L"Shift+Enter", L"", shiftEnter}, {L"clipboard-write", L"&Write clipboard", L"off", toggle},
    {L"", L"En&vironment (KEY=value)"},
};
constexpr Field shortcut[] = {{L"shortcut-style", L"&Preset", L"mac", presets}, {L"", L"&Binding (optional)"}};

Text getText(HWND control) {
    Text text(static_cast<size_t>(GetWindowTextLengthW(control)) + 1, L'\0');
    text.resize(GetWindowTextW(control, text.data(), static_cast<int>(text.size())));
    return text;
}

bool same(const Text& a, const Text& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }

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
    explicit SettingsWindow(const Config& config) : theme(config) {}
    ~SettingsWindow() { if (brush) DeleteObject(brush); if (fieldBrush) DeleteObject(fieldBrush); }

    HWND window = nullptr;
    bool recording = false;

    void initialize(HWND dialog) {
        window = dialog;
        std::wstring error;
        if (auto document = readConfigDocument(configPath(), error)) {
            missingFile = !document->exists;
            source = std::move(*document);
        }
        updateTheme();

        navigation = control(L"ListBox", L"", Navigation, WS_TABSTOP | WS_BORDER | LBS_NOTIFY, 9, 12, 103, 223);
        for (const auto* label : pages) SendMessageW(navigation, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
        SendMessageW(navigation, LB_SETCURSEL, 0, 0);
        status = control(L"Static", L"", Status, 0, 10, 239, 418, 22);
        button(L"&Reset field", Reset, 10, 266, 76);
        button(L"&Apply", Apply, 248, 266, 56);
        button(L"&OK", IDOK, 310, 266, 56);
        button(L"&Cancel", IDCANCEL, 372, 266, 56);
        SendMessageW(window, DM_SETDEFID, IDOK, 0);
        createPage();
        setStatus(error);
    }

    void updateTheme() {
        highContrast = highContrastEnabled();
        paper = color(5, COLOR_WINDOW);
        field = color(10, COLOR_WINDOW);
        ink = color(100, COLOR_WINDOWTEXT);
        if (brush) DeleteObject(brush);
        if (fieldBrush) DeleteObject(fieldBrush);
        brush = CreateSolidBrush(paper);
        fieldBrush = CreateSolidBrush(field);
        BOOL dark = !highContrast && ((theme.background >> 16) & 255) < 128;
        DwmSetWindowAttribute(window, 20, &dark, sizeof(dark));
        InvalidateRect(window, nullptr, TRUE);
    }

    void refresh(const Text& message) {
        if (loading) return;
        if (!capture()) return;
        Text error;
        if (const auto latest = readConfigDocument(configPath(), error)) {
            // Keep each edit's original value for conflict detection. Refresh the other fields.
            missingFile = !latest->exists;
            if (latest->exists) source = *latest;
        }
        if (const auto* config = activeConfig()) {
            theme = *config;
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
            for (const auto& child : fixed) place(child);
            for (const auto& child : pageControls) place(child);
            break;
        case WM_CTLCOLORDLG:
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX: {
            if (highContrast) return FALSE;
            auto dc = reinterpret_cast<HDC>(wparam);
            const bool editable = message == WM_CTLCOLOREDIT || message == WM_CTLCOLORLISTBOX;
            SetTextColor(dc, ink);
            SetBkColor(dc, editable ? field : paper);
            return reinterpret_cast<INT_PTR>(editable ? fieldBrush : brush);
        }
        case WM_DRAWITEM: {
            const auto& item = *reinterpret_cast<DRAWITEMSTRUCT*>(lparam);
            if (item.CtlID == Preview) drawPreview(item);
            else if (item.CtlType == ODT_BUTTON) {
                const bool disabled = (item.itemState & ODS_DISABLED) != 0;
                const bool pressed = !disabled && (item.itemState & ODS_SELECTED) != 0;
                const bool focused = !disabled && (item.itemState & ODS_FOCUS) != 0;
                const bool hot = !disabled && (pressed || chromeButtonHovered(item.hwndItem));
                const unsigned base = item.CtlID == IDOK ? 22 : 10;
                drawChromeButton(item, paper,
                    color(base + (pressed ? 14 : hot ? 7 : 0), hot ? COLOR_HIGHLIGHT : COLOR_BTNFACE),
                    color(focused ? 78 : 27, focused ? COLOR_HIGHLIGHT : COLOR_BTNSHADOW),
                    color(disabled ? 48 : 100, disabled ? COLOR_GRAYTEXT : hot ? COLOR_HIGHLIGHTTEXT : COLOR_BTNTEXT));
            }
            else return FALSE;
            return TRUE;
        }
        }
        return FALSE;
    }

private:
    void place(const Control& child) const {
        auto rectangle = child.position;
        MapDialogRect(window, &rectangle);
        SetWindowPos(child.window, nullptr, rectangle.left, rectangle.top, rectangle.right - rectangle.left,
                     rectangle.bottom - rectangle.top, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    HWND control(const wchar_t* klass, const wchar_t* label, int id, DWORD style, int x, int y, int w, int h) {
        const auto child = CreateWindowExW(0, klass, label, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
                                           window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
        SendMessageW(child, WM_SETFONT, SendMessageW(window, WM_GETFONT, 0, 0), FALSE);
        auto& controls = dynamic ? pageControls : fixed;
        controls.push_back({child, {x, y, x + w, y + h}});
        place(controls.back());
        return child;
    }

    HWND button(const wchar_t* label, int id, int x, int y, int w) {
        auto child = control(L"Button", label, id, WS_TABSTOP | BS_OWNERDRAW, x, y, w, 16);
        styleChromeButton(child);
        return child;
    }

    COLORREF color(unsigned amount, int system) const {
        return highContrast ? GetSysColor(system) : winColor(blend(theme.background, theme.foreground, amount));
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
        auto sections = source.sections();
        for (const auto& edit : edits)
            if (std::ranges::none_of(sections, [&](const auto& name) { return same(name, edit.section); }))
                sections.push_back(edit.section);
        std::vector<Text> names;
        for (const auto& name : sections)
            if (name.size() > 8 && _wcsnicmp(name.c_str(), L"profile:", 8) == 0 &&
                draftValue(name, L"executable")) names.push_back(name.substr(8));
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
        for (const auto& child : pageControls) DestroyWindow(child.window);
        pageControls.clear();
        fields.clear();
        initial.clear();
        specs = {};
        dynamic = true;
        if (page == Page::Appearance) {
            specs = appearance;
            buildFields(17);
            control(L"Static", L"", Preview, SS_OWNERDRAW, 124, 158, 304, 71);
        } else if (page == Page::Startup) {
            specs = startup;
            buildFields(17);
            button(L"&Browse…", Browse, 368, 59, 60);
            button(L"Browse…", BrowseBash, 368, 80, 60);
            control(L"Static", L"An empty profile uses the default shell. New sessions can inherit the active folder.",
                    -1, 0, 124, 118, 302, 32);
        } else if (page == Page::Terminal) {
            specs = terminal;
            buildFields(17);
            control(L"Static", L"Scrollback, integration and image capability apply to new sessions.",
                    -1, 0, 124, 180, 302, 28);
        } else if (page == Page::Profiles) {
            buildProfiles();
        } else if (page == Page::Shortcuts) {
            specs = shortcut;
            control(L"Static", L"&Action", -1, 0, 124, 41, 108, 12);
            auto list = control(L"ComboBox", L"", ShortcutList, WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
                                237, 38, 190, 115);
            for (size_t i = 0; !shortcutName(i).empty(); ++i)
                SendMessageW(list, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(shortcutName(i).data()));
            SendMessageW(list, CB_SETCURSEL, action, 0);
            buildFields(17, 22);
            button(L"&Record", Record, 237, 85, 72);
            control(L"Static", L"Use the preset when empty. Enter “none” to disable an action.",
                    -1, 0, 124, 111, 302, 27);
        } else {
            control(L"Static", L"Configuration file", -1, 0, 124, 18, 300, 12);
            control(L"Edit", configPath().c_str(), -1, WS_TABSTOP | WS_BORDER | ES_READONLY | ES_AUTOHSCROLL,
                    124, 35, 302, 16);
            button(L"&Open in Notepad", OpenFile, 124, 60, 97);
            button(L"&Reload now", ReloadFile, 229, 60, 84);
            EnableWindow(button(L"&Create defaults", CreateDefaults, 321, 60, 105), missingFile);
        }
        dynamic = false;
        auto after = navigation;
        for (const auto& child : pageControls) {
            SetWindowPos(child.window, after, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            after = child.window;
        }
        EnableWindow(GetDlgItem(window, Reset), !fields.empty());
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
        control(L"Static", L"&Profile", -1, 0, 124, 16, 55, 12);
        const auto list = control(L"ComboBox", L"", ProfileList, WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
                                  181, 12, 247, 115);
        for (size_t i = 0; i < names.size(); ++i) {
            SendMessageW(list, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(names[i].c_str()));
            if (same(names[i], selectedProfile)) SendMessageW(list, CB_SETCURSEL, i, 0);
        }
        button(L"&New", NewProfile, 124, 33, 63);
        EnableWindow(button(L"&Copy", CopyProfile, 194, 33, 63), !selectedProfile.empty());
        const bool custom = draftValue(L"profile:" + selectedProfile, L"executable").has_value();
        EnableWindow(button(L"&Delete", DeleteProfile, 264, 33, 63), custom);
        if (custom) {
            specs = profile;
            buildFields(55);
        } else if (!selectedProfile.empty()) {
            control(L"Static", L"Detected on this computer. Copy this profile to customize it.",
                    -1, 0, 124, 63, 302, 27);
        }
    }

    Text fieldValue(size_t index) const {
        const auto& spec = specs[index];
        if (page == Page::Profiles) {
            if (index == 0) return selectedProfile;
            if (index == 7) {
                Text variables;
                for (const auto& [key, value] : draftSection(L"environment:" + selectedProfile))
                    variables += key + L"=" + value + L"\r\n";
                return variables;
            }
            return draftValue(L"profile:" + selectedProfile, spec.key).value_or(spec.fallback);
        }
        if (page == Page::Shortcuts && index == 1)
            return draftValue(L"shortcuts", Text(shortcutName(action))).value_or(L"");
        return draftValue(Text(TerminalSection), spec.key).value_or(spec.fallback);
    }

    void buildFields(int y, int gap = 0) {
        for (size_t index = 0; index < specs.size(); ++index) {
            const auto& spec = specs[index];
            if (index == 1) y += gap;
            const auto value = fieldValue(index);
            initial.push_back(value);
            const int id = FirstField + static_cast<int>(index);
            control(L"Static", spec.label, -1, 0, 124, y + 3, 110, 13);
            const bool multiline = page == Page::Profiles && index == 7;
            const bool browse = page == Page::Startup && index >= 2;
            HWND entry;
            if (spec.options) {
                entry = control(L"ComboBox", L"", id, WS_TABSTOP | CBS_DROPDOWNLIST,
                                237, y, 190, 110);
                for (int option = 0; spec.options[option]; ++option) {
                    const auto* text = spec.options[option];
                    SendMessageW(entry, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text[0] ? text : L"(inherit)"));
                    if (same(value, text)) SendMessageW(entry, CB_SETCURSEL, option, 0);
                }
            } else {
                entry = control(L"Edit", value.c_str(), id, WS_TABSTOP | WS_BORDER |
                    (multiline ? ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_VSCROLL : ES_AUTOHSCROLL),
                    237, y, browse ? 124 : 190, multiline ? 33 : 16);
                SendMessageW(entry, EM_SETLIMITTEXT, multiline ? 32768 : 8192, 0);
            }
            fields.push_back(entry);
            y += 21;
        }
    }

    Text readField(size_t index) const {
        if (const auto* options = specs[index].options) {
            const auto selected = SendMessageW(fields[index], CB_GETCURSEL, 0, 0);
            return selected == CB_ERR ? initial[index] : Text(options[selected]);
        }
        return getText(fields[index]);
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
            const auto environment = readField(7);
            Settings variables;
            if (environment != initial[7]) {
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
            for (size_t index = 1; index < 7; ++index) {
                auto value = readField(index);
                if (value != initial[index]) editValue(L"profile:" + selectedProfile, specs[index].key, std::move(value));
            }
            if (environment != initial[7]) {
                const auto environmentSection = L"environment:" + selectedProfile;
                for (const auto& [key, value] : draftSection(environmentSection))
                    if (std::ranges::none_of(variables, [&](const auto& pair) { return same(pair.first, key); }))
                        editValue(environmentSection, key, std::nullopt);
                for (const auto& [key, value] : variables) editValue(environmentSection, key, value);
            }
        } else {
            for (size_t index = 0; index < fields.size(); ++index) {
                auto value = readField(index);
                if (value == initial[index]) continue;
                if (page == Page::Shortcuts && index == 1)
                    editValue(L"shortcuts", Text(shortcutName(action)), value.empty() ? std::nullopt : std::optional(value));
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
                if (detected->clipboardWrite) editValue(section, L"clipboard-write", L"on");
                if (detected->shiftEnterAsCtrlJ) editValue(section, L"shift-enter", L"ctrl-j");
                if (detected->keyboardMode)
                    editValue(section, L"input-mode", *detected->keyboardMode == KeyboardMode::Vt ? L"vt" : L"native");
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
            if (!index || index == 7 || index == 1) return;
            editValue(L"profile:" + selectedProfile, specs[index].key, std::nullopt);
        } else if (page == Page::Shortcuts && index == 1) {
            editValue(L"shortcuts", Text(shortcutName(action)), std::nullopt);
        } else {
            editValue(Text(TerminalSection), specs[index].key, std::nullopt);
        }
        rebuild();
    }

    bool validate() {
        auto candidate = source;
        for (const auto& edit : edits) candidate.set(edit);
        Text error;
        const auto config = parseConfig(candidate, error);
        if (!config) { setStatus(error); return false; }
        error = shortcutConfigError(config->shortcuts);
        if (!error.empty()) { setStatus(error); return false; }
        for (const auto& name : profileNames()) {
            if (draftValue(L"profile:" + name, L"executable").value_or(L"").empty()) {
                setStatus(L"Enter an executable for profile “" + name + L"”.");
                return false;
            }
        }
        if (findEdit(Text(TerminalSection), L"font")) {
            Graphics preview;
            if (!preview.initialize(window, *config, false)) {
                setStatus(L"Choose an installed monospaced terminal font.");
                return false;
            }
        }
        const auto bindings = readBindings(config->shortcuts);
        for (const auto& edit : edits) {
            if (!same(edit.section, L"shortcuts") || !edit.after) continue;
            const auto changed = readBindings({{edit.key, *edit.after}});
            if (changed.empty()) {
                setStatus(L"Invalid shortcut for " + edit.key + L".");
                return false;
            }
            const auto binding = changed.front();
            if (binding.key && std::ranges::any_of(bindings, [&](const auto& other) {
                    return other.action != binding.action && other.key == binding.key && other.mods == binding.mods;
                })) {
                setStatus(L"The shortcut for " + edit.key + L" is already assigned.");
                return false;
            }
            if (binding.key) {
                const auto inherited = shortcutFor(config->shortcutStyle, binding.key, binding.mods);
                if (inherited && *inherited != binding.action &&
                    std::ranges::none_of(bindings, [&](const auto& other) { return other.action == *inherited; })) {
                    setStatus(L"This chord overrides the preset binding for " +
                              Text(shortcutName(static_cast<size_t>(*inherited))) + L".");
                    return false;
                }
            }
        }
        return true;
    }

    bool save() {
        if (!capture() || !validate()) return false;
        if (edits.empty()) return true;
        auto changes = edits;
        const auto display = [](const std::optional<Text>& value) -> Text {
            if (!value) return L"(removed)";
            if (value->empty()) return L"(empty)";
            return value->size() <= 180 ? *value : value->substr(0, 180) + L"…";
        };
        Text error;
        for (;;) {
            ConfigConflict conflict{changes.size()};
            if (saveConfigEdits(changes, error, ConfigSave::CheckConflicts, &conflict)) break;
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
        edits.clear();
        if (auto latest = readConfigDocument(configPath(), error)) source = std::move(*latest);
        missingFile = !source.exists;
        rebuild();
        setStatus(L"Settings saved.");
        requestConfigReload();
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
            if (event == EN_SETFOCUS || event == CBN_SETFOCUS) lastField = id - FirstField;
            if (page == Page::Appearance && (event == EN_CHANGE || event == CBN_SELCHANGE))
                InvalidateRect(GetDlgItem(window, Preview), nullptr, TRUE);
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
            wchar_t path[32768]{};
            OPENFILENAMEW picker{sizeof(picker)};
            picker.hwndOwner = window;
            picker.lpstrFile = path;
            picker.nMaxFile = static_cast<DWORD>(std::size(path));
            picker.lpstrTitle = L"Locate Git for Windows bin\\bash.exe";
            picker.lpstrFilter = L"Git Bash (bash.exe)\0bash.exe\0\0";
            picker.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (GetOpenFileNameW(&picker) && IsWindow(window) && page == Page::Startup)
                SetWindowTextW(fields[3], path);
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

    void drawPreview(const DRAWITEMSTRUCT& item) {
        if (fields.size() != std::size(appearance)) return;
        ConfigDocument document;
        for (size_t index = 0; index < fields.size(); ++index)
            document.set({Text(TerminalSection), specs[index].key, {}, readField(index)});
        Text error;
        const auto config = parseConfig(document, error, false).value_or(theme);
        const auto background = highContrast ? GetSysColor(COLOR_WINDOW) : winColor(config.background);
        const auto foreground = highContrast ? GetSysColor(COLOR_WINDOWTEXT) : winColor(config.foreground);
        const auto fill = CreateSolidBrush(background);
        FillRect(item.hDC, &item.rcItem, fill);
        DeleteObject(fill);
        auto area = item.rcItem;
        const int inset = MulDiv(config.padding, GetDpiForWindow(window), 96);
        InflateRect(&area, -inset, -inset);
        const auto font = CreateFontW(-MulDiv(static_cast<int>(config.points), GetDpiForWindow(window), 72),
            0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, config.font.c_str());
        const auto old = font ? SelectObject(item.hDC, font) : nullptr;
        SetTextColor(item.hDC, foreground);
        SetBkMode(item.hDC, TRANSPARENT);
        DrawTextW(item.hDC, L"PS> Get-Location\r\nC:\\Projects\\Still\r\nPS> _", -1, &area, DT_NOPREFIX);
        if (old) SelectObject(item.hDC, old);
        if (font) DeleteObject(font);
    }

    void setStatus(const Text& message) {
        if (status) SetWindowTextW(status, message.c_str());
    }

    Config theme;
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
    HWND navigation = nullptr, status = nullptr;
    HBRUSH brush = nullptr, fieldBrush = nullptr;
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
    settings = std::make_shared<SettingsWindow>(config);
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
