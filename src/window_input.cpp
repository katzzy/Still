#include "window.h"
#include "diagnostics.h"

#include <imm.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <filesystem>
#include <map>
#include <tuple>
#include <utility>

namespace still {
namespace {
struct ImeContext {
    HWND window;
    HIMC value;
    ~ImeContext() { if (value) ImmReleaseContext(window, value); }
};
}

void Window::openTerminalLink(const std::wstring& target, Terminal& terminal) {
    const auto owner = window_;
    auto link = localFileLink(target);
    if (!link) {
        ShellExecuteW(owner, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    const std::filesystem::path path(link->path);
    if (path.is_relative()) {
        const std::filesystem::path directory(terminal.directory());
        if (!directory.is_absolute()) return;
        link->path = (directory / path).lexically_normal().wstring();
    }
    if (link->location.empty()) {
        const auto extension = std::filesystem::path(link->path).extension().wstring();
        constexpr const wchar_t* imageExtensions[]{L".png", L".jpg", L".jpeg", L".gif", L".bmp", L".webp", L".tif", L".tiff", L".ico"};
        if (std::ranges::any_of(imageExtensions, [&](const auto* value) { return _wcsicmp(extension.c_str(), value) == 0; })) {
            openImage({}, std::move(link->path));
            return;
        }
    }
    const auto attributes = GetFileAttributesW(link->path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        MessageBeep(MB_ICONWARNING);
        return;
    }
    std::wstring uri(8192, L'\0');
    auto size = static_cast<DWORD>(uri.size());
    if (UrlCreateFromPathW(link->path.c_str(), uri.data(), &size, 0) == S_OK) {
        uri.resize(size);
        if (uri.starts_with(L"file:///")) {
            uri.replace(0, 8, L"vscode://file/");
            uri += link->location;
            SHELLEXECUTEINFOW editor{sizeof(editor)};
            editor.fMask = SEE_MASK_FLAG_NO_UI;
            editor.hwnd = owner;
            editor.lpVerb = L"open";
            editor.lpFile = uri.c_str();
            editor.nShow = SW_SHOWNORMAL;
            if (ShellExecuteExW(&editor)) return;
        }
    }
    if (!openInNotepad(owner, link->path)) MessageBeep(MB_ICONWARNING);
}

GhosttyMods modifiers() {
    auto down = [](int key) { return (GetKeyState(key) & 0x8000) != 0; };
    GhosttyMods mods = 0;
    if (down(VK_SHIFT)) mods |= GHOSTTY_MODS_SHIFT;
    if (down(VK_CONTROL)) mods |= GHOSTTY_MODS_CTRL;
    if (down(VK_MENU)) {
        mods |= GHOSTTY_MODS_ALT;
        if (down(VK_RMENU)) mods |= GHOSTTY_MODS_ALT_SIDE;
    }
    if (GetKeyState(VK_CAPITAL) & 1) mods |= GHOSTTY_MODS_CAPS_LOCK;
    if (GetKeyState(VK_NUMLOCK) & 1) mods |= GHOSTTY_MODS_NUM_LOCK;
    // AltGr produces text and Windows reports it as simultaneous Ctrl+Alt.
    if (down(VK_RMENU) && down(VK_CONTROL)) mods &= ~(GHOSTTY_MODS_CTRL | GHOSTTY_MODS_ALT | GHOSTTY_MODS_ALT_SIDE);
    return mods;
}

constexpr const wchar_t* shortcutNames[] = {
    L"next-tab", L"previous-tab", L"next-pane", L"previous-pane", L"new-tab", L"new-window", L"close",
    L"split-right", L"split-down", L"search", L"copy", L"paste", L"open-config", L"shell-menu",
    L"zoom-in", L"zoom-out", L"reset-zoom", L"scroll-up", L"scroll-down", L"copy-diagnostics",
    L"previous-prompt", L"next-prompt", L"scroll-top", L"scroll-bottom",
};
static_assert(std::size(shortcutNames) == static_cast<size_t>(ShortcutAction::ScrollBottom) + 1);

constexpr GhosttyMods ShortcutModifiers = GHOSTTY_MODS_ALT | GHOSTTY_MODS_CTRL |
    GHOSTTY_MODS_SHIFT | GHOSTTY_MODS_SUPER;

constexpr std::pair<const wchar_t*, WPARAM> namedShortcutKeys[] = {
    {L"Tab", VK_TAB}, {L"PageUp", VK_PRIOR}, {L"PageDown", VK_NEXT}, {L"Up", VK_UP},
    {L"Down", VK_DOWN}, {L"Left", VK_LEFT}, {L"Right", VK_RIGHT}, {L"Enter", VK_RETURN},
    {L"Esc", VK_ESCAPE}, {L"Insert", VK_INSERT}, {L"Delete", VK_DELETE}, {L"Home", VK_HOME},
    {L"End", VK_END}, {L"Backspace", VK_BACK}, {L"Space", VK_SPACE}, {L",", VK_OEM_COMMA},
    {L"[", VK_OEM_4}, {L"]", VK_OEM_6}, {L"=", VK_OEM_PLUS}, {L"-", VK_OEM_MINUS},
};

std::wstring_view shortcutName(size_t index) {
    return index < std::size(shortcutNames) ? shortcutNames[index] : L"";
}

std::wstring shortcutChord(WPARAM key, GhosttyMods mods) {
    if (mods & GHOSTTY_MODS_ALT_SIDE) return {};
    std::wstring chord;
    if (mods & GHOSTTY_MODS_CTRL) chord += L"Ctrl+";
    if (mods & GHOSTTY_MODS_ALT) chord += L"Alt+";
    if (mods & GHOSTTY_MODS_SHIFT) chord += L"Shift+";
    if (key >= VK_F1 && key <= VK_F24) return chord + L"F" + std::to_wstring(key - VK_F1 + 1);
    if (chord.empty()) return {};
    if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')) return chord + static_cast<wchar_t>(key);
    for (const auto& [name, code] : namedShortcutKeys)
        if (key == code) return chord + name;
    return {};
}

bool linkModifiers(ShortcutStyle style, GhosttyMods mods) {
    if (mods & GHOSTTY_MODS_ALT_SIDE) return false;
    constexpr auto alt = GHOSTTY_MODS_ALT, ctrl = GHOSTTY_MODS_CTRL, shift = GHOSTTY_MODS_SHIFT;
    const auto required = style == ShortcutStyle::Mac ? alt : style == ShortcutStyle::Tui ? ctrl | shift : ctrl;
    return (mods & ShortcutModifiers) == required;
}

std::optional<ShortcutBinding> readBinding(const std::wstring& name, const std::wstring& configured) {
    const auto action = std::find_if(std::begin(shortcutNames), std::end(shortcutNames),
        [&](const wchar_t* option) { return _wcsicmp(name.c_str(), option) == 0; });
    if (action == std::end(shortcutNames)) return std::nullopt;
    ShortcutBinding binding{static_cast<ShortcutAction>(action - std::begin(shortcutNames))};
    if (_wcsicmp(configured.c_str(), L"none") == 0) return binding;
    auto uppercase = configured;
    std::transform(uppercase.begin(), uppercase.end(), uppercase.begin(), [](wchar_t c) { return std::towupper(c); });
    std::wstring_view chord = uppercase;
    for (auto plus = chord.find(L'+'); plus != chord.npos; plus = chord.find(L'+')) {
        const auto modifier = chord.substr(0, plus);
        if (modifier == L"CTRL") binding.mods |= GHOSTTY_MODS_CTRL;
        else if (modifier == L"SHIFT") binding.mods |= GHOSTTY_MODS_SHIFT;
        else if (modifier == L"ALT") binding.mods |= GHOSTTY_MODS_ALT;
        else return std::nullopt;
        chord.remove_prefix(plus + 1);
    }
    if (chord.size() == 1 && ((chord[0] >= L'A' && chord[0] <= L'Z') ||
                             (chord[0] >= L'0' && chord[0] <= L'9'))) binding.key = chord[0];
    for (const auto& [label, key] : namedShortcutKeys)
        if (_wcsicmp(chord.data(), label) == 0) binding.key = key;
    if (chord.size() >= 2 && chord.size() <= 3 && chord.front() == L'F' &&
        chord.find_first_not_of(L"0123456789", 1) == chord.npos) {
        const auto function = std::wcstol(chord.data() + 1, nullptr, 10);
        if (function >= 1 && function <= 24) binding.key = VK_F1 + function - 1;
    }
    if (!binding.key || (!binding.mods && (binding.key < VK_F1 || binding.key > VK_F24))) return std::nullopt;
    return binding;
}

std::vector<ShortcutBinding> readBindings(const Settings& settings, std::wstring* error) {
    std::vector<ShortcutBinding> bindings;
    std::map<std::pair<WPARAM, GhosttyMods>, ShortcutAction> chords;
    for (const auto& [name, chord] : settings) {
        const auto binding = readBinding(name, chord);
        if (!binding) {
            if (error && std::ranges::any_of(shortcutNames, [&](const auto* known) {
                    return _wcsicmp(name.c_str(), known) == 0;
                })) {
                *error = L"Invalid shortcut for [shortcuts] " + name + L".";
                return {};
            }
            continue;
        }
        // Explicit chords may override built-in presets. Two explicit actions
        // cannot claim the same chord when saving or reloading.
        if (error && binding->key) {
            const auto [it, inserted] = chords.try_emplace({binding->key, binding->mods}, binding->action);
            if (!inserted && it->second != binding->action) {
                *error = L"The shortcut for " + name + L" is already assigned.";
                return {};
            }
        }
        bindings.push_back(*binding);
    }
    return bindings;
}

std::optional<ShortcutAction> shortcutFor(ShortcutStyle style, WPARAM key, GhosttyMods mods) {
    constexpr GhosttyMods alt = GHOSTTY_MODS_ALT, ctrl = GHOSTTY_MODS_CTRL, shift = GHOSTTY_MODS_SHIFT;
    if (style == ShortcutStyle::Mac && (mods & GHOSTTY_MODS_ALT_SIDE)) return std::nullopt;
    mods &= ShortcutModifiers;
    if (mods == (ctrl | alt)) {
        if (key == VK_PRIOR) return ShortcutAction::PreviousPrompt;
        if (key == VK_NEXT) return ShortcutAction::NextPrompt;
    }
    if (style != ShortcutStyle::Tui && mods == shift) {
        if (key == VK_PRIOR) return ShortcutAction::ScrollUp;
        if (key == VK_NEXT) return ShortcutAction::ScrollDown;
        if (key == VK_HOME) return ShortcutAction::ScrollTop;
        if (key == VK_END) return ShortcutAction::ScrollBottom;
    }

    const auto primary = style == ShortcutStyle::Mac ? alt : ctrl;
    if (mods == primary && key == VK_OEM_COMMA) return ShortcutAction::OpenConfig;
    if (mods == (primary | shift) && key == VK_F12) return ShortcutAction::CopyDiagnostics;
    if (mods == primary || mods == (primary | shift)) {
        if (key == VK_OEM_PLUS || key == VK_ADD) return ShortcutAction::ZoomIn;
        if (key == VK_OEM_MINUS || key == VK_SUBTRACT) return ShortcutAction::ZoomOut;
        if (key == '0' && (mods == primary || style == ShortcutStyle::Windows)) return ShortcutAction::ResetZoom;
    }

    if (style == ShortcutStyle::Mac && (mods == alt || mods == (alt | shift))) {
        const bool shifted = (mods & shift) != 0;
        if (key == VK_OEM_4) return shifted ? ShortcutAction::PreviousTab : ShortcutAction::PreviousPane;
        if (key == VK_OEM_6) return shifted ? ShortcutAction::NextTab : ShortcutAction::NextPane;
        if (key == 'D') return shifted ? ShortcutAction::SplitDown : ShortcutAction::SplitRight;
    }
    if (style == ShortcutStyle::Tui && mods == (ctrl | shift)) {
        if (key == VK_PRIOR) return ShortcutAction::PreviousTab;
        if (key == VK_NEXT) return ShortcutAction::NextTab;
        if (key == VK_OEM_4) return ShortcutAction::PreviousPane;
        if (key == VK_OEM_6) return ShortcutAction::NextPane;
    }
    if (style == ShortcutStyle::Windows && (mods == ctrl || mods == (ctrl | shift))) {
        if (key == VK_TAB) return (mods & shift) ? ShortcutAction::PreviousTab : ShortcutAction::NextTab;
        if (key == VK_OEM_4) return ShortcutAction::PreviousPane;
        if (key == VK_OEM_6) return ShortcutAction::NextPane;
    }
    if (style != ShortcutStyle::Mac && mods == (ctrl | shift)) {
        if (key == 'D') return ShortcutAction::SplitRight;
        if (key == 'E') return ShortcutAction::SplitDown;
    }

    const GhosttyMods command = style == ShortcutStyle::Mac ? alt : (ctrl | shift);
    if (mods != command) return std::nullopt;
    switch (key) {
    case 'T': return ShortcutAction::NewTab;
    case VK_DOWN: return ShortcutAction::ShellMenu;
    case 'N': return ShortcutAction::NewWindow;
    case 'W': return ShortcutAction::Close;
    case 'F': return ShortcutAction::Search;
    case 'C': return ShortcutAction::Copy;
    case 'V': return ShortcutAction::Paste;
    default: return std::nullopt;
    }
}

std::optional<ShortcutAction> shortcutFor(ShortcutStyle style, const std::vector<ShortcutBinding>& bindings,
                                          WPARAM key, GhosttyMods mods) {
    if ((mods & GHOSTTY_MODS_ALT_SIDE) && (mods & GHOSTTY_MODS_CTRL)) return std::nullopt;
    for (const auto& binding : bindings)
        if (binding.key == key && binding.mods == (mods & ShortcutModifiers)) return binding.action;
    const auto preset = shortcutFor(style, key, mods);
    if (std::any_of(bindings.begin(), bindings.end(), [&](const ShortcutBinding& item) {
        return item.action == preset;
    })) return std::nullopt;
    return preset;
}

GhosttyKey physicalKey(WPARAM key, LPARAM extra) {
    if (!(extra & (1 << 24)) && (extra & (0xff << 16))) {
        switch (key) {
        case VK_UP: return GHOSTTY_KEY_NUMPAD_UP;
        case VK_DOWN: return GHOSTTY_KEY_NUMPAD_DOWN;
        case VK_LEFT: return GHOSTTY_KEY_NUMPAD_LEFT;
        case VK_RIGHT: return GHOSTTY_KEY_NUMPAD_RIGHT;
        case VK_HOME: return GHOSTTY_KEY_NUMPAD_HOME;
        case VK_END: return GHOSTTY_KEY_NUMPAD_END;
        case VK_PRIOR: return GHOSTTY_KEY_NUMPAD_PAGE_UP;
        case VK_NEXT: return GHOSTTY_KEY_NUMPAD_PAGE_DOWN;
        case VK_DELETE: return GHOSTTY_KEY_NUMPAD_DELETE;
        case VK_INSERT: return GHOSTTY_KEY_NUMPAD_INSERT;
        case VK_CLEAR: return GHOSTTY_KEY_NUMPAD_BEGIN;
        }
    }
    if (key >= 'A' && key <= 'Z') return static_cast<GhosttyKey>(GHOSTTY_KEY_A + key - 'A');
    if (key >= '0' && key <= '9') return static_cast<GhosttyKey>(GHOSTTY_KEY_DIGIT_0 + key - '0');
    if (key >= VK_F1 && key <= VK_F24) return static_cast<GhosttyKey>(GHOSTTY_KEY_F1 + key - VK_F1);
    if (key >= VK_NUMPAD0 && key <= VK_NUMPAD9)
        return static_cast<GhosttyKey>(GHOSTTY_KEY_NUMPAD_0 + key - VK_NUMPAD0);
    switch (key) {
    case VK_RETURN: return (extra & (1 << 24)) ? GHOSTTY_KEY_NUMPAD_ENTER : GHOSTTY_KEY_ENTER;
    case VK_BACK: return GHOSTTY_KEY_BACKSPACE;
    case VK_UP: return GHOSTTY_KEY_ARROW_UP;
    case VK_DOWN: return GHOSTTY_KEY_ARROW_DOWN;
    case VK_LEFT: return GHOSTTY_KEY_ARROW_LEFT;
    case VK_RIGHT: return GHOSTTY_KEY_ARROW_RIGHT;
    case VK_TAB: return GHOSTTY_KEY_TAB;
    case VK_ESCAPE: return GHOSTTY_KEY_ESCAPE;
    case VK_HOME: return GHOSTTY_KEY_HOME;
    case VK_END: return GHOSTTY_KEY_END;
    case VK_PRIOR: return GHOSTTY_KEY_PAGE_UP;
    case VK_NEXT: return GHOSTTY_KEY_PAGE_DOWN;
    case VK_DELETE: return GHOSTTY_KEY_DELETE;
    case VK_INSERT: return GHOSTTY_KEY_INSERT;
    case VK_SPACE: return GHOSTTY_KEY_SPACE;
    case VK_OEM_1: return GHOSTTY_KEY_SEMICOLON;
    case VK_OEM_2: return GHOSTTY_KEY_SLASH;
    case VK_OEM_3: return GHOSTTY_KEY_BACKQUOTE;
    case VK_OEM_4: return GHOSTTY_KEY_BRACKET_LEFT;
    case VK_OEM_5: return GHOSTTY_KEY_BACKSLASH;
    case VK_OEM_6: return GHOSTTY_KEY_BRACKET_RIGHT;
    case VK_OEM_7: return GHOSTTY_KEY_QUOTE;
    case VK_OEM_PLUS: return GHOSTTY_KEY_EQUAL;
    case VK_OEM_MINUS: return GHOSTTY_KEY_MINUS;
    case VK_OEM_PERIOD: return GHOSTTY_KEY_PERIOD;
    case VK_OEM_COMMA: return GHOSTTY_KEY_COMMA;
    case VK_OEM_102: return GHOSTTY_KEY_INTL_BACKSLASH;
    case VK_ADD: return GHOSTTY_KEY_NUMPAD_ADD;
    case VK_SUBTRACT: return GHOSTTY_KEY_NUMPAD_SUBTRACT;
    case VK_MULTIPLY: return GHOSTTY_KEY_NUMPAD_MULTIPLY;
    case VK_DIVIDE: return GHOSTTY_KEY_NUMPAD_DIVIDE;
    case VK_DECIMAL: return GHOSTTY_KEY_NUMPAD_DECIMAL;
    case VK_SEPARATOR: return GHOSTTY_KEY_NUMPAD_SEPARATOR;
    default: return GHOSTTY_KEY_UNIDENTIFIED;
    }
}

bool textKey(WPARAM key) {
    return (key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9') ||
           (key >= VK_NUMPAD0 && key <= VK_DIVIDE) ||
           (key >= VK_OEM_1 && key <= VK_OEM_3) || (key >= VK_OEM_4 && key <= VK_OEM_7) ||
           key == VK_OEM_PLUS || key == VK_OEM_MINUS || key == VK_OEM_PERIOD ||
           key == VK_OEM_COMMA || key == VK_OEM_102 || key == VK_SPACE || key == VK_PACKET || key == VK_PROCESSKEY;
}

unsigned keyScan(LPARAM flags) {
    return static_cast<unsigned>((flags >> 16) & 0x1ff);
}

size_t keySlot(WPARAM vk, LPARAM flags) {
    const auto scan = keyScan(flags);
    return scan ? scan : 512 + (vk & 0xff);
}

uint32_t baseCodepoint(WPARAM vk) {
    const auto character = MapVirtualKeyExW(static_cast<UINT>(vk), MAPVK_VK_TO_CHAR, GetKeyboardLayout(0));
    if (character < 0x20 || character == 0x7f || character > 0xffff) return 0;
    return character >= 'A' && character <= 'Z' ? character + ('a' - 'A') : character;
}

POINT Window::contentPoint(const Pane& pane, POINT point) const {
    return {point.x - pane.area.left - padding(), point.y - pane.area.top - padding()};
}

std::wstring Window::linkAt(Pane& pane, POINT point) const {
    if (!PtInRect(&pane.area, point)) return {};
    const auto [x, y] = contentPoint(pane, point);
    if (x < 0 || y < 0) return {};
    return pane.terminal->linkAt(x / graphics_.cellWidth(), y / graphics_.cellHeight());
}

ViewerImage Window::imageAt(const Pane& pane, POINT point) const {
    return graphics_.imageAt(pane.terminal->publishedFrame(), paneContent(pane), padding(), point);
}

void Window::openImage(ViewerImage image, std::wstring path) {
    if (!image && path.empty()) return;
    cancelDrag();
    cancelPaste();
    releaseKeys();
    showImageViewer(window_, config_, palette_.highContrast, std::move(image), std::move(path));
}

std::optional<POINT> Window::linkHoverCell(const Pane& pane) const {
    const auto content = paneContent(pane);
    if (!activated_ || GetFocus() != window_ || input_.selectionDrag_ || input_.pointerButtons_.any() ||
        input_.dividerDrag_ || input_.scrollbarPane_ || input_.tabDrag_ != SIZE_MAX ||
        !PtInRect(&content, input_.hover_) || !linkModifiers(config_.shortcutStyle, modifiers())) return {};
    const auto [x, y] = contentPoint(pane, input_.hover_);
    if (x < 0 || y < 0) return {};
    return POINT{x / graphics_.cellWidth(), y / graphics_.cellHeight()};
}

bool Window::pastDragThreshold(POINT point) const {
    return std::abs(point.x - input_.dragStart_.x) >= std::max(2, GetSystemMetricsForDpi(SM_CXDRAG, dpi_)) ||
           std::abs(point.y - input_.dragStart_.y) >= std::max(2, GetSystemMetricsForDpi(SM_CYDRAG, dpi_));
}

bool Window::startScrollbar(Pane& pane, POINT point, GhosttyMouseButton button) {
    const auto bar = scrollbarLayout(pane);
    if (!PtInRect(&bar.track, point)) return false;
    if (button != GHOSTTY_MOUSE_BUTTON_LEFT) return true;
    input_.scrollbarPane_ = &pane;
    if (PtInRect(&bar.thumb, point)) {
        input_.scrollbarGrab_ = double(point.y - bar.thumb.top) / (bar.thumb.bottom - bar.thumb.top);
    } else {
        input_.scrollbarPage_ = point.y < bar.thumb.top ? -1 : 1;
        pane.terminal->scrollPage(input_.scrollbarPage_);
        SetTimer(window_, ScrollPageTimer, GetDoubleClickTime(), nullptr);
    }
    SetCapture(window_);
    if (GetCapture() != window_) cancelDrag();
    redrawPane(pane);
    return true;
}

void Window::repeatScrollbarPage() {
    if (!input_.scrollbarPane_ || !input_.scrollbarPage_) {
        KillTimer(window_, ScrollPageTimer);
        return;
    }
    SetTimer(window_, ScrollPageTimer, 60, nullptr);
    auto& pane = *input_.scrollbarPane_;
    const auto bar = scrollbarLayout(pane);
    if (IsRectEmpty(&bar.track)) {
        cancelDrag();
        return;
    }
    const auto point = input_.hover_;
    if (PtInRect(&bar.track, point) &&
        (input_.scrollbarPage_ < 0 ? point.y < bar.thumb.top : point.y >= bar.thumb.bottom)) {
        pane.terminal->scrollPage(input_.scrollbarPage_);
        redrawPane(pane);
    }
}

void Window::click(POINT point, GhosttyMouseButton button, bool doubleClick) {
    const auto previousDoubleClick = std::exchange(input_.doubleClickSession_, 0);
    if (input_.scrollbarPane_) return;
    if (input_.pointerButtons_.any()) {
        const auto [x, y] = contentPoint(*input_.pointerPane_, point);
        if (!input_.pointerButtons_.test(button) &&
            input_.pointerPane_->terminal->mouse(GHOSTTY_MOUSE_ACTION_PRESS, button, modifiers(),
                                          static_cast<float>(x), static_cast<float>(y), true)) {
            input_.pointerButtons_.set(button);
            input_.pointerButton_ = button;
        }
        input_.hover_ = point;
        return;
    }
    cancelDrag();
    input_.hover_ = point;
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && PtInRect(&chrome_.plus, point)) { newTab(); return; }
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && PtInRect(&chrome_.shellMenu, point)) { openShellMenu(); return; }
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && PtInRect(&chrome_.previous, point)) {
        if (sessions_.active_ > 0) selectTab(sessions_.active_ - 1);
        return;
    }
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && PtInRect(&chrome_.next, point)) {
        if (sessions_.active_ + 1 < sessions_.tabs_.size()) selectTab(sessions_.active_ + 1);
        return;
    }
    for (size_t i = 0; i < chrome_.tabs.size(); ++i) {
        if (!PtInRect(&chrome_.tabs[i].hit, point)) continue;
        if ((button == GHOSTTY_MOUSE_BUTTON_LEFT && PtInRect(&chrome_.tabs[i].close, point)) ||
            button == GHOSTTY_MOUSE_BUTTON_MIDDLE) closeTab(i);
        else if (button == GHOSTTY_MOUSE_BUTTON_LEFT && sessions_.tabs_.size() > 1) {
            selectTab(i);
            input_.tabDrag_ = sessions_.active_;
            input_.dragStart_ = point;
            SetCapture(window_);
        }
        return;
    }
    if (sessions_.tabs_.empty()) return;
    auto* selected = paneAt(*sessions_.tabs_[sessions_.active_].root, point);
    if (!selected) return;
    if (!selected->terminal) {
        SetFocus(window_);
        if (button == GHOSTTY_MOUSE_BUTTON_LEFT) {
            input_.dividerDrag_ = selected;
            SetCapture(window_);
        }
        return;
    }
    focusPane(selected);
    SetFocus(window_);
    if (startScrollbar(*selected, point, button)) return;
    const auto [x, y] = contentPoint(*selected, point);
    const auto recoveryButton = recoveryButtonRect(*selected);
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && PtInRect(&recoveryButton, point)) {
        recover();
        return;
    }
    const auto mods = modifiers();
    const bool linkClick = linkModifiers(config_.shortcutStyle, mods);
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && linkClick) {
        auto link = linkAt(*selected, point);
        if (!link.empty()) {
            if (!doubleClick) {
                input_.pressedLink_ = std::move(link);
                input_.pointerPane_ = selected;
                input_.dragStart_ = point;
                SetCapture(window_);
            }
            return;
        }
    }
    input_.pointerPane_ = selected;
    input_.pointerButton_ = button;
    const bool plainClick = !(mods & (GHOSTTY_MODS_ALT | GHOSTTY_MODS_CTRL | GHOSTTY_MODS_SHIFT | GHOSTTY_MODS_SUPER));
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && !doubleClick &&
        (linkClick || (plainClick && !terminal()->mouseReporting()))) {
        input_.pressedImage_ = imageAt(*selected, point);
        if (input_.pressedImage_) {
            input_.dragStart_ = point;
            if (linkClick) { SetCapture(window_); return; }
        }
    }
    const bool appMouse = terminal()->mouse(GHOSTTY_MOUSE_ACTION_PRESS, button, mods,
                                            static_cast<float>(x), static_cast<float>(y), true);
    if (appMouse) input_.pointerButtons_.set(button);
    const auto now = static_cast<DWORD>(GetMessageTime());
    const bool line = !doubleClick && previousDoubleClick == terminal()->id() &&
        now - input_.doubleClickTime_ <= GetDoubleClickTime() &&
        std::abs(point.x - input_.doubleClickPoint_.x) <= GetSystemMetrics(SM_CXDOUBLECLK) / 2 &&
        std::abs(point.y - input_.doubleClickPoint_.y) <= GetSystemMetrics(SM_CYDOUBLECLK) / 2;
    input_.rectangleSelection_ = (mods & GHOSTTY_MODS_ALT) != 0;
    input_.selectionDrag_ = button == GHOSTTY_MOUSE_BUTTON_LEFT && !appMouse && !doubleClick && !line;
    if (input_.selectionDrag_) input_.dragStart_ = point;
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && !appMouse) {
        if (searching()) resetSearch();
        if (doubleClick) {
            input_.doubleClickSession_ = terminal()->id();
            input_.doubleClickTime_ = now;
            input_.doubleClickPoint_ = point;
        }
        terminal()->select(x, y, true, doubleClick, 0, line);
    }
    if (input_.selectionDrag_ || appMouse) SetCapture(window_);
    redrawPane(*selected);
}

void Window::move(POINT point) {
    TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, window_, 0};
    TrackMouseEvent(&tracking);
    const auto previous = input_.hover_;
    input_.hover_ = point;
    if (auto* pane = input_.scrollbarPane_) {
        const auto bar = scrollbarLayout(*pane);
        if (IsRectEmpty(&bar.track)) {
            cancelDrag();
            return;
        }
        if (!input_.scrollbarPage_) {
            const LONG length = bar.thumb.bottom - bar.thumb.top;
            const LONG travel = bar.track.bottom - bar.track.top - length;
            pane->terminal->scrollTo((point.y - bar.track.top - input_.scrollbarGrab_ * length) / travel);
            redrawPane(*pane);
        }
        return;
    }
    if (!input_.pressedLink_.empty()) {
        if (pastDragThreshold(point)) cancelDrag();
        return;
    }
    if (input_.pressedImage_ && pastDragThreshold(point)) input_.pressedImage_.reset();
    if (input_.tabDrag_ != SIZE_MAX) {
        if (std::abs(point.x - input_.dragStart_.x) > GetSystemMetrics(SM_CXDRAG)) input_.draggingTab_ = true;
        for (size_t i = 0; input_.draggingTab_ && i < chrome_.tabs.size(); ++i) {
            if (i == input_.tabDrag_ || !PtInRect(&chrome_.tabs[i].hit, point)) continue;
            if (i < input_.tabDrag_) std::rotate(sessions_.tabs_.begin() + i, sessions_.tabs_.begin() + input_.tabDrag_, sessions_.tabs_.begin() + input_.tabDrag_ + 1);
            else std::rotate(sessions_.tabs_.begin() + input_.tabDrag_, sessions_.tabs_.begin() + input_.tabDrag_ + 1, sessions_.tabs_.begin() + i + 1);
            sessions_.active_ = input_.tabDrag_ = i;
            layout();
            redraw();
            break;
        }
    }
    if (input_.dividerDrag_) {
        auto& pane = *input_.dividerDrag_;
        int offset = pane.stacked ? point.y - pane.area.top : point.x - pane.area.left;
        int extent = pane.stacked ? pane.area.bottom - pane.area.top : pane.area.right - pane.area.left;
        const auto ratio = std::clamp(static_cast<double>(offset) / std::max(1, extent), 0.1, 0.9);
        if (ratio != pane.ratio) {
            pane.ratio = ratio;
            if (!std::exchange(dividerPending_, true)) redraw(Refresh::ChangedPanes);
        }
        return;
    }
    const bool appMouse = input_.pointerButtons_.any();
    auto* selected = input_.selectionDrag_ || appMouse ? input_.pointerPane_ : focus();
    if (selected && (input_.selectionDrag_ || appMouse ||
                     (PtInRect(&selected->area, point) && point.x < paneContent(*selected).right))) {
        const auto [x, y] = contentPoint(*selected, point);
        if (input_.selectionDrag_) {
            if (!input_.selectionStarted_ && !pastDragThreshold(point)) return;
            input_.selectionStarted_ = true;
            const int scrollDirection = point.y < selected->area.top ? -1 : point.y >= selected->area.bottom ? 1 : 0;
            selected->terminal->select(x, y, false, false, scrollDirection, false, input_.rectangleSelection_);
            redrawPane(*selected);
        } else {
            selected->terminal->mouse(GHOSTTY_MOUSE_ACTION_MOTION,
                appMouse ? input_.pointerButton_ : GHOSTTY_MOUSE_BUTTON_UNKNOWN, modifiers(),
                static_cast<float>(x), static_cast<float>(y), appMouse);
        }
    }
    updateHover(previous, point);
}

void Window::flushDividerDrag() {
    if (!std::exchange(dividerPending_, false) || !input_.dividerDrag_) return;
    auto& pane = *input_.dividerDrag_;
    layoutPane(pane, pane.area);
#ifdef STILL_WINDOW_TESTS
    ++uiCounters_.dividerLayouts;
#endif
}

void Window::updateHover(POINT previous, POINT point) {
    if (previous.x == point.x && previous.y == point.y) return;
    const auto headerHit = [&](POINT position) -> const RECT* {
        if (position.y < 0 || position.y >= header()) return nullptr;
        if (PtInRect(&chrome_.plus, position)) return &chrome_.plus;
        if (PtInRect(&chrome_.shellMenu, position)) return &chrome_.shellMenu;
        for (const auto& tab : chrome_.tabs) {
            if (PtInRect(&tab.close, position)) return &tab.close;
            if (PtInRect(&tab.hit, position)) return &tab.hit;
        }
        return nullptr;
    };
    if (headerHit(previous) != headerHit(point)) {
        redraw(Refresh::Visual);
        return;
    }
    if (sessions_.tabs_.empty() || (point.y < header() && previous.y < header())) return;
    auto& root = *sessions_.tabs_[sessions_.active_].root;
    const bool links = linkModifiers(config_.shortcutStyle, modifiers());
    enum class Target { None, Divider, Scrollbar, Recovery, Link };
    const auto hit = [&](POINT position) -> std::tuple<Pane*, Target, int, int> {
        auto* pane = paneAt(root, position);
        if (!pane) return {};
        if (!pane->terminal) return {pane, Target::Divider, 0, 0};
        const auto bar = scrollbarLayout(*pane);
        if (PtInRect(&bar.track, position)) return {pane, Target::Scrollbar, 0, 0};
        const auto button = recoveryButtonRect(*pane);
        if (PtInRect(&button, position)) return {pane, Target::Recovery, 0, 0};
        if (links && position.x < paneContent(*pane).right) {
            const auto [x, y] = contentPoint(*pane, position);
            if (x >= 0 && y >= 0) return {pane, Target::Link, x / graphics_.cellWidth(), y / graphics_.cellHeight()};
        }
        return {};
    };
    if (hit(previous) != hit(point)) redraw(Refresh::Visual);
}

void Window::release(POINT point, GhosttyMouseButton button) {
    input_.hover_ = point;
    if (input_.scrollbarPane_) {
        if (button == GHOSTTY_MOUSE_BUTTON_LEFT) cancelDrag();
        return;
    }
    if (!input_.pressedLink_.empty()) {
        if (button != GHOSTTY_MOUSE_BUTTON_LEFT) return;
        auto* pane = input_.pointerPane_;
        const bool open = !pastDragThreshold(point) && linkAt(*pane, point) == input_.pressedLink_;
        auto link = std::exchange(input_.pressedLink_, {});
        cancelDrag();
        if (open) openTerminalLink(link, *pane->terminal);
        return;
    }
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && input_.pressedImage_ && !pastDragThreshold(point) &&
        imageAt(*input_.pointerPane_, point) == input_.pressedImage_) {
        openImage(input_.pressedImage_);
        return;
    }
    if (input_.pointerButtons_.any()) {
        if (!input_.pointerButtons_.test(button)) return;
        releaseAppButton(point, button);
        if (input_.pointerButtons_.any()) {
            for (auto held : {GHOSTTY_MOUSE_BUTTON_LEFT, GHOSTTY_MOUSE_BUTTON_RIGHT, GHOSTTY_MOUSE_BUTTON_MIDDLE})
                if (input_.pointerButtons_.test(held)) { input_.pointerButton_ = held; break; }
            return;
        }
    }
    cancelDrag();
    if (linkModifiers(config_.shortcutStyle, modifiers())) redraw(Refresh::Visual);
}

void Window::releaseAppButton(POINT point, GhosttyMouseButton button) {
    input_.pointerButtons_.reset(button);
    const auto [x, y] = contentPoint(*input_.pointerPane_, point);
    input_.pointerPane_->terminal->mouse(GHOSTTY_MOUSE_ACTION_RELEASE, button, modifiers() & ~GHOSTTY_MODS_SHIFT,
                                  static_cast<float>(x), static_cast<float>(y), input_.pointerButtons_.any());
}

void Window::cancelDrag() {
    flushDividerDrag();
    if (std::exchange(input_.scrollbarPane_, nullptr)) {
        input_.scrollbarPage_ = 0;
        KillTimer(window_, ScrollPageTimer);
        redraw();
    }
    for (auto button : {GHOSTTY_MOUSE_BUTTON_LEFT, GHOSTTY_MOUSE_BUTTON_RIGHT, GHOSTTY_MOUSE_BUTTON_MIDDLE})
        if (input_.pointerButtons_.test(button)) releaseAppButton(input_.hover_, button);
    if (input_.selectionDrag_) input_.pointerPane_->terminal->endSelectionGesture();
    input_.dividerDrag_ = input_.pointerPane_ = nullptr;
    input_.pressedLink_.clear();
    input_.pressedImage_.reset();
    input_.pointerButton_ = GHOSTTY_MOUSE_BUTTON_UNKNOWN;
    input_.selectionDrag_ = input_.selectionStarted_ = input_.draggingTab_ = false;
    input_.tabDrag_ = SIZE_MAX;
    if (std::exchange(input_.captionPressed_, -1) >= 0) redraw(Refresh::Visual);
    if (GetCapture() == window_) ReleaseCapture();
}

void Window::wheel(POINT point, int delta, bool horizontal) {
    if (sessions_.tabs_.empty()) return;
    if (!input_.pressedLink_.empty() || input_.pressedImage_) cancelDrag();
    ScreenToClient(window_, &point);
    auto mod = modifiers();
    auto* selected = input_.pointerButtons_.any() ? input_.pointerPane_ : paneAt(*sessions_.tabs_[sessions_.active_].root, point);
    const auto target = selected && selected->terminal ? selected->terminal->id() : 0;
    const auto bar = target ? scrollbarLayout(*selected) : ScrollbarLayout{};
    const bool overScrollbar = !input_.pointerButtons_.any() && PtInRect(&bar.track, point);
    if (!horizontal && (mod & GHOSTTY_MODS_CTRL) &&
        (config_.shortcutStyle != ShortcutStyle::Tui || !target ||
         (mod & GHOSTTY_MODS_SHIFT) || !selected->terminal->mouseReporting())) {
        input_.wheelDelta_ = 0;
        input_.zoomWheelDelta_ += delta;
        const int steps = input_.zoomWheelDelta_ / WHEEL_DELTA;
        input_.zoomWheelDelta_ %= WHEEL_DELTA;
        if (steps) zoomFont(steps);
        return;
    }
    input_.zoomWheelDelta_ = 0;
    if (input_.wheelTarget_ != target || input_.wheelHorizontal_ != horizontal || input_.wheelMods_ != mod) input_.wheelDelta_ = 0;
    input_.wheelTarget_ = target;
    input_.wheelHorizontal_ = horizontal;
    input_.wheelMods_ = mod;
    if (!target) return;
    input_.wheelDelta_ += delta;
    int steps = input_.wheelDelta_ / WHEEL_DELTA;
    input_.wheelDelta_ %= WHEEL_DELTA;
    if (!steps) return;
    const auto [x, y] = contentPoint(*selected, point);
    while (steps) {
        bool up = steps > 0;
        if (overScrollbar) {
            if (!horizontal) selected->terminal->scroll(up ? -3 : 3);
        } else {
            selected->terminal->wheel(up, mod, static_cast<float>(x), static_cast<float>(y),
                                      input_.pointerButtons_.any(), horizontal);
        }
        steps += up ? -1 : 1;
    }
    redrawPane(*selected);
}

void Window::updateIme() {
    auto* selected = focus();
    if (!selected || !selected->terminal->valid()) return;
    const auto& frame = selected->terminal->frame(linkHoverCell(*selected));
    const auto& cursor = frame.cursor;
    if (!cursor.viewport_has_value || cursor.viewport_y >= frame.rows.size() ||
        cursor.viewport_x >= frame.rows[cursor.viewport_y].size()) return;
    const POINT point{selected->area.left + padding() + cursor.viewport_x * graphics_.cellWidth(),
                      selected->area.top + padding() + cursor.viewport_y * graphics_.cellHeight()};
    if (!PtInRect(&selected->area, point)) return;
    const ImeContext ime{window_, ImmGetContext(window_)};
    const auto context = ime.value;
    if (!context) return;
    COMPOSITIONFORM form{CFS_POINT, point, {}};
    ImmSetCompositionWindow(context, &form);
    CANDIDATEFORM candidate{0, CFS_EXCLUDE, {point.x, point.y + graphics_.cellHeight()},
                            sizeRect(point.x, point.y, graphics_.cellWidth(), graphics_.cellHeight())};
    ImmSetCandidateWindow(context, &candidate);
    LOGFONTW font{};
    font.lfHeight = -MulDiv(static_cast<int>(points_), graphics_.fontDpi(), 72);
    font.lfWeight = FW_NORMAL;
    font.lfCharSet = DEFAULT_CHARSET;
    font.lfOutPrecision = OUT_TT_PRECIS;
    // GDI cannot see the terminal font bundled in the private DirectWrite collection.
    wcscpy_s(font.lfFaceName, L"Segoe UI");
    ImmSetCompositionFontW(context, &font);
}

void Window::resetCursorBlink() {
    blink_ = true;
    const auto interval = GetCaretBlinkTime();
    if (interval && interval != INFINITE) SetTimer(window_, BlinkTimer, interval, nullptr);
    else KillTimer(window_, BlinkTimer);
}

void Window::updateAfterKeyboardInput(const Terminal& terminal, PasteResult result) {
    const bool restoreCursor = !blink_;
    resetCursorBlink();
    const auto& scrollbar = terminal.publishedFrame().scrollbar;
    const bool scrolledBack = scrollbar.total > scrollbar.len && scrollbar.offset < scrollbar.total - scrollbar.len;
    if (result == PasteResult::QueueFull ||
        (result == PasteResult::Queued && config_.scrollOnInput && scrolledBack)) {
        if (auto* pane = focus(); pane && pane->terminal.get() == &terminal) redrawPane(*pane);
        else redraw();
    } else if (restoreCursor) {
        redraw(Refresh::Visual);
    }
}

void Window::insertText(std::wstring_view text, unsigned repeat) {
    auto* current = terminal();
    if (!current || text.empty()) return;
    const auto unit = narrow(text);
    PasteResult result;
    if (repeat == 1) {
        result = current->commitText(unit);
    } else {
        std::string bytes;
        bytes.reserve(unit.size() * repeat);
        for (unsigned index = 0; index < repeat; ++index) bytes += unit;
        result = current->commitText(bytes);
    }
    updateAfterKeyboardInput(*current, result);
}

void Window::sendKey(size_t slot, GhosttyKey key, GhosttyMods mods, GhosttyKeyAction action,
                     uint32_t codepoint, std::string_view text, unsigned repeat, GhosttyKeyEventWin32 win32) {
    auto* current = terminal();
    if (!current) return;
    if (action == GHOSTTY_KEY_ACTION_REPEAT && input_.pressedKeys_[slot].key == GHOSTTY_KEY_UNIDENTIFIED) return;
    const auto result = current->key(key, mods, action, text, codepoint, repeat, win32, true);
    if (result == PasteResult::Queued && action == GHOSTTY_KEY_ACTION_PRESS) {
        if (IS_HIGH_SURROGATE(win32.unicode_char)) {
            win32.has_unicode_char = true;
            win32.unicode_char = 0;
        }
        input_.pressedKeys_[slot] = {key, mods, codepoint, win32};
    }
    if (action != GHOSTTY_KEY_ACTION_RELEASE) updateAfterKeyboardInput(*current, result);
    else if (result == PasteResult::QueueFull) redraw();
}

void Window::releaseKeys() {
    input_.pendingTextKey_.reset();
    input_.highSurrogate_ = 0;
    input_.imeSession_ = 0;
    if (std::exchange(input_.imeComposing_, false)) {
        const ImeContext ime{window_, ImmGetContext(window_)};
        if (ime.value) ImmNotifyIME(ime.value, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
    }
    auto* current = terminal();
    for (auto& entry : input_.pressedKeys_) {
        const auto pressed = std::exchange(entry, {});
        if (current && pressed.key != GHOSTTY_KEY_UNIDENTIFIED)
            current->key(pressed.key, pressed.mods, GHOSTTY_KEY_ACTION_RELEASE, {}, pressed.codepoint, 1, pressed.win32);
    }
}

bool Window::shortcut(WPARAM key, GhosttyMods mods, HWND source, bool repeat) {
    const auto action = shortcutFor(config_.shortcutStyle, bindings_, key, mods);
    if (!action) return false;
    if (repeat && *action != ShortcutAction::ZoomIn && *action != ShortcutAction::ZoomOut &&
        *action != ShortcutAction::ScrollUp && *action != ShortcutAction::ScrollDown) return true;
    switch (*action) {
    case ShortcutAction::NewTab: newTab(); break;
    case ShortcutAction::ShellMenu: openShellMenu(); break;
    case ShortcutAction::NewWindow:
        openWindow({.directory = terminal() ? terminal()->directory() : L""}, config_);
        break;
    case ShortcutAction::Close: closePane(); break;
    case ShortcutAction::SplitRight: split(false); break;
    case ShortcutAction::SplitDown: split(true); break;
    case ShortcutAction::Search: toggleSearch(true); break;
    case ShortcutAction::OpenConfig: openConfig(); break;
    case ShortcutAction::CopyDiagnostics: {
        const auto report = diagnosticSummary();
        if (!writeClipboard(window_, report))
            showNotice(window_, L"Still Terminal diagnostics", report.c_str());
        break;
    }
    case ShortcutAction::Copy:
        if (source && source == searchInput_) SendMessageW(source, WM_COPY, 0, 0);
        else copy();
        break;
    case ShortcutAction::Paste:
        if (source && source == searchInput_) SendMessageW(source, WM_PASTE, 0, 0);
        else paste();
        break;
    case ShortcutAction::PreviousTab:
    case ShortcutAction::NextTab:
        if (!sessions_.tabs_.empty()) {
            const auto step = *action == ShortcutAction::PreviousTab ? sessions_.tabs_.size() - 1 : 1;
            selectTab((sessions_.active_ + step) % sessions_.tabs_.size());
        }
        break;
    case ShortcutAction::PreviousPane: cyclePane(-1); break;
    case ShortcutAction::NextPane: cyclePane(1); break;
    case ShortcutAction::ZoomIn: zoomFont(1); break;
    case ShortcutAction::ZoomOut: zoomFont(-1); break;
    case ShortcutAction::ResetZoom: zoomFont(0); break;
    case ShortcutAction::ScrollUp:
    case ShortcutAction::ScrollDown:
        if (auto* pane = focus()) {
            pane->terminal->scrollPage(*action == ShortcutAction::ScrollUp ? -1 : 1);
            redrawPane(*pane);
        }
        break;
    case ShortcutAction::ScrollTop:
    case ShortcutAction::ScrollBottom:
        if (auto* pane = focus()) {
            pane->terminal->scrollTo(*action == ShortcutAction::ScrollBottom ? 1. : 0.);
            redrawPane(*pane);
        }
        break;
    case ShortcutAction::PreviousPrompt:
    case ShortcutAction::NextPrompt:
        if (auto* pane = focus()) {
            pane->terminal->scroll(*action == ShortcutAction::PreviousPrompt ? -1 : 1, true);
            redrawPane(*pane);
        }
        break;
    }
    return true;
}

bool Window::pretranslate(const MSG& message) try {
    const auto key = message.wParam;
    if (message.hwnd == window_ && (key == VK_CONTROL || key == VK_SHIFT || key == VK_MENU) &&
        (message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN ||
         message.message == WM_KEYUP || message.message == WM_SYSKEYUP)) redraw(Refresh::Visual);
    const bool trackKey = key < input_.shortcutKeys_.size();
    if ((message.message == WM_KEYUP || message.message == WM_SYSKEYUP) && trackKey && input_.shortcutKeys_[key]) {
        input_.shortcutKeys_.reset(key);
        return true;
    }
    if (message.message != WM_KEYDOWN && message.message != WM_SYSKEYDOWN) return false;
    const auto mods = modifiers();
    if ((mods & GHOSTTY_MODS_ALT) && key == VK_F4) {
        PostMessageW(window_, WM_CLOSE, 0, 0);
        return true;
    }
    if ((mods & GHOSTTY_MODS_ALT) && (key == VK_TAB || key == VK_SPACE)) return false;

    // A focus change can send the release to a different window. A fresh press clears the old record.
    const bool repeat = (message.lParam & (1 << 30)) != 0;
    if (trackKey && !repeat) input_.shortcutKeys_.reset(key);
    if (key == VK_OEM_COMMA && input_.shortcutKeys_[key]) return true;
    if ((!repeat || (trackKey && input_.shortcutKeys_[key])) &&
        (message.hwnd == window_ || config_.shortcutStyle == ShortcutStyle::Mac || key == VK_OEM_COMMA) &&
        shortcut(key, mods, message.hwnd, repeat)) {
        if (trackKey) input_.shortcutKeys_.set(key);
        return true;
    }
    if (trackKey && input_.shortcutKeys_[key]) return true;
    if (message.hwnd != window_) {
        if (!searching()) return false;
        if (key == VK_ESCAPE) { toggleSearch(false); return true; }
        if (key == VK_TAB && !(mods & (GHOSTTY_MODS_CTRL | GHOSTTY_MODS_ALT | GHOSTTY_MODS_SUPER))) {
            const std::array controls{searchInput_, searchNext_, searchClose_};
            const auto current = std::find(controls.begin(), controls.end(), message.hwnd);
            if (current == controls.end()) return false;
            const auto step = (mods & GHOSTTY_MODS_SHIFT) ? controls.size() - 1 : 1;
            SetFocus(controls[(current - controls.begin() + step) % controls.size()]);
            return true;
        }
        if (key == VK_RETURN && message.hwnd == searchClose_) { toggleSearch(false); return true; }
        if (key == VK_RETURN) { search((mods & GHOSTTY_MODS_SHIFT) != 0); return true; }
        return false;
    }
    input_.textPhysical_ = physicalKey(key, message.lParam);
    input_.textMods_ = mods;
    input_.textBase_ = input_.textPhysical_ == GHOSTTY_KEY_UNIDENTIFIED ? 0 : baseCodepoint(key);
    input_.textWin32_ = {static_cast<uint16_t>(key), static_cast<uint16_t>((message.lParam >> 16) & 0xff),
                         (message.lParam & (1 << 24)) != 0};
    input_.textAction_ = repeat ? GHOSTTY_KEY_ACTION_REPEAT : GHOSTTY_KEY_ACTION_PRESS;
    const bool keypad = input_.textPhysical_ >= GHOSTTY_KEY_NUMPAD_0 && input_.textPhysical_ <= GHOSTTY_KEY_NUMPAD_PAGE_DOWN;
    const bool appKeypad = keypad && terminal() && terminal()->applicationKeypad();
    input_.pendingTextKey_.reset();
    if (key != VK_PACKET) input_.highSurrogate_ = 0;
    if ((textKey(key) && !(mods & GHOSTTY_MODS_CTRL) && !appKeypad) ||
        key == VK_PROCESSKEY || input_.imeComposing_) {
        if (!input_.imeComposing_ && input_.textPhysical_ != GHOSTTY_KEY_UNIDENTIFIED)
            input_.pendingTextKey_ = keySlot(key, message.lParam);
        return false;
    }
    if (terminal() && input_.textPhysical_ != GHOSTTY_KEY_UNIDENTIFIED) {
        sendKey(keySlot(key, message.lParam), input_.textPhysical_, mods, input_.textAction_, input_.textBase_,
                {}, std::max<unsigned>(1, LOWORD(message.lParam)), input_.textWin32_);
        return true;
    }
    return false;
} catch (...) {
    diagnoseException(DiagnosticOperation::KeyboardMessage);
    return true;
}

std::optional<LRESULT> Window::inputMessage(UINT message, WPARAM wparam, LPARAM& lparam) {
    switch (message) {
    case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT && !sessions_.tabs_.empty() && GetCapture() != window_) {
            POINT point{};
            if (GetCursorPos(&point) && ScreenToClient(window_, &point)) {
                const auto* pane = paneAt(*sessions_.tabs_[sessions_.active_].root, point);
                const auto mods = modifiers();
                const bool plain = !(mods & (GHOSTTY_MODS_ALT | GHOSTTY_MODS_CTRL | GHOSTTY_MODS_SHIFT | GHOSTTY_MODS_SUPER));
                if (pane && pane->terminal && (linkModifiers(config_.shortcutStyle, mods) ||
                    (plain && !pane->terminal->mouseReporting())) && imageAt(*pane, point)) {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                    return TRUE;
                }
            }
        }
        break;
    case WM_MOUSEMOVE:
        if (input_.captionPressed_ >= 0) {
            const int hot = chrome_.captionAt({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
            if (std::exchange(input_.captionHot_, hot) != hot) redraw(Refresh::Visual);
        } else move({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
        return 0;
    case WM_MOUSELEAVE: {
        const auto previous = std::exchange(input_.hover_, POINT{-1, -1});
        updateHover(previous, input_.hover_);
        return 0;
    }
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN:
        click({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}, message == WM_RBUTTONDOWN ? GHOSTTY_MOUSE_BUTTON_RIGHT :
              message == WM_MBUTTONDOWN ? GHOSTTY_MOUSE_BUTTON_MIDDLE : GHOSTTY_MOUSE_BUTTON_LEFT,
              message == WM_LBUTTONDBLCLK);
        return 0;
    case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP: {
        if (message == WM_LBUTTONUP && input_.captionPressed_ >= 0) {
            int button = input_.captionPressed_;
            bool commit = chrome_.captionAt({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}) == button;
            ReleaseCapture();
            if (commit) {
                if (button == 2) PostMessageW(window_, WM_CLOSE, 0, 0);
                else ShowWindow(window_, button == 0 ? SW_MINIMIZE : IsZoomed(window_) ? SW_RESTORE : SW_MAXIMIZE);
            }
            return 0;
        }
        const POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        const bool contextMenu = message == WM_RBUTTONUP && input_.pointerButtons_.none() &&
            input_.pointerButton_ == GHOSTTY_MOUSE_BUTTON_RIGHT && input_.pointerPane_ &&
            PtInRect(&input_.pointerPane_->area, point);
        release(point, message == WM_RBUTTONUP ? GHOSTTY_MOUSE_BUTTON_RIGHT :
                message == WM_MBUTTONUP ? GHOSTTY_MOUSE_BUTTON_MIDDLE : GHOSTTY_MOUSE_BUTTON_LEFT);
        if (contextMenu) break; // DefWindowProc sends WM_CONTEXTMENU for this release.
        return 0;
    }
    case WM_CONTEXTMENU:
        if (reinterpret_cast<HWND>(wparam) == window_)
            openTerminalMenu({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
        return 0;
    case WM_CAPTURECHANGED:
        cancelDrag();
        return 0;
    case WM_CANCELMODE:
        cancelDrag();
        break;
    case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
        wheel({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}, GET_WHEEL_DELTA_WPARAM(wparam), message == WM_MOUSEHWHEEL);
        return 0;
    case WM_KEYUP: case WM_SYSKEYUP: {
        const auto slot = keySlot(wparam, lparam);
        const auto pressed = std::exchange(input_.pressedKeys_[slot], {});
        if (input_.pendingTextKey_ == slot) input_.pendingTextKey_.reset();
        if (terminal() && pressed.key != GHOSTTY_KEY_UNIDENTIFIED)
            terminal()->key(pressed.key, pressed.mods, GHOSTTY_KEY_ACTION_RELEASE, {}, pressed.codepoint, 1, pressed.win32);
        break;
    }
    case WM_CHAR: case WM_SYSCHAR: {
        auto character = static_cast<wchar_t>(wparam);
        if (character < L' ' || character == 0x7f) return 0;
        const auto scan = keyScan(lparam);
        auto repeat = std::max<unsigned>(1, LOWORD(lparam));
        if (IS_HIGH_SURROGATE(character)) {
            input_.highSurrogate_ = character;
            input_.surrogateScan_ = scan;
            input_.surrogateRepeat_ = repeat;
            return 0;
        }
        wchar_t text[]{character, 0};
        size_t length = 1;
        const auto leading = std::exchange(input_.highSurrogate_, L'\0');
        if (IS_LOW_SURROGATE(character)) {
            if (!leading || input_.surrogateScan_ != scan) return 0;
            text[0] = leading;
            text[1] = character;
            length = 2;
            repeat = std::min(repeat, input_.surrogateRepeat_);
        }
        if (input_.pendingTextKey_ && (!scan || scan == *input_.pendingTextKey_)) {
            auto win32 = input_.textWin32_;
            win32.has_unicode_char = true;
            win32.unicode_char = text[0];
            sendKey(*input_.pendingTextKey_, input_.textPhysical_, input_.textMods_, input_.textAction_,
                    input_.textBase_, narrow({text, length}), repeat, win32);
            return 0;
        }
        if (!scan && message == WM_CHAR) insertText({text, length}, repeat);
        return 0;
    }
    case WM_UNICHAR: {
        if (wparam == UNICODE_NOCHAR) return TRUE;
        if (wparam < 0x20 || wparam == 0x7f || wparam > 0x10ffff ||
            (wparam >= 0xd800 && wparam <= 0xdfff)) return 0;
        if (wparam <= 0xffff) {
            const auto unit = static_cast<wchar_t>(wparam);
            insertText({&unit, 1});
        } else {
            const auto scalar = wparam - 0x10000;
            const wchar_t units[]{static_cast<wchar_t>(0xd800 + (scalar >> 10)),
                                  static_cast<wchar_t>(0xdc00 + (scalar & 0x3ff))};
            insertText({units, 2});
        }
        return 0;
    }
    case WM_IME_STARTCOMPOSITION:
        input_.imeComposing_ = true;
        input_.imeSession_ = terminal() ? terminal()->id() : 0;
        input_.pendingTextKey_.reset();
        input_.highSurrogate_ = 0;
        updateIme();
        break;
    case WM_IME_ENDCOMPOSITION: input_.imeComposing_ = false; input_.imeSession_ = 0; break;
    case WM_IME_COMPOSITION:
        updateIme();
        if (lparam & GCS_RESULTSTR) {
            const ImeContext ime{window_, terminal() && terminal()->id() == input_.imeSession_
                ? ImmGetContext(window_) : nullptr};
            if (const auto context = ime.value) {
                LONG size = ImmGetCompositionStringW(context, GCS_RESULTSTR, nullptr, 0);
                if (size > 0) {
                    std::wstring text(size / sizeof(wchar_t), L'\0');
                    if (ImmGetCompositionStringW(context, GCS_RESULTSTR, text.data(), size) == size)
                        insertText(text);
                }
            }
            lparam &= ~GCS_RESULTSTR;
        }
        break;
    }
    return std::nullopt;
}

}
