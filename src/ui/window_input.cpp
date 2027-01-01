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

// A running browser may receive the URL from a short-lived launcher. Let the
// browser choose the destination window, including when it has several open.
BOOL CALLBACK grantBrowserForeground(HWND window, LPARAM executable) {
    if (!IsWindowVisible(window) || GetWindow(window, GW_OWNER)) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return TRUE;
    wchar_t path[MAX_PATH];
    DWORD length = MAX_PATH;
    const bool granted = QueryFullProcessImageNameW(process, 0, path, &length) &&
        _wcsicmp(path, reinterpret_cast<const wchar_t*>(executable)) == 0 && AllowSetForegroundWindow(pid);
    CloseHandle(process);
    return !granted;
}

void openWebLink(HWND owner, const std::wstring& target) {
    const auto* scheme = _wcsnicmp(target.c_str(), L"https:", 6) == 0 ? L"https" : L"http";
    wchar_t executable[MAX_PATH];
    DWORD length = MAX_PATH;
    const bool running = GetForegroundWindow() == owner &&
        AssocQueryStringW(ASSOCF_IS_PROTOCOL, ASSOCSTR_EXECUTABLE, scheme, L"open", executable, &length) == S_OK &&
        !EnumWindows(grantBrowserForeground, reinterpret_cast<LPARAM>(executable));

    SHELLEXECUTEINFOW browser{sizeof(browser)};
    browser.fMask = running ? 0 : SEE_MASK_NOCLOSEPROCESS;
    browser.hwnd = owner;
    browser.lpVerb = L"open";
    browser.lpFile = target.c_str();
    browser.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&browser) && browser.hProcess) {
        const auto pid = GetProcessId(browser.hProcess);
        if (pid && GetForegroundWindow() == owner) AllowSetForegroundWindow(pid);
        CloseHandle(browser.hProcess);
    }
}
}

void Window::openTerminalLink(const std::wstring& target, Terminal& terminal) {
    const auto owner = window_;
    auto link = localFileLink(target);
    if (!link) {
        openWebLink(owner, target);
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
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        ShellExecuteW(owner, L"explore", link->path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    if (attributes == INVALID_FILE_ATTRIBUTES) {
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
    if (!activated_ || GetFocus() != window_ || input_.gesture().selectionDrag || input_.gesture().pointerButtons.any() ||
        input_.gesture().dividerDrag || input_.gesture().scrollbarPane || input_.gesture().tabDrag != SIZE_MAX ||
        !PtInRect(&content, input_.hover()) || !linkModifiers(config_.shortcutStyle, modifiers())) return {};
    const auto [x, y] = contentPoint(pane, input_.hover());
    if (x < 0 || y < 0) return {};
    return POINT{x / graphics_.cellWidth(), y / graphics_.cellHeight()};
}

bool Window::pastDragThreshold(POINT point) const {
    return std::abs(point.x - input_.gesture().dragStart.x) >= std::max(2, GetSystemMetricsForDpi(SM_CXDRAG, dpi_)) ||
           std::abs(point.y - input_.gesture().dragStart.y) >= std::max(2, GetSystemMetricsForDpi(SM_CYDRAG, dpi_));
}

bool Window::startScrollbar(Pane& pane, POINT point, GhosttyMouseButton button) {
    const auto bar = scrollbarLayout(pane);
    if (!PtInRect(&bar.track, point)) return false;
    if (button != GHOSTTY_MOUSE_BUTTON_LEFT) return true;
    if (input_.beginScrollbar(pane, point, bar.thumb)) {
        pane.terminal->scrollPage(input_.gesture().scrollbarPage);
        SetTimer(window_, ScrollPageTimer, GetDoubleClickTime(), nullptr);
    }
    SetCapture(window_);
    if (GetCapture() != window_) cancelDrag();
    redrawPane(pane);
    return true;
}

void Window::repeatScrollbarPage() {
    if (!input_.gesture().scrollbarPane || !input_.gesture().scrollbarPage) {
        KillTimer(window_, ScrollPageTimer);
        return;
    }
    SetTimer(window_, ScrollPageTimer, 60, nullptr);
    auto& pane = *input_.gesture().scrollbarPane;
    const auto bar = scrollbarLayout(pane);
    if (IsRectEmpty(&bar.track)) {
        cancelDrag();
        return;
    }
    const auto point = input_.hover();
    if (PtInRect(&bar.track, point) &&
        (input_.gesture().scrollbarPage < 0 ? point.y < bar.thumb.top : point.y >= bar.thumb.bottom)) {
        pane.terminal->scrollPage(input_.gesture().scrollbarPage);
        redrawPane(pane);
    }
}

void Window::click(POINT point, GhosttyMouseButton button, bool doubleClick) {
    const auto previousDoubleClick = input_.takeDoubleClick();
    if (input_.gesture().scrollbarPane) return;
    if (input_.gesture().pointerButtons.any()) {
        const auto [x, y] = contentPoint(*input_.gesture().pointerPane, point);
        if (!input_.gesture().pointerButtons.test(button) &&
            input_.gesture().pointerPane->terminal->mouse(GHOSTTY_MOUSE_ACTION_PRESS, button, modifiers(),
                                          static_cast<float>(x), static_cast<float>(y), true)) {
            input_.holdButton(button);
        }
        input_.hoverAt(point);
        return;
    }
    cancelDrag();
    input_.hoverAt(point);
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && PtInRect(&chrome_.plus, point)) { newTab(); return; }
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && PtInRect(&chrome_.shellMenu, point)) { openShellMenu(); return; }
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && PtInRect(&chrome_.previous, point)) {
        if (workspace_.active() > 0) selectTab(workspace_.active() - 1);
        return;
    }
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && PtInRect(&chrome_.next, point)) {
        if (workspace_.active() + 1 < workspace_.tabs().size()) selectTab(workspace_.active() + 1);
        return;
    }
    for (size_t i = 0; i < chrome_.tabs.size(); ++i) {
        if (!PtInRect(&chrome_.tabs[i].hit, point)) continue;
        if ((button == GHOSTTY_MOUSE_BUTTON_LEFT && PtInRect(&chrome_.tabs[i].close, point)) ||
            button == GHOSTTY_MOUSE_BUTTON_MIDDLE) closeTab(i);
        else if (button == GHOSTTY_MOUSE_BUTTON_LEFT && workspace_.tabs().size() > 1) {
            selectTab(i);
            input_.beginTabDrag(workspace_.active(), point);
            SetCapture(window_);
        }
        return;
    }
    if (workspace_.tabs().empty()) return;
    auto* selected = paneAt(*workspace_.visibleRoot(), point);
    if (!selected) return;
    if (!selected->terminal) {
        SetFocus(window_);
        if (button == GHOSTTY_MOUSE_BUTTON_LEFT) {
            input_.beginDividerDrag(selected);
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
                input_.pressLink(selected, point, std::move(link));
                SetCapture(window_);
            }
            return;
        }
    }
    input_.pressPane(selected, button);
    const bool plainClick = !(mods & (GHOSTTY_MODS_ALT | GHOSTTY_MODS_CTRL | GHOSTTY_MODS_SHIFT | GHOSTTY_MODS_SUPER));
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && !doubleClick &&
        (linkClick || (plainClick && !terminal()->mouseReporting()))) {
        if (input_.pressImage(imageAt(*selected, point), point)) {
            if (linkClick) { SetCapture(window_); return; }
        }
    }
    const bool appMouse = terminal()->mouse(GHOSTTY_MOUSE_ACTION_PRESS, button, mods,
                                            static_cast<float>(x), static_cast<float>(y), true);
    if (appMouse) input_.holdButton(button);
    const bool line = input_.beginSelection(terminal()->id(), previousDoubleClick, point, button,
                                            mods, doubleClick, appMouse);
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && !appMouse) {
        if (searching()) resetSearch();
        terminal()->select(x, y, true, doubleClick, 0, line);
    }
    if (input_.gesture().selectionDrag || appMouse) SetCapture(window_);
    redrawPane(*selected);
}

void Window::move(POINT point) {
    TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, window_, 0};
    TrackMouseEvent(&tracking);
    const auto previous = input_.hover();
    input_.hoverAt(point);
    if (auto* pane = input_.gesture().scrollbarPane) {
        const auto bar = scrollbarLayout(*pane);
        if (IsRectEmpty(&bar.track)) {
            cancelDrag();
            return;
        }
        if (!input_.gesture().scrollbarPage) {
            const LONG length = bar.thumb.bottom - bar.thumb.top;
            const LONG travel = bar.track.bottom - bar.track.top - length;
            pane->terminal->scrollTo((point.y - bar.track.top - input_.gesture().scrollbarGrab * length) / travel);
            redrawPane(*pane);
        }
        return;
    }
    if (!input_.gesture().pressedLink.empty()) {
        if (pastDragThreshold(point)) cancelDrag();
        return;
    }
    if (input_.gesture().pressedImage && pastDragThreshold(point)) input_.cancelImage();
    if (input_.gesture().tabDrag != SIZE_MAX) {
        input_.trackTabDrag(point);
        for (size_t i = 0; input_.gesture().draggingTab && i < chrome_.tabs.size(); ++i) {
            if (i == input_.gesture().tabDrag || !PtInRect(&chrome_.tabs[i].hit, point)) continue;
            input_.moveTab(workspace_, i);
            layout();
            redraw();
            break;
        }
    }
    if (input_.gesture().dividerDrag) {
        auto& pane = *input_.gesture().dividerDrag;
        int offset = pane.stacked ? point.y - pane.area.top : point.x - pane.area.left;
        int extent = pane.stacked ? pane.area.bottom - pane.area.top : pane.area.right - pane.area.left;
        const auto ratio = std::clamp(static_cast<double>(offset) / std::max(1, extent), 0.1, 0.9);
        if (ratio != pane.ratio) {
            pane.ratio = ratio;
            if (!std::exchange(dividerPending_, true)) redraw(Refresh::ChangedPanes);
        }
        return;
    }
    const bool appMouse = input_.gesture().pointerButtons.any();
    auto* selected = input_.gesture().selectionDrag || appMouse ? input_.gesture().pointerPane : focus();
    if (selected && (input_.gesture().selectionDrag || appMouse ||
                     (PtInRect(&selected->area, point) && point.x < paneContent(*selected).right))) {
        const auto [x, y] = contentPoint(*selected, point);
        if (input_.gesture().selectionDrag) {
            if (!input_.gesture().selectionStarted && !pastDragThreshold(point)) return;
            input_.startSelection();
            const int scrollDirection = point.y < selected->area.top ? -1 : point.y >= selected->area.bottom ? 1 : 0;
            selected->terminal->select(x, y, false, false, scrollDirection, false, input_.gesture().rectangleSelection);
            redrawPane(*selected);
        } else {
            selected->terminal->mouse(GHOSTTY_MOUSE_ACTION_MOTION,
                appMouse ? input_.gesture().pointerButton : GHOSTTY_MOUSE_BUTTON_UNKNOWN, modifiers(),
                static_cast<float>(x), static_cast<float>(y), appMouse);
        }
    }
    updateHover(previous, point);
}

void Window::flushDividerDrag() {
    if (!std::exchange(dividerPending_, false) || !input_.gesture().dividerDrag) return;
    auto& pane = *input_.gesture().dividerDrag;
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
    if (workspace_.tabs().empty() || (point.y < header() && previous.y < header())) return;
    auto& root = *workspace_.visibleRoot();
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
    input_.hoverAt(point);
    if (input_.gesture().scrollbarPane) {
        if (button == GHOSTTY_MOUSE_BUTTON_LEFT) cancelDrag();
        return;
    }
    if (!input_.gesture().pressedLink.empty()) {
        if (button != GHOSTTY_MOUSE_BUTTON_LEFT) return;
        auto* pane = input_.gesture().pointerPane;
        const bool open = !pastDragThreshold(point) && linkAt(*pane, point) == input_.gesture().pressedLink;
        auto link = input_.takeLink();
        cancelDrag();
        if (open) openTerminalLink(link, *pane->terminal);
        return;
    }
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && input_.gesture().pressedImage && !pastDragThreshold(point) &&
        imageAt(*input_.gesture().pointerPane, point) == input_.gesture().pressedImage) {
        openImage(input_.gesture().pressedImage);
        return;
    }
    if (input_.gesture().pointerButtons.any()) {
        if (!input_.gesture().pointerButtons.test(button)) return;
        releaseAppButton(point, button);
        if (input_.gesture().pointerButtons.any()) {
            input_.resumeHeldButton();
            return;
        }
    }
    cancelDrag();
    if (linkModifiers(config_.shortcutStyle, modifiers())) redraw(Refresh::Visual);
}

void Window::releaseAppButton(POINT point, GhosttyMouseButton button) {
    input_.releaseButton(button);
    const auto [x, y] = contentPoint(*input_.gesture().pointerPane, point);
    input_.gesture().pointerPane->terminal->mouse(GHOSTTY_MOUSE_ACTION_RELEASE, button, modifiers() & ~GHOSTTY_MODS_SHIFT,
                                  static_cast<float>(x), static_cast<float>(y), input_.gesture().pointerButtons.any());
}

bool WindowInputController::prepareKey(const MSG& message, GhosttyMods mods, bool repeat, Terminal* target) {
    const auto key = message.wParam;
    textKeyState_.physical = physicalKey(key, message.lParam);
    textKeyState_.mods = mods;
    textKeyState_.base = textKeyState_.physical == GHOSTTY_KEY_UNIDENTIFIED ? 0 : baseCodepoint(key);
    textKeyState_.win32 = {static_cast<uint16_t>(key), static_cast<uint16_t>((message.lParam >> 16) & 0xff),
                  (message.lParam & (1 << 24)) != 0};
    textKeyState_.action = repeat ? GHOSTTY_KEY_ACTION_REPEAT : GHOSTTY_KEY_ACTION_PRESS;
    const bool keypad = textKeyState_.physical >= GHOSTTY_KEY_NUMPAD_0 && textKeyState_.physical <= GHOSTTY_KEY_NUMPAD_PAGE_DOWN;
    const bool appKeypad = keypad && target && target->applicationKeypad();
    textKeyState_.slot.reset();
    if (key != VK_PACKET) highSurrogate_ = 0;
    if ((textKey(key) && !(mods & GHOSTTY_MODS_CTRL) && !appKeypad) ||
        key == VK_PROCESSKEY || composing()) {
        if (!composing() && textKeyState_.physical != GHOSTTY_KEY_UNIDENTIFIED)
            textKeyState_.slot = keySlot(key, message.lParam);
        return true;
    }
    return false;
}

size_t WindowInputController::decodeCharacter(wchar_t character, unsigned scan, unsigned& repeat, wchar_t (&text)[2]) {
    if (IS_HIGH_SURROGATE(character)) {
        highSurrogate_ = character;
        surrogateScan_ = scan;
        surrogateRepeat_ = repeat;
        return 0;
    }
    text[0] = character;
    size_t length = 1;
    const auto leading = std::exchange(highSurrogate_, L'\0');
    if (IS_LOW_SURROGATE(character)) {
        if (!leading || surrogateScan_ != scan) return 0;
        text[0] = leading;
        text[1] = character;
        length = 2;
        repeat = std::min(repeat, surrogateRepeat_);
    }
    return length;
}

bool WindowInputController::beginScrollbar(Pane& pane, POINT point, const RECT& thumb) {
    gesture_.scrollbarPane = &pane;
    if (PtInRect(&thumb, point)) {
        gesture_.scrollbarGrab = double(point.y - thumb.top) / (thumb.bottom - thumb.top);
    } else {
        gesture_.scrollbarPage = point.y < thumb.top ? -1 : 1;
        return true;
    }
    return false;
}

bool WindowInputController::beginSelection(UINT_PTR session, UINT_PTR previousDoubleClick, POINT point,
                                           GhosttyMouseButton button, GhosttyMods mods, bool doubleClick, bool appMouse) {
    const auto now = static_cast<DWORD>(GetMessageTime());
    const bool line = !doubleClick && previousDoubleClick == session &&
        now - doubleClickTime_ <= GetDoubleClickTime() &&
        std::abs(point.x - doubleClickPoint_.x) <= GetSystemMetrics(SM_CXDOUBLECLK) / 2 &&
        std::abs(point.y - doubleClickPoint_.y) <= GetSystemMetrics(SM_CYDOUBLECLK) / 2;
    gesture_.rectangleSelection = (mods & GHOSTTY_MODS_ALT) != 0;
    gesture_.selectionDrag = button == GHOSTTY_MOUSE_BUTTON_LEFT && !appMouse && !doubleClick && !line;
    if (gesture_.selectionDrag) gesture_.dragStart = point;
    if (doubleClick && button == GHOSTTY_MOUSE_BUTTON_LEFT && !appMouse) {
        doubleClickSession_ = session;
        doubleClickTime_ = now;
        doubleClickPoint_ = point;
    }
    return line;
}

void WindowInputController::endDrag() {
    gesture_ = {};
}

int WindowInputController::zoomSteps(int delta) {
    wheelDelta_ = 0;
    zoomWheelDelta_ += delta;
    const int steps = zoomWheelDelta_ / WHEEL_DELTA;
    zoomWheelDelta_ %= WHEEL_DELTA;
    return steps;
}

int WindowInputController::wheelSteps(UINT_PTR target, bool horizontal, GhosttyMods mod, int delta) {
    zoomWheelDelta_ = 0;
    if (wheelTarget_ != target || wheelHorizontal_ != horizontal || wheelMods_ != mod) wheelDelta_ = 0;
    wheelTarget_ = target;
    wheelHorizontal_ = horizontal;
    wheelMods_ = mod;
    if (!target) return 0;
    wheelDelta_ += delta;
    int steps = wheelDelta_ / WHEEL_DELTA;
    wheelDelta_ %= WHEEL_DELTA;
    return steps;
}

void WindowInputController::releaseKeys(Terminal* current) {
    for (auto& entry : pressedKeys_) {
        const auto pressed = std::exchange(entry, {});
        if (current && pressed.key != GHOSTTY_KEY_UNIDENTIFIED)
            current->key(pressed.key, pressed.mods, GHOSTTY_KEY_ACTION_RELEASE, {}, pressed.codepoint, 1, pressed.win32);
    }
}

void Window::cancelDrag() {
    flushDividerDrag();
    if (input_.endScrollbar()) {
        KillTimer(window_, ScrollPageTimer);
        redraw();
    }
    for (auto button : {GHOSTTY_MOUSE_BUTTON_LEFT, GHOSTTY_MOUSE_BUTTON_RIGHT, GHOSTTY_MOUSE_BUTTON_MIDDLE})
        if (input_.gesture().pointerButtons.test(button)) releaseAppButton(input_.hover(), button);
    if (input_.gesture().selectionDrag) input_.gesture().pointerPane->terminal->endSelectionGesture();
    input_.endDrag();
    if (input_.releaseCaption()) redraw(Refresh::Visual);
    if (GetCapture() == window_) ReleaseCapture();
}

void Window::wheel(POINT point, int delta, bool horizontal) {
    if (workspace_.tabs().empty()) return;
    if (!input_.gesture().pressedLink.empty() || input_.gesture().pressedImage) cancelDrag();
    ScreenToClient(window_, &point);
    auto mod = modifiers();
    auto* selected = input_.gesture().pointerButtons.any() ? input_.gesture().pointerPane : paneAt(*workspace_.visibleRoot(), point);
    const auto target = selected && selected->terminal ? selected->terminal->id() : 0;
    if (!horizontal && (mod & GHOSTTY_MODS_CTRL) &&
        (!config_.shortcutStyle.applicationWheel || !target ||
         (mod & GHOSTTY_MODS_SHIFT) || !selected->terminal->mouseReporting())) {
        const int steps = input_.zoomSteps(delta);
        if (steps) zoomFont(steps);
        return;
    }
    int steps = input_.wheelSteps(target, horizontal, mod, delta);
    if (!steps || !selected || !selected->terminal) return;
    const auto bar = scrollbarLayout(*selected);
    const bool overScrollbar = !input_.gesture().pointerButtons.any() && PtInRect(&bar.track, point);
    const auto [x, y] = contentPoint(*selected, point);
    while (steps) {
        bool up = steps > 0;
        if (overScrollbar) {
            if (!horizontal) selected->terminal->scroll(up ? -3 : 3);
        } else {
            selected->terminal->wheel(up, mod, static_cast<float>(x), static_cast<float>(y),
                                      input_.gesture().pointerButtons.any(), horizontal);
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
    if (headerFocus_ != HeaderFocus::None || !hints_.empty() || copying_ || !current || text.empty()) return;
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
    if (action == GHOSTTY_KEY_ACTION_REPEAT && input_.pressedKey(slot) == GHOSTTY_KEY_UNIDENTIFIED) return;
    const auto result = current->key(key, mods, action, text, codepoint, repeat, win32, true);
    if (result == PasteResult::Queued && action == GHOSTTY_KEY_ACTION_PRESS) {
        if (IS_HIGH_SURROGATE(win32.unicode_char)) {
            win32.has_unicode_char = true;
            win32.unicode_char = 0;
        }
        input_.pressKey(slot, {key, mods, codepoint, win32});
    }
    if (action != GHOSTTY_KEY_ACTION_RELEASE) updateAfterKeyboardInput(*current, result);
    else if (result == PasteResult::QueueFull) redraw();
}

void Window::releaseKeys() {
    if (input_.cancelText()) {
        const ImeContext ime{window_, ImmGetContext(window_)};
        if (ime.value) ImmNotifyIME(ime.value, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
    }
    auto* current = terminal();
    input_.releaseKeys(current);
}

void Window::cycleFocus(bool reverse) {
    const bool inHeader = headerFocus_ != HeaderFocus::None;
    const bool inSearch = GetFocus() != window_ && searching();
    headerFocus_ = HeaderFocus::None;
    if ((!reverse && !inHeader && !inSearch) || (reverse && (inSearch || (!inHeader && !searching())))) {
        releaseKeys();
        SetFocus(window_);
        headerFocus_ = HeaderFocus::Tabs;
    } else if (searching() && ((!reverse && inHeader) || (reverse && !inSearch && !inHeader))) {
        SetFocus(searchBar_.input());
    } else SetFocus(window_);
    redraw();
}

void Window::headerKey(WPARAM key, GhosttyMods mods) {
    if (key == VK_ESCAPE) headerFocus_ = HeaderFocus::None;
    else if (key == VK_TAB) {
        const auto next = (static_cast<int>(headerFocus_) - 1 + (mods & GHOSTTY_MODS_SHIFT ? 2 : 1)) % 3;
        headerFocus_ = static_cast<HeaderFocus>(next + 1);
    } else if (key == VK_RETURN || key == VK_SPACE || key == VK_DOWN) {
        const auto item = std::exchange(headerFocus_, HeaderFocus::None);
        if (item == HeaderFocus::Profiles || key == VK_DOWN) openShellMenu();
        else if (item == HeaderFocus::NewTab) newTab();
    } else if (headerFocus_ == HeaderFocus::Tabs) {
        if (key == VK_LEFT || key == VK_RIGHT)
            execute(key == VK_LEFT ? ShortcutAction::PreviousTab : ShortcutAction::NextTab);
        if (key == VK_HOME) selectTab(0);
        if (key == VK_END) selectTab(workspace_.tabs().size() - 1);
    }
    redraw();
}

void Window::leaderKey(WPARAM key, GhosttyMods mods) {
    switch (key) {
    case 'D': execute(mods & GHOSTTY_MODS_SHIFT ? ShortcutAction::SplitDown : ShortcutAction::SplitRight); break;
    case 'H': execute(ShortcutAction::FocusLeft); break;
    case 'J': execute(ShortcutAction::FocusDown); break;
    case 'K': execute(ShortcutAction::FocusUp); break;
    case 'L': execute(ShortcutAction::FocusRight); break;
    case 'Z': execute(ShortcutAction::MaximizePane); break;
    case VK_OEM_4: execute(ShortcutAction::CopyMode); break;
    case 'P': execute(ShortcutAction::Palette); break;
    case VK_OEM_2:
        showNotice(window_, L"Leader shortcuts", L"D   Split right     Shift+D   Split down\r\n"
                   L"H J K L   Focus pane     Z   Maximize or restore\r\n"
                   L"[   Copy mode     P   Command palette\r\n"
                   L"Esc   Cancel     Repeat leader to send it to the terminal");
        break;
    }
}

void Window::hintKey(WPARAM key, GhosttyMods mods) {
    if (key == VK_SHIFT || key == VK_MENU || key == VK_CONTROL) return;
    const auto index = hintKeys.find(static_cast<wchar_t>(key));
    auto hints = std::exchange(hints_, {});
    redraw();
    if (index >= hints.size() || !terminal()) return;
    const auto& hint = hints[index];
    if (hint.copyOnly || (mods & GHOSTTY_MODS_SHIFT)) {
        writeClipboard(window_, hint.target);
        return;
    }
    auto session = focus()->terminal.retain();
    const auto owner = window_;
    if (session->linkAt(hint.cell.x, hint.cell.y) != hint.target) return;
    if (showNotice(owner, L"Open this target?", hint.target.c_str(), L"&Open") &&
        ownsWindow(owner, this) && terminal() == session.get()) openTerminalLink(hint.target, *session);
}

void Window::leaveCopyMode() {
    if (!std::exchange(copying_, false)) return;
    copyShape_ = CopyShape::None;
    if (terminal()) terminal()->keyboardSelection({}, CopyShape::None);
    if (searching()) toggleSearch(false);
    redraw();
}

void Window::copyKey(WPARAM key, GhosttyMods mods) {
    auto* term = terminal();
    if (!term) return;
    const bool shift = mods & GHOSTTY_MODS_SHIFT;
    const auto& rows = term->publishedFrame().rows;
    if (rows.empty() || rows.front().empty()) { leaveCopyMode(); return; }
    auto& [x, y] = copyCell_;
    const LONG bottom = static_cast<LONG>(rows.size()) - 1;
    y = std::clamp(y, 0L, bottom);
    const LONG right = static_cast<LONG>(rows[y].size()) - 1;
    if (right < 0) return;
    x = std::clamp(x, 0L, right);
    const auto select = [&](CopyShape shape, bool start = false) {
        copyShape_ = term->keyboardSelection(copyCell_, shape, start) ? shape : CopyShape::None;
        redrawPane(*focus());
    };
    if (shift && key >= VK_LEFT && key <= VK_DOWN && copyShape_ == CopyShape::None)
        select(CopyShape::Character, true);
    const auto space = [&](LONG i) {
        auto& cell = rows[y][i];
        return cell.width && (cell.text.empty() || iswspace(cell.text.front()));
    };
    switch (key) {
    case VK_ESCAPE:
        if (copyShape_ != CopyShape::None) select(CopyShape::None);
        else leaveCopyMode();
        return;
    case 'Y': case VK_RETURN:
        if (copyShape_ == CopyShape::None && !term->hasSelection()) select(CopyShape::Character, true);
        copy();
        leaveCopyMode();
        return;
    case 'V':
        select((mods & GHOSTTY_MODS_CTRL) ? CopyShape::Rectangle : shift ? CopyShape::Line : CopyShape::Character, true);
        return;
    case VK_OEM_2:
        select(CopyShape::None);
        toggleSearch(true);
        return;
    case 'N':
        if (searching()) search(shift);
        return;
    case VK_LEFT: case 'H': if (x > 0) --x; break;
    case VK_RIGHT: case 'L':
        if (x < right) x = std::min(right, x + std::max(1, int(rows[y][x].width)));
        break;
    case VK_UP: case 'K': if (y) --y; else term->scroll(-1); break;
    case VK_DOWN: case 'J': if (y < bottom) ++y; else term->scroll(1); break;
    case 'W':
        while (x < right && !space(x)) ++x;
        while (x < right && space(x)) ++x;
        break;
    case 'B':
        while (x && space(x - 1)) --x;
        while (x && !space(x - 1)) --x;
        break;
    case VK_HOME: case '0': x = 0; break;
    case '4': if (!shift) return; [[fallthrough]];
    case VK_END:
        x = right;
        while (x && space(x)) --x;
        break;
    case 'G': term->scrollTo(shift ? 1. : 0.); y = shift ? bottom : 0; break;
    case VK_PRIOR: case VK_NEXT: term->scrollPage(key == VK_PRIOR ? -1 : 1); break;
    default: return;
    }
    if (x && static_cast<size_t>(x) < rows[y].size() && !rows[y][x].width) --x;
    if (copyShape_ != CopyShape::None) select(copyShape_);
    else redrawPane(*focus());
}

bool Window::shortcut(WPARAM key, GhosttyMods mods, HWND source, bool repeat) {
    const auto action = shortcutFor(config_.shortcutStyle, bindings_, key, mods);
    if (!action) return false;
    if (repeat && !(*action >= ShortcutAction::ResizeLeft && *action <= ShortcutAction::ResizeRight) &&
        *action != ShortcutAction::ZoomIn && *action != ShortcutAction::ZoomOut &&
        *action != ShortcutAction::ScrollUp && *action != ShortcutAction::ScrollDown) return true;
    return execute(*action, source);
}

bool Window::execute(ShortcutAction command, HWND source) {
    switch (command) {
    case ShortcutAction::FocusNext:
    case ShortcutAction::FocusPrevious:
        cycleFocus(command == ShortcutAction::FocusPrevious);
        break;
    case ShortcutAction::ContextMenu: openTerminalMenu({-1, -1}); break;
    case ShortcutAction::Leader:
        if (!copying_) {
            SetFocus(window_);
            leader_ = SetTimer(window_, LeaderTimer, 2500, nullptr) != 0;
            redraw();
        }
        break;
    case ShortcutAction::Hints:
        if (terminal()) {
            cancelDrag();
            releaseKeys();
            SetFocus(window_);
            hints_ = terminal()->visibleHints();
            if (hints_.empty()) MessageBeep(MB_ICONINFORMATION);
            redraw();
        }
        break;
    case ShortcutAction::CopyMode:
        if (terminal()) {
            cancelDrag();
            releaseKeys();
            SetFocus(window_);
            const auto& cursor = terminal()->publishedFrame().cursor;
            copyCell_ = cursor.viewport_has_value ? POINT{cursor.viewport_x, cursor.viewport_y} : POINT{};
            copying_ = true;
            redraw();
        }
        break;
    case ShortcutAction::Palette:
    case ShortcutAction::Sessions:
    case ShortcutAction::RenameTab:
        openPicker(command);
        break;
    case ShortcutAction::NewTab: newTab(); break;
    case ShortcutAction::ShellMenu: openShellMenu(); break;
    case ShortcutAction::NewWindow:
        openWindow(sessions_, {.inheritedDirectory = terminal() ? terminal()->inheritedDirectory() : StartingDirectory{}}, config_);
        break;
    case ShortcutAction::Close: closePane(); break;
    case ShortcutAction::SplitRight: split(false); break;
    case ShortcutAction::SplitDown: split(true); break;
    case ShortcutAction::Search: toggleSearch(true); break;
    case ShortcutAction::OpenConfig: openConfig(); break;
    case ShortcutAction::CopyLastCommand:
    case ShortcutAction::CopyLastOutput:
    case ShortcutAction::SelectLastOutput:
        if (terminal() && terminal()->lastOutput(command == ShortcutAction::SelectLastOutput)) {
            if (command == ShortcutAction::CopyLastOutput) copy(true);
            else if (command == ShortcutAction::SelectLastOutput) redrawPane(*focus());
            else if (auto text = terminal()->commandInput(); !text.empty()) writeClipboard(window_, text);
        } else MessageBeep(MB_ICONINFORMATION);
        break;
    case ShortcutAction::CopyDiagnostics: {
        const auto report = diagnosticSummary();
        if (!writeClipboard(window_, report))
            showNotice(window_, L"Still Terminal diagnostics", report.c_str());
        break;
    }
    case ShortcutAction::Copy:
        if (source && source == searchBar_.input()) SendMessageW(source, WM_COPY, 0, 0);
        else copy();
        break;
    case ShortcutAction::Paste:
        if (source && source == searchBar_.input()) SendMessageW(source, WM_PASTE, 0, 0);
        else paste();
        break;
    case ShortcutAction::PreviousTab:
    case ShortcutAction::NextTab:
        if (!workspace_.tabs().empty()) {
            const auto step = command == ShortcutAction::PreviousTab ? workspace_.tabs().size() - 1 : 1;
            selectTab((workspace_.active() + step) % workspace_.tabs().size());
        }
        break;
    case ShortcutAction::Tab1:
    case ShortcutAction::Tab2:
    case ShortcutAction::Tab3:
    case ShortcutAction::Tab4:
    case ShortcutAction::Tab5:
    case ShortcutAction::Tab6:
    case ShortcutAction::Tab7:
    case ShortcutAction::Tab8:
    case ShortcutAction::Tab9:
        selectTab(static_cast<size_t>(command) - static_cast<size_t>(ShortcutAction::Tab1));
        break;
    case ShortcutAction::LastTab:
        if (focus()) selectTab(workspace_.lastTab());
        break;
    case ShortcutAction::MoveTabLeft:
    case ShortcutAction::MoveTabRight:
        cancelDrag();
        workspace_.moveTab(workspace_.active(), workspace_.active() + (command == ShortcutAction::MoveTabLeft ? -1 : 1));
        layout();
        redraw();
        break;
    case ShortcutAction::MoveTabNewWindow:
    case ShortcutAction::MoveTabNextWindow:
        moveTabToWindow(command == ShortcutAction::MoveTabNewWindow);
        return true;
    case ShortcutAction::FocusLeft:
    case ShortcutAction::FocusDown:
    case ShortcutAction::FocusUp:
    case ShortcutAction::FocusRight:
        focusPane(workspace_.neighbor((command == ShortcutAction::FocusRight) - (command == ShortcutAction::FocusLeft),
                                      (command == ShortcutAction::FocusDown) - (command == ShortcutAction::FocusUp)));
        break;
    case ShortcutAction::ResizeLeft:
    case ShortcutAction::ResizeDown:
    case ShortcutAction::ResizeUp:
    case ShortcutAction::ResizeRight:
    case ShortcutAction::MaximizePane:
    case ShortcutAction::EqualizePanes:
        if (focus()) {
            cancelDrag();
            if (command == ShortcutAction::MaximizePane) workspace_.maximize();
            else if (command == ShortcutAction::EqualizePanes) workspace_.equalize();
            else {
                const bool vertical = command == ShortcutAction::ResizeUp || command == ShortcutAction::ResizeDown;
                const int sign = command == ShortcutAction::ResizeLeft || command == ShortcutAction::ResizeUp ? -1 : 1;
                workspace_.resizeDivider(vertical, sign * (vertical ? graphics_.cellHeight() : 2 * graphics_.cellWidth()));
            }
            layout();
            redraw();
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
            pane->terminal->scrollPage(command == ShortcutAction::ScrollUp ? -1 : 1);
            redrawPane(*pane);
        }
        break;
    case ShortcutAction::ScrollTop:
    case ShortcutAction::ScrollBottom:
        if (auto* pane = focus()) {
            pane->terminal->scrollTo(command == ShortcutAction::ScrollBottom ? 1. : 0.);
            redrawPane(*pane);
        }
        break;
    case ShortcutAction::PreviousPrompt:
    case ShortcutAction::NextPrompt:
        if (auto* pane = focus()) {
            pane->terminal->scroll(command == ShortcutAction::PreviousPrompt ? -1 : 1, true);
            redrawPane(*pane);
        }
        break;
    }
    return true;
}

bool Window::pretranslate(const MSG& message) try {
    if (lifecycle_.retiring()) return false;
    auto key = message.wParam;
    if (message.hwnd == window_ && key == VK_PROCESSKEY &&
        (copying_ || leader_ || !hints_.empty() || headerFocus_ != HeaderFocus::None)) {
        key = ImmGetVirtualKey(window_);
        if (!key || key == VK_PROCESSKEY) key = MapVirtualKeyW((message.lParam >> 16) & 255, MAPVK_VSC_TO_VK);
    }
    if (message.hwnd == window_ && key == VK_MENU) {
        if ((message.message == WM_SYSKEYDOWN || message.message == WM_KEYDOWN) &&
            GetKeyState(VK_LMENU) < 0 && !(message.lParam & (1 << 30)))
            SetTimer(window_, TabHintTimer, 280, nullptr);
        if (message.message == WM_SYSKEYUP || message.message == WM_KEYUP) {
            KillTimer(window_, TabHintTimer);
            if (std::exchange(tabHints_, false)) redraw();
        }
    }
    if (message.hwnd == window_ && (key == VK_CONTROL || key == VK_SHIFT || key == VK_MENU) &&
        (message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN ||
         message.message == WM_KEYUP || message.message == WM_SYSKEYUP)) redraw(Refresh::Visual);
    if ((message.message == WM_KEYUP || message.message == WM_SYSKEYUP) && input_.shortcutHeld(key)) {
        input_.trackShortcut(key, false);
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
    if (!repeat) input_.trackShortcut(key, false);
    const auto binding = shortcutFor(config_.shortcutStyle, bindings_, key, mods);
    const bool cycle = binding == ShortcutAction::FocusNext || binding == ShortcutAction::FocusPrevious;
    bool passLeader = false;
    if (message.hwnd == window_ && leader_ && (key == VK_SHIFT || key == VK_MENU || key == VK_CONTROL)) {
        input_.trackShortcut(key, true);
        return true;
    }
    if (message.hwnd == window_ && leader_) {
        if (repeat) return true;
        KillTimer(window_, LeaderTimer);
        leader_ = false;
        redraw();
        passLeader = binding == ShortcutAction::Leader;
        if (!passLeader) {
            input_.trackShortcut(key, true);
            leaderKey(key, mods);
            return true;
        }
    }
    if (message.hwnd == window_ && headerFocus_ != HeaderFocus::None && !cycle) {
        if (!repeat || key == VK_LEFT || key == VK_RIGHT) headerKey(key, mods);
        input_.trackShortcut(key, true);
        return true;
    }
    if (message.hwnd == window_ && !hints_.empty()) {
        if (!repeat) hintKey(key, mods);
        input_.trackShortcut(key, true);
        return true;
    }
    if (message.hwnd == window_ && copying_) {
        if (!repeat || (input_.shortcutHeld(key) && key != VK_ESCAPE && key != 'V')) copyKey(key, mods);
        input_.trackShortcut(key, true);
        return true;
    }
    if (message.hwnd == window_ && key == VK_APPS) {
        if (!repeat) openTerminalMenu({-1, -1});
        input_.trackShortcut(key, true);
        return true;
    }
    if (key == VK_OEM_COMMA && input_.shortcutHeld(key)) return true;
    const auto sender = id();
    if (!passLeader && (!repeat || input_.shortcutHeld(key)) &&
        (message.hwnd == window_ || cycle || config_.shortcutStyle.childShortcuts || key == VK_OEM_COMMA) &&
        shortcut(key, mods, message.hwnd, repeat)) {
        // Moving the last tab can synchronously destroy the sending window.
        if (auto* current = WindowManager::resolve(sender)) current->input_.trackShortcut(key, true);
        return true;
    }
    if (input_.shortcutHeld(key)) return true;
    if (message.hwnd != window_) {
        if (!searching()) return false;
        if (key == VK_ESCAPE) {
            toggleSearch(false);
            input_.trackShortcut(key, true);
            return true;
        }
        if (key == VK_TAB && !(mods & (GHOSTTY_MODS_CTRL | GHOSTTY_MODS_ALT | GHOSTTY_MODS_SUPER))) {
            const std::array controls{searchBar_.input(), searchBar_.next(), searchBar_.closeButton()};
            const auto current = std::find(controls.begin(), controls.end(), message.hwnd);
            if (current == controls.end()) return false;
            const auto step = (mods & GHOSTTY_MODS_SHIFT) ? controls.size() - 1 : 1;
            SetFocus(controls[(current - controls.begin() + step) % controls.size()]);
            return true;
        }
        if (key == VK_RETURN && message.hwnd == searchBar_.closeButton()) { toggleSearch(false); return true; }
        if (key == VK_RETURN && (mods & GHOSTTY_MODS_CTRL) && terminal() && terminal()->hasSelection()) {
            copy();
            if (copying_) leaveCopyMode();
            else toggleSearch(false);
            input_.trackShortcut(key, true);
            return true;
        }
        if (key == VK_RETURN) {
            search((mods & GHOSTTY_MODS_SHIFT) != 0);
            if (copying_) {
                SetFocus(window_);
                input_.trackShortcut(key, true);
            }
            return true;
        }
        return false;
    }
    if (input_.prepareKey(message, mods, repeat, terminal())) return false;
    const auto& textKey = input_.textKeyState();
    if (terminal() && textKey.physical != GHOSTTY_KEY_UNIDENTIFIED) {
        sendKey(keySlot(key, message.lParam), textKey.physical, mods, textKey.action, textKey.base,
                {}, std::max<unsigned>(1, LOWORD(message.lParam)), textKey.win32);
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
        if (LOWORD(lparam) == HTCLIENT && !workspace_.tabs().empty() && GetCapture() != window_) {
            POINT point{};
            if (GetCursorPos(&point) && ScreenToClient(window_, &point)) {
                const auto* pane = paneAt(*workspace_.visibleRoot(), point);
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
        if (input_.captionPressed() >= 0) {
            const int hot = chrome_.captionAt({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
            if (input_.hoverCaption(hot)) redraw(Refresh::Visual);
        } else move({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
        return 0;
    case WM_MOUSELEAVE: {
        const auto previous = input_.hoverAt({-1, -1});
        updateHover(previous, input_.hover());
        return 0;
    }
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN:
        if (headerFocus_ != HeaderFocus::None || leader_ || !hints_.empty()) redraw();
        headerFocus_ = HeaderFocus::None;
        leader_ = false;
        hints_.clear();
        leaveCopyMode();
        click({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}, message == WM_RBUTTONDOWN ? GHOSTTY_MOUSE_BUTTON_RIGHT :
              message == WM_MBUTTONDOWN ? GHOSTTY_MOUSE_BUTTON_MIDDLE : GHOSTTY_MOUSE_BUTTON_LEFT,
              message == WM_LBUTTONDBLCLK);
        return 0;
    case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP: {
        if (message == WM_LBUTTONUP && input_.captionPressed() >= 0) {
            int button = input_.captionPressed();
            bool commit = chrome_.captionAt({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}) == button;
            ReleaseCapture();
            if (commit) {
                if (button == 2) PostMessageW(window_, WM_CLOSE, 0, 0);
                else ShowWindow(window_, button == 0 ? SW_MINIMIZE : IsZoomed(window_) ? SW_RESTORE : SW_MAXIMIZE);
            }
            return 0;
        }
        const POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        const bool contextMenu = message == WM_RBUTTONUP && input_.gesture().pointerButtons.none() &&
            input_.gesture().pointerButton == GHOSTTY_MOUSE_BUTTON_RIGHT && input_.gesture().pointerPane &&
            PtInRect(&input_.gesture().pointerPane->area, point);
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
        if (!hints_.empty()) {
            hints_.clear();
            redraw();
        }
        wheel({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}, GET_WHEEL_DELTA_WPARAM(wparam), message == WM_MOUSEHWHEEL);
        return 0;
    case WM_KEYUP: case WM_SYSKEYUP: {
        const auto slot = keySlot(wparam, lparam);
        const auto pressed = input_.releaseKey(slot);
        if (terminal() && pressed.key != GHOSTTY_KEY_UNIDENTIFIED)
            terminal()->key(pressed.key, pressed.mods, GHOSTTY_KEY_ACTION_RELEASE, {}, pressed.codepoint, 1, pressed.win32);
        break;
    }
    case WM_CHAR: case WM_SYSCHAR: {
        if (headerFocus_ != HeaderFocus::None || copying_ || !hints_.empty()) return 0;
        auto character = static_cast<wchar_t>(wparam);
        if (character < L' ' || character == 0x7f) return 0;
        const auto scan = keyScan(lparam);
        auto repeat = std::max<unsigned>(1, LOWORD(lparam));
        wchar_t text[2]{};
        const auto length = input_.decodeCharacter(character, scan, repeat, text);
        if (!length) return 0;
        const auto& textKey = input_.textKeyState();
        if (textKey.slot && (!scan || scan == *textKey.slot)) {
            auto win32 = textKey.win32;
            win32.has_unicode_char = true;
            win32.unicode_char = text[0];
            sendKey(*textKey.slot, textKey.physical, textKey.mods, textKey.action,
                    textKey.base, narrow({text, length}), repeat, win32);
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
        input_.beginIme(terminal() ? terminal()->id() : 0);
        updateIme();
        break;
    case WM_IME_ENDCOMPOSITION: input_.endIme(); break;
    case WM_IME_COMPOSITION:
        updateIme();
        if (lparam & GCS_RESULTSTR) {
            const ImeContext ime{window_, terminal() && terminal()->id() == input_.imeSession()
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
