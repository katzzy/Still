#include "graphics.h"
#include "accessibility.h"
#include "resource.h"

#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <imm.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cwctype>
#include <functional>
#include <memory>
#include <utility>
#ifdef STILL_WINDOW_TESTS
#include <cstdio>
#include <cstring>
#include <filesystem>

struct GraphicsTestAccess {
    static size_t paintedRows(const Graphics& graphics) { return graphics.paintedRows_; }
    static auto atlas(const Graphics& graphics) { return graphics.textAtlas_.counters(); }
    static auto atlasPages(const Graphics& graphics) { return graphics.textAtlas_.pageCount(); }
    static void directText(Graphics& graphics, bool value) { graphics.forceDirectText_ = value; }
    static size_t surfaces(const Graphics& graphics) { return graphics.paneSurfaces_.size(); }
    static bool retained(const Graphics& graphics, UINT_PTR session) {
        const auto pane = graphics.paneSurfaces_.find(session);
        return pane != graphics.paneSurfaces_.end() && pane->second.bitmap;
    }
    static bool lru(Graphics& graphics) {
        Cell hot{L"A"}, cold{L"B"};
        const auto hotLayout = graphics.glyph(hot), coldLayout = graphics.glyph(cold);
        if (!hotLayout || !coldLayout) return false;
        for (wchar_t character = 0x4e00; character < 0x6000; ++character) {
            Cell cell{std::wstring(1, character)};
            if (!graphics.glyph(cell) || graphics.glyph(hot).Get() != hotLayout.Get()) return false;
        }
        return graphics.glyphs_.size() == 4096 && graphics.glyphIndex_.size() == graphics.glyphs_.size() &&
               graphics.glyph(cold).Get() != coldLayout.Get();
    }
    static std::vector<uint32_t> readFrame(Graphics& graphics) {
        if (FAILED(graphics.context_->EndDraw())) return {};
        Microsoft::WRL::ComPtr<ID3D11Texture2D> buffer, staging;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3dContext;
        if (FAILED(graphics.swap_->GetBuffer(0, IID_PPV_ARGS(&buffer)))) return {};
        graphics.d3d_->GetImmediateContext(&d3dContext);
        D3D11_TEXTURE2D_DESC description{};
        buffer->GetDesc(&description);
        description.Usage = D3D11_USAGE_STAGING;
        description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        description.BindFlags = description.MiscFlags = 0;
        if (FAILED(graphics.d3d_->CreateTexture2D(&description, nullptr, &staging))) return {};
        std::vector<uint32_t> pixels(static_cast<size_t>(description.Width) * description.Height);
        d3dContext->CopyResource(staging.Get(), buffer.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(d3dContext->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return {};
        for (UINT row = 0; row < description.Height; ++row)
            std::memcpy(pixels.data() + static_cast<size_t>(row) * description.Width,
                        static_cast<const char*>(mapped.pData) + static_cast<size_t>(row) * mapped.RowPitch,
                        static_cast<size_t>(description.Width) * sizeof(uint32_t));
        d3dContext->Unmap(staging.Get(), 0);
        return pixels;
    }
};

struct TerminalTestAccess {
    static void output(Terminal& terminal, std::string_view bytes) {
        terminal.consumeOutput(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
    }
    static void stallShutdown(Terminal& terminal) { terminal.stallShutdown_ = true; }
    static auto requestedSize(Terminal& terminal) {
        std::lock_guard lock(terminal.terminalMutex_);
        return terminal.desiredSize_;
    }
};
#endif

namespace {
constexpr wchar_t ClassName[] = L"StillTerminal.Window";
constexpr UINT_PTR FrameTimer = 1, BlinkTimer = 2, ReapTimer = 3, StartupTimer = 4;
constexpr UINT_PTR SearchTimer = 5, TextBlinkTimer = 6;
constexpr UINT_PTR FrameDeadlineTimer = 7;
constexpr INT_PTR SearchInput = 101, SearchNext = 102, SearchClose = 103;
constexpr UINT ShellChosen = WM_APP + 10;
constexpr WPARAM AddGitBash = static_cast<WPARAM>(-1);
constexpr Shell BuiltinShells[] = {Shell::Bash, Shell::Cmd, Shell::PowerShell};
constexpr size_t ClipboardTextLimit = 2 * 1024 * 1024;
constexpr int CaptionHit[] = {HTMINBUTTON, HTMAXBUTTON, HTCLOSE};
HINSTANCE instance;
int windows = 0;
int closingWindows = 0;
bool timerFallback = false;
UINT_PTR nextSession = 0;
bool firstFrame = false;

D2D1_RECT_F bounds(RECT rect) {
    return {static_cast<float>(rect.left), static_cast<float>(rect.top),
            static_cast<float>(rect.right), static_cast<float>(rect.bottom)};
}

RECT sizeRect(int x, int y, int width, int height) {
    return {x, y, x + std::max(0, width), y + std::max(0, height)};
}

struct Pane {
    std::unique_ptr<Terminal> terminal;
    std::unique_ptr<Pane> first, second;
    RECT area{}, divider{};
    bool stacked = false;
    double ratio = 0.5;
};

struct Tab {
    std::unique_ptr<Pane> root;
    Pane* focus = nullptr;
    RECT hit{}, close{};
    UINT_PTR id = 0;
    bool attention = false;
};

Pane* paneAt(Pane& pane, POINT point) {
    if (!PtInRect(&pane.area, point)) return nullptr;
    if (pane.terminal || PtInRect(&pane.divider, point)) return &pane;
    if (auto* first = paneAt(*pane.first, point)) return first;
    return paneAt(*pane.second, point);
}

template <typename Visit>
void visitLeaves(Pane& pane, const Visit& visit) {
    if (pane.terminal) visit(pane);
    else {
        visitLeaves(*pane.first, visit);
        visitLeaves(*pane.second, visit);
    }
}

class Window;
void openWindow(std::wstring directory = {});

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

enum class ShortcutAction {
    NextTab, PreviousTab, NextPane, PreviousPane, NewTab, NewWindow, Close, SplitRight, SplitDown,
    Search, Copy, Paste, OpenConfig, ShellMenu, ZoomIn, ZoomOut, ResetZoom, ScrollUp, ScrollDown,
};

constexpr const wchar_t* shortcutNames[] = {
    L"next-tab", L"previous-tab", L"next-pane", L"previous-pane", L"new-tab", L"new-window", L"close",
    L"split-right", L"split-down", L"search", L"copy", L"paste", L"open-config", L"shell-menu",
    L"zoom-in", L"zoom-out", L"reset-zoom", L"scroll-up", L"scroll-down",
};
static_assert(std::size(shortcutNames) == static_cast<size_t>(ShortcutAction::ScrollDown) + 1);

constexpr GhosttyMods ShortcutModifiers = GHOSTTY_MODS_ALT | GHOSTTY_MODS_CTRL |
    GHOSTTY_MODS_SHIFT | GHOSTTY_MODS_SUPER;

struct ShortcutBinding {
    ShortcutAction action;
    WPARAM key = 0;
    GhosttyMods mods = 0;
};

std::vector<ShortcutBinding> readBindings(const Settings& settings) {
    const std::pair<const wchar_t*, WPARAM> namedKeys[] = {
        {L"Tab", VK_TAB}, {L"PageUp", VK_PRIOR}, {L"PageDown", VK_NEXT}, {L"Up", VK_UP},
        {L"Down", VK_DOWN}, {L"Left", VK_LEFT}, {L"Right", VK_RIGHT}, {L"Enter", VK_RETURN},
        {L"Esc", VK_ESCAPE}, {L"Insert", VK_INSERT}, {L"Delete", VK_DELETE}, {L"Home", VK_HOME},
        {L"End", VK_END}, {L"Backspace", VK_BACK}, {L"Space", VK_SPACE}, {L",", VK_OEM_COMMA},
        {L"[", VK_OEM_4}, {L"]", VK_OEM_6}, {L"=", VK_OEM_PLUS}, {L"-", VK_OEM_MINUS},
    };
    std::vector<ShortcutBinding> bindings;
    for (const auto& [name, configured] : settings) {
        const auto action = std::find_if(std::begin(shortcutNames), std::end(shortcutNames),
            [&](const wchar_t* option) { return _wcsicmp(name.c_str(), option) == 0; });
        if (action == std::end(shortcutNames)) continue;
        ShortcutBinding binding{static_cast<ShortcutAction>(action - std::begin(shortcutNames))};
        if (_wcsicmp(configured.c_str(), L"none") == 0) {
            bindings.push_back(binding);
            continue;
        }
        auto chord = configured;
        std::transform(chord.begin(), chord.end(), chord.begin(), [](wchar_t c) { return std::towupper(c); });
        bool valid = true;
        for (auto plus = chord.find(L'+'); plus != chord.npos; plus = chord.find(L'+')) {
            const auto modifier = chord.substr(0, plus);
            if (modifier == L"CTRL") binding.mods |= GHOSTTY_MODS_CTRL;
            else if (modifier == L"SHIFT") binding.mods |= GHOSTTY_MODS_SHIFT;
            else if (modifier == L"ALT") binding.mods |= GHOSTTY_MODS_ALT;
            else { valid = false; break; }
            chord.erase(0, plus + 1);
        }
        if (!valid) continue;
        if (chord.size() == 1 && ((chord[0] >= L'A' && chord[0] <= L'Z') ||
                                 (chord[0] >= L'0' && chord[0] <= L'9'))) binding.key = chord[0];
        for (const auto& [label, key] : namedKeys)
            if (_wcsicmp(chord.c_str(), label) == 0) binding.key = key;
        if (chord.size() >= 2 && chord.size() <= 3 && chord.front() == L'F' &&
            chord.find_first_not_of(L"0123456789", 1) == chord.npos) {
            const auto function = std::wcstol(chord.c_str() + 1, nullptr, 10);
            if (function >= 1 && function <= 24) binding.key = VK_F1 + function - 1;
        }
        if (binding.key && (binding.mods || (binding.key >= VK_F1 && binding.key <= VK_F24)))
            bindings.push_back(binding);
    }
    return bindings;
}

std::optional<ShortcutAction> shortcutFor(ShortcutStyle style, WPARAM key, GhosttyMods mods) {
    constexpr GhosttyMods alt = GHOSTTY_MODS_ALT, ctrl = GHOSTTY_MODS_CTRL, shift = GHOSTTY_MODS_SHIFT;
    if (style == ShortcutStyle::Mac && (mods & GHOSTTY_MODS_ALT_SIDE)) return std::nullopt;
    mods &= ShortcutModifiers;
    if (style != ShortcutStyle::Tui && mods == shift) {
        if (key == VK_PRIOR) return ShortcutAction::ScrollUp;
        if (key == VK_NEXT) return ShortcutAction::ScrollDown;
    }

    const auto primary = style == ShortcutStyle::Mac ? alt : ctrl;
    if (mods == primary && key == VK_OEM_COMMA) return ShortcutAction::OpenConfig;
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

uint32_t blend(uint32_t base, uint32_t ink, unsigned amount) {
    uint32_t color = 0;
    for (unsigned shift : {0u, 8u, 16u}) {
        auto first = (base >> shift) & 255u;
        auto second = (ink >> shift) & 255u;
        color |= ((first * (100 - amount) + second * amount) / 100) << shift;
    }
    return color;
}

COLORREF winColor(uint32_t color) {
    return RGB(color >> 16, color >> 8, color);
}

bool highContrastEnabled() {
    HIGHCONTRASTW contrast{sizeof(contrast)};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
           (contrast.dwFlags & HCF_HIGHCONTRASTON);
}

struct ShellPopup {
    struct Item {
        std::wstring label;
        WPARAM command;
    };

    ShellPopup(UINT dpi, const Config& config) : dpi(dpi),
        surface(winColor(blend(config.background, config.foreground, 5))),
        highlight(winColor(blend(config.background, config.foreground, 14))),
        text(winColor(config.foreground)), edge(winColor(blend(config.background, config.foreground, 20))),
        highlightedText(text) {
        if (highContrastEnabled()) {
            surface = GetSysColor(COLOR_MENU);
            highlight = GetSysColor(COLOR_HIGHLIGHT);
            text = edge = GetSysColor(COLOR_MENUTEXT);
            highlightedText = GetSysColor(COLOR_HIGHLIGHTTEXT);
        }
        LOGFONTW font{};
        font.lfHeight = -scale(13);
        font.lfWeight = FW_NORMAL;
        wcscpy_s(font.lfFaceName, L"Segoe UI");
        regular = CreateFontIndirectW(&font);
        brush = CreateSolidBrush(surface);
    }

    ~ShellPopup() {
        if (window) DestroyWindow(window);
        if (brush) DeleteObject(brush);
        if (regular) DeleteObject(regular);
    }

    void append(std::wstring label, WPARAM command, bool isDefault = false) {
        if (isDefault) defaultIndex = static_cast<int>(items.size());
        items.push_back({std::move(label), command});
    }

    int scale(int dip) const { return MulDiv(dip, dpi, 96); }

    int width(HWND parent) const {
        LONG content = 0;
        if (const auto dc = GetDC(parent)) {
            const auto previous = SelectObject(dc, regular);
            for (const auto& item : items) {
                SIZE size{};
                if (GetTextExtentPoint32W(dc, item.label.c_str(), static_cast<int>(item.label.size()), &size))
                    content = std::max(content, size.cx);
            }
            SelectObject(dc, previous);
            ReleaseDC(parent, dc);
        }
        return std::clamp(static_cast<int>(content) + scale(32), scale(166), scale(340));
    }

    void paintFrame(HDC dc, RECT area) const {
        FillRect(dc, &area, brush);
        const auto border = reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH));
        const auto previous = SetDCBrushColor(dc, edge);
        FrameRect(dc, &area, border);
        SetDCBrushColor(dc, previous);
    }

    void draw(const DRAWITEMSTRUCT& draw) const {
        if (draw.itemID >= items.size()) return;
        const auto& label = items[draw.itemID].label;
        const bool selected = (draw.itemState & ODS_SELECTED) != 0;
        const auto dc = draw.hDC;
        RECT row = draw.rcItem;
        FillRect(dc, &row, brush);
        const int saved = SaveDC(dc);
        if (!saved) return;
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(NULL_PEN));
        const auto colorBrush = reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH));
        if (draw.itemID == dividerIndex) {
            const RECT divider{row.left + scale(8), row.top, row.right - scale(8), row.top + 1};
            SetDCBrushColor(dc, edge);
            FillRect(dc, &divider, colorBrush);
        }
        if (selected) {
            SetDCBrushColor(dc, highlight);
            const int radius = scale(8);
            RoundRect(dc, row.left + scale(3), row.top + scale(1), row.right - scale(3), row.bottom - scale(1),
                      radius, radius);
        }
        row.left += scale(14);
        row.right -= scale(10);
        SelectObject(dc, regular);
        SetTextColor(dc, selected ? highlightedText : text);
        SetBkMode(dc, TRANSPARENT);
        DrawTextW(dc, label.c_str(), static_cast<int>(label.size()), &row,
                  DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        RestoreDC(dc, saved);
    }

    bool show(HWND parent, POINT anchor);
    void close(bool restoreFocus);
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK listProcedure(HWND list, UINT message, WPARAM wparam, LPARAM lparam,
                                          UINT_PTR id, DWORD_PTR data);

    HWND owner{}, window{}, list{};
    UINT dpi;
    COLORREF surface, highlight, text, edge, highlightedText;
    HBRUSH brush{};
    HFONT regular{};
    int defaultIndex = -1;
    size_t dividerIndex = SIZE_MAX;
    std::vector<Item> items;
};

bool ShellPopup::show(HWND parent, POINT anchor) {
    if (!brush || !regular || items.empty()) return false;
    constexpr wchar_t name[] = L"StillTerminal.ShellPicker";
    WNDCLASSEXW type{sizeof(type)};
    type.lpfnWndProc = procedure;
    type.cbWndExtra = sizeof(LONG_PTR);
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.lpszClassName = name;
    if (!RegisterClassExW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    MONITORINFO monitor{sizeof(monitor)};
    if (!GetMonitorInfoW(MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST), &monitor)) return false;
    const auto& work = monitor.rcWork;
    const int row = scale(28), inset = scale(4);
    const int visible = std::clamp<int>((work.bottom - work.top - 2 * inset) / row, 1,
                                        static_cast<int>(items.size()));
    const bool scroll = visible < static_cast<int>(items.size());
    const int height = visible * row + 2 * inset;
    const int widthPx = std::min<int>(width(parent) + (scroll ? GetSystemMetricsForDpi(SM_CXVSCROLL, dpi) : 0),
                                      work.right - work.left);
    anchor.x = std::clamp<LONG>(anchor.x, work.left, work.right - widthPx);
    if (anchor.y + height > work.bottom) anchor.y -= height + scale(32);
    anchor.y = std::clamp<LONG>(anchor.y, work.top, std::max(work.top, work.bottom - height));
    owner = parent;
    window = CreateWindowExW(WS_EX_TOOLWINDOW, name, L"Choose Shell", WS_POPUP | WS_CLIPCHILDREN,
                             anchor.x, anchor.y, widthPx, height, parent, nullptr, instance, this);
    if (!window) return false;
    const DWORD style = WS_CHILD | WS_VISIBLE | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT |
                        (scroll ? WS_VSCROLL : 0);
    list = CreateWindowExW(0, L"LISTBOX", L"Shell", style, inset, inset, widthPx - 2 * inset,
                           height - 2 * inset, window, nullptr, instance, nullptr);
    if (!list || !SetWindowSubclass(list, listProcedure, 1, reinterpret_cast<DWORD_PTR>(this))) {
        DestroyWindow(window);
        return false;
    }
    SendMessageW(list, WM_SETFONT, reinterpret_cast<WPARAM>(regular), FALSE);
    SendMessageW(list, LB_SETITEMHEIGHT, 0, row);
    for (const auto& item : items) {
        if (SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item.label.c_str())) < 0) {
            DestroyWindow(window);
            return false;
        }
    }
    ShowWindow(window, SW_SHOW);
    SetFocus(list);
    return true;
}

void ShellPopup::close(bool restoreFocus) {
    if (window) DestroyWindow(window);
    if (restoreFocus && IsWindowVisible(owner)) SetFocus(owner);
}

LRESULT CALLBACK ShellPopup::procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, 0, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* popup = reinterpret_cast<ShellPopup*>(GetWindowLongPtrW(window, 0));
    if (!popup) return DefWindowProcW(window, message, wparam, lparam);
    switch (message) {
    case WM_ACTIVATE:
        if (LOWORD(wparam) == WA_INACTIVE) PostMessageW(window, WM_CLOSE, 0, 0);
        break;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(window, &paint);
        RECT area{};
        GetClientRect(window, &area);
        popup->paintFrame(dc, area);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_CTLCOLORLISTBOX: return reinterpret_cast<LRESULT>(popup->brush);
    case WM_DRAWITEM:
        popup->draw(*reinterpret_cast<const DRAWITEMSTRUCT*>(lparam));
        return TRUE;
    case WM_NCDESTROY:
        popup->window = popup->list = nullptr;
        SetWindowLongPtrW(window, 0, 0);
        break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

LRESULT CALLBACK ShellPopup::listProcedure(HWND list, UINT message, WPARAM wparam, LPARAM lparam,
                                           UINT_PTR id, DWORD_PTR data) {
    auto& popup = *reinterpret_cast<ShellPopup*>(data);
    if (message == WM_NCDESTROY) RemoveWindowSubclass(list, listProcedure, id);
    if (message == WM_KEYDOWN && wparam == VK_ESCAPE) {
        popup.close(true);
        return 0;
    }
    if (message == WM_MOUSEMOVE || message == WM_LBUTTONUP) {
        const auto hit = SendMessageW(list, LB_ITEMFROMPOINT, 0, lparam);
        if (!HIWORD(hit)) {
            const auto index = LOWORD(hit);
            if (index != SendMessageW(list, LB_GETCURSEL, 0, 0)) SendMessageW(list, LB_SETCURSEL, index, 0);
        }
        if (message == WM_LBUTTONUP && HIWORD(hit)) return DefSubclassProc(list, message, wparam, lparam);
    } else if (message != WM_KEYDOWN || wparam != VK_RETURN) {
        return DefSubclassProc(list, message, wparam, lparam);
    }
    if (message == WM_MOUSEMOVE) return DefSubclassProc(list, message, wparam, lparam);
    auto selected = SendMessageW(list, LB_GETCURSEL, 0, 0);
    if (selected == LB_ERR) selected = std::max(0, popup.defaultIndex);
    const auto owner = popup.owner;
    const auto command = popup.items[selected].command;
    popup.close(true);
    PostMessageW(owner, ShellChosen, command, 0);
    return 0;
}

const wchar_t* recoveryLabel(RecoveryAction action) {
    switch (action) {
    case RecoveryAction::LocateBash: return L"Locate Git Bash…";
    case RecoveryAction::ChooseFolder: return L"Choose Folder…";
    case RecoveryAction::Restart: return L"Restart Shell";
    }
    return L"Restart Shell";
}

std::wstring chooseFolder(HWND owner) {
    struct Apartment {
        const HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
    } apartment;
    const auto pick = [&](std::wstring& folder) -> HRESULT {
        if (FAILED(apartment.result)) return apartment.result;
        Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
        HRESULT result = CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
        if (FAILED(result)) return result;
        if (FAILED(result = dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
                                               FOS_NOCHANGEDIR))) return result;
        if (FAILED(result = dialog->SetTitle(L"Choose a starting folder"))) return result;
        if (FAILED(result = dialog->Show(owner))) return result;
        Microsoft::WRL::ComPtr<IShellItem> item;
        if (FAILED(result = dialog->GetResult(&item))) return result;
        PWSTR path = nullptr;
        if (FAILED(result = item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return result;
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> selected(path, CoTaskMemFree);
        folder = selected.get();
        return S_OK;
    };
    std::wstring folder;
    const auto result = pick(folder);
    if (FAILED(result) && result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
        MessageBoxW(owner, L"Could not open the folder picker.", L"Still Terminal", MB_OK | MB_ICONERROR);
    return folder;
}

class Window {
public:
    explicit Window(std::wstring directory) : config_(readConfig()), bindings_(readBindings(config_.shortcuts)),
        points_(config_.points),
        initialDirectory_(std::move(directory)) {
        tabs_.reserve(32);
        retired_.reserve(32);
    }
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    static BOOL CALLBACK maintainTimers(HWND window, LPARAM fallback);
    bool pretranslate(const MSG& message);

private:
#ifdef STILL_WINDOW_TESTS
    friend int runWindowTests(bool);
#endif
    int scale(int dip) const { return MulDiv(dip, dpi_, 96); }
    int padding() const { return scale(config_.padding); }
    int header() const { return scale(34); }
    Pane* focus() { return tabs_.empty() ? nullptr : tabs_[active_].focus; }
    Terminal* terminal() { auto* pane = focus(); return pane ? pane->terminal.get() : nullptr; }
    std::unique_ptr<Terminal> newTerminal(std::wstring directory, Shell shell, const LaunchProfile* profile = nullptr);
    std::unique_ptr<Pane> pane(std::wstring directory, Shell shell, const LaunchProfile* profile = nullptr);
    void beginSessionSwitch();
    void finishSessionSwitch();
    void newTab(std::wstring directory = {}, std::optional<Shell> shell = std::nullopt,
                const LaunchProfile* profile = nullptr);
    void openShellMenu();
    void populateShellMenu(ShellPopup& popup, bool hasBash) const;
    void selectTab(size_t index);
    void closeTab(size_t index);
    void split(bool stacked);
    void closePane();
    void retire(std::unique_ptr<Pane> pane);
    void cyclePane(int direction);
    void focusPane(Pane* pane);
    void layout();
    void layoutPane(Pane& pane, RECT area);
    void redraw() { InvalidateRect(window_, nullptr, FALSE); }
    void paint(HDC dc);
    void paintPane(Pane& pane, const Pane* backgroundPane, const Frame* backgroundFrame);
    RECT recoveryButtonRect(const Pane& pane) const;
    int captionAt(POINT point) const;
    void click(POINT point, GhosttyMouseButton button, bool doubleClick);
    void move(POINT point);
    void release(POINT point, GhosttyMouseButton button);
    void releaseAppButton(POINT point, GhosttyMouseButton button);
    POINT contentPoint(const Pane& pane, POINT point) const;
    void cancelDrag();
    void wheel(POINT point, int delta, bool horizontal = false);
    void updateIme();
    void insertText(std::wstring_view text);
    void sendKey(size_t slot, GhosttyKey key, GhosttyMods mods, GhosttyKeyAction action,
                 uint32_t codepoint, std::string_view text = {});
    void releaseKeys();
    void copy();
    void paste();
    bool locateBash();
    void retry(std::wstring directory = {});
    void recover();
    void readAccessibility(AccessibilitySnapshot& snapshot);
    void toggleSearch(bool show);
    void search(bool reverse);
    void resetSearch();
    void showSearchResult(std::optional<std::wstring> result);
    bool searching() const { return searchInput_ && IsWindowVisible(searchInput_); }
    bool shortcut(WPARAM key, GhosttyMods mods, HWND source = nullptr, bool repeat = false);
    void openConfig();
    void zoomFont(int delta);
    LRESULT handle(UINT message, WPARAM wparam, LPARAM lparam);

    HWND window_{}, searchInput_{}, searchNext_{}, searchClose_{};
    Config config_;
    std::vector<ShortcutBinding> bindings_;
    Graphics graphics_;
    float points_;
    std::wstring initialDirectory_;
    std::vector<Tab> tabs_;
    std::vector<std::unique_ptr<Terminal>> retired_;
    AccessibleWindow accessibility_ = std::make_shared<AccessibleState>();
    size_t active_ = 0;
    size_t tabOffset_ = 0;
    size_t tabDrag_ = SIZE_MAX;
    POINT dragStart_{}, hover_{-1, -1};
    Pane* dividerDrag_ = nullptr;
    Pane* pointerPane_ = nullptr;
    GhosttyMouseButton pointerButton_ = GHOSTTY_MOUSE_BUTTON_UNKNOWN;
    bool selectionDrag_ = false, selectionStarted_ = false;
    bool blink_ = true, framePending_ = false, activated_ = false, graphicsReady_ = false;
    bool textBlink_ = true, hasBlinkingText_ = false;
    bool draggingTab_ = false, destroyed_ = false, counted_ = false;
    bool sizingWindow_ = false;
    bool reapFallback_ = false, shutdownWarning_ = false;
    ULONGLONG frameFallbackAt_ = 0;
    std::bitset<256> shortcutKeys_;
    bool imeComposing_ = false;
    UINT_PTR imeSession_ = 0;
    wchar_t highSurrogate_ = 0;
    unsigned surrogateScan_ = 0;
    UINT dpi_ = 96;
    int wheelDelta_ = 0, graphicsFailures_ = 0;
    UINT frameDelay_ = 0;
    UINT_PTR wheelTarget_ = 0;
    bool wheelHorizontal_ = false;
    GhosttyMods wheelMods_ = 0;
    int zoomWheelDelta_ = 0;
    std::bitset<8> pointerButtons_;
    RECT plus_{}, shellMenu_{}, tabPrevious_{}, tabNext_{};
    std::unique_ptr<ShellPopup> shellPopup_;
    RECT caption_[3]{};
    int captionHot_ = -1, captionPressed_ = -1;
    std::wstring searchStatus_;
    GhosttyKey textPhysical_ = GHOSTTY_KEY_UNIDENTIFIED;
    GhosttyKeyAction textAction_ = GHOSTTY_KEY_ACTION_PRESS;
    GhosttyMods textMods_ = 0;
    uint32_t textBase_ = 0;
    struct PressedKey {
        GhosttyKey key = GHOSTTY_KEY_UNIDENTIFIED;
        GhosttyMods mods = 0;
        uint32_t codepoint = 0;
    };
    std::array<PressedKey, 768> pressedKeys_{};
    std::optional<size_t> pendingTextKey_;
    wchar_t benchmarkKey_ = L'a';
    bool benchmarkPending_ = false;
};

std::unique_ptr<Terminal> Window::newTerminal(std::wstring directory, Shell shell, const LaunchProfile* profile) {
    if (!profile && shell == Shell::Bash && !benchmarkEnabled() && shellPath(shell, config_).empty())
        shell = Shell::PowerShell;
    return std::make_unique<Terminal>(window_, ++nextSession, config_, std::move(directory), shell, profile);
}

std::unique_ptr<Pane> Window::pane(std::wstring directory, Shell shell, const LaunchProfile* profile) {
    auto result = std::make_unique<Pane>();
    result->terminal = newTerminal(std::move(directory), shell, profile);
    return result;
}

void Window::beginSessionSwitch() {
    cancelDrag();
    resetSearch();
    releaseKeys();
    if (terminal()) terminal()->focus(false);
}

void Window::finishSessionSwitch() {
    if (terminal()) terminal()->focus(activated_ && GetFocus() == window_);
    if (activated_ && !tabs_.empty()) tabs_[active_].attention = false;
    blink_ = true;
    if (searching()) search(false);
    redraw();
}

void Window::newTab(std::wstring directory, std::optional<Shell> shell, const LaunchProfile* profile) {
    if (!Terminal::hasCapacity()) { MessageBeep(MB_ICONWARNING); return; }
    if (!shell && !profile && benchmarkEnabled()) shell = Shell::Bash;
    if (!shell && !profile && !config_.defaultProfile.empty()) {
        const auto found = std::find_if(config_.profiles.begin(), config_.profiles.end(), [&](const LaunchProfile& item) {
            return _wcsicmp(item.name.c_str(), config_.defaultProfile.c_str()) == 0;
        });
        if (found != config_.profiles.end()) profile = &*found;
    }
    if (directory.empty() && profile) directory = profile->directory;
    if (directory.empty()) directory = terminal() ? terminal()->directory() : config_.directory;
    auto root = pane(std::move(directory), shell.value_or(config_.shell), profile);
    auto* leaf = root.get();
    const auto id = leaf->terminal->id();
    beginSessionSwitch();
    tabs_.push_back({std::move(root), leaf, {}, {}, id});
    active_ = tabs_.size() - 1;
    tabOffset_ = std::min(tabOffset_, active_);
    layout();
    leaf->terminal->start();
    finishSessionSwitch();
}

void Window::openShellMenu() {
    if (shellPopup_ && shellPopup_->window) {
        shellPopup_->close(true);
        return;
    }
    auto popup = std::make_unique<ShellPopup>(dpi_, config_);
    populateShellMenu(*popup, !shellPath(Shell::Bash, config_).empty());
    POINT anchor{plus_.left, shellMenu_.bottom + scale(3)};
    ClientToScreen(window_, &anchor);
    if (popup->show(window_, anchor)) shellPopup_ = std::move(popup);
}

void Window::populateShellMenu(ShellPopup& popup, bool hasBash) const {
    const auto defaultShell = config_.shell == Shell::Bash && !hasBash ? Shell::PowerShell : config_.shell;
    for (size_t i = 0; i < std::size(BuiltinShells); ++i) {
        const auto shell = BuiltinShells[i];
        if (shell != Shell::Bash || hasBash)
            popup.append(shellName(shell), i, config_.defaultProfile.empty() && shell == defaultShell);
    }
    popup.dividerIndex = popup.items.size();
    for (size_t i = 0; i < config_.profiles.size(); ++i) {
        const auto& profile = config_.profiles[i];
        popup.append(profile.name, i + std::size(BuiltinShells),
                     _wcsicmp(profile.name.c_str(), config_.defaultProfile.c_str()) == 0);
    }
    if (!hasBash) popup.append(L"Add Git Bash…", AddGitBash);
}

void Window::selectTab(size_t index) {
    if (index >= tabs_.size() || index == active_) return;
    beginSessionSwitch();
    active_ = index;
    layout();
    finishSessionSwitch();
}

void Window::retire(std::unique_ptr<Pane> item) {
    const bool wasEmpty = retired_.empty();
    visitLeaves(*item, [&](Pane& node) {
        node.terminal->stop();
        retired_.push_back(std::move(node.terminal));
    });
    if (wasEmpty) {
        reapFallback_ = !SetTimer(window_, ReapTimer, 40, nullptr);
        timerFallback |= reapFallback_;
    }
}

void Window::closeTab(size_t index) {
    if (index >= tabs_.size()) return;
    if (tabs_.size() == 1) {
        SendMessageW(window_, WM_CLOSE, 0, 0);
        return;
    }
    const bool closingActive = index == active_;
    if (closingActive) beginSessionSwitch();
    else cancelDrag();
    retire(std::move(tabs_[index].root));
    tabs_.erase(tabs_.begin() + index);
    if (active_ > index || active_ == tabs_.size()) --active_;
    layout();
    if (closingActive) finishSessionSwitch();
    else redraw();
}

void Window::split(bool stacked) {
    if (!Terminal::hasCapacity()) { MessageBeep(MB_ICONWARNING); return; }
    auto* leaf = focus();
    if (!leaf || leaf->area.right - leaf->area.left < scale(stacked ? 110 : 210) ||
        leaf->area.bottom - leaf->area.top < scale(stacked ? 140 : 65)) return;
    auto& current = *leaf->terminal;
    auto second = pane(current.profile() ? current.retryDirectory() : current.directory(),
                       current.shell(), current.profile());
    auto first = std::make_unique<Pane>();
    beginSessionSwitch();
    leaf->first = std::move(first);
    leaf->first->terminal = std::move(leaf->terminal);
    leaf->second = std::move(second);
    leaf->stacked = stacked;
    leaf->ratio = 0.5;
    tabs_[active_].focus = leaf->second.get();
    layout();
    terminal()->start();
    finishSessionSwitch();
}

void Window::closePane() {
    auto* leaf = focus();
    if (!leaf) return;
    auto& tab = tabs_[active_];
    if (tab.root.get() == leaf) { closeTab(active_); return; }
    beginSessionSwitch();
    auto remove = [&](auto&& visit, std::unique_ptr<Pane>& node) -> bool {
        if (node->terminal) return false;
        if (node->first.get() == leaf || node->second.get() == leaf) {
            auto branch = std::move(node);
            bool left = branch->first.get() == leaf;
            node = left ? std::move(branch->second) : std::move(branch->first);
            retire(left ? std::move(branch->first) : std::move(branch->second));
            auto* replacement = node.get();
            while (!replacement->terminal) replacement = replacement->first.get();
            tab.focus = replacement;
            return true;
        }
        return visit(visit, node->first) || visit(visit, node->second);
    };
    remove(remove, tab.root);
    layout();
    finishSessionSwitch();
}

void Window::focusPane(Pane* pane) {
    if (!pane || pane == focus()) return;
    beginSessionSwitch();
    tabs_[active_].focus = pane;
    finishSessionSwitch();
}

void Window::cyclePane(int direction) {
    if (tabs_.empty()) return;
    std::vector<Pane*> panes;
    visitLeaves(*tabs_[active_].root, [&](Pane& pane) { panes.push_back(&pane); });
    size_t index = std::find(panes.begin(), panes.end(), focus()) - panes.begin();
    focusPane(panes[(index + panes.size() + (direction < 0 ? panes.size() - 1 : 1)) % panes.size()]);
}

void Window::layoutPane(Pane& pane, RECT area) {
    pane.area = area;
    int width = area.right - area.left, height = area.bottom - area.top;
    if (pane.terminal) {
        if (sizingWindow_ || width <= 0 || height <= 0) return;
        auto columns = std::clamp((width - 2 * padding()) / graphics_.cellWidth(), 1, 1000);
        auto rows = std::clamp((height - 2 * padding()) / graphics_.cellHeight(), 1, 1000);
        pane.terminal->resize(static_cast<uint16_t>(columns), static_cast<uint16_t>(rows),
                              graphics_.cellWidth(), graphics_.cellHeight());
        return;
    }
    int gap = scale(5);
    int extent = std::max(0, (pane.stacked ? height : width) - gap);
    int minimum = std::min(extent / 2, scale(54));
    int first = std::clamp(static_cast<int>(extent * pane.ratio), minimum, extent - minimum);
    if (pane.stacked) {
        pane.divider = sizeRect(area.left, area.top + first, width, gap);
        layoutPane(*pane.first, sizeRect(area.left, area.top, width, first));
        layoutPane(*pane.second, sizeRect(area.left, area.top + first + gap, width, extent - first));
    } else {
        pane.divider = sizeRect(area.left + first, area.top, gap, height);
        layoutPane(*pane.first, sizeRect(area.left, area.top, first, height));
        layoutPane(*pane.second, sizeRect(area.left + first + gap, area.top, extent - first, height));
    }
}

void Window::layout() {
    RECT client{};
    if (IsIconic(window_) || !GetClientRect(window_, &client) || IsRectEmpty(&client)) return;
    int buttonWidth = scale(41);
    int reserve = buttonWidth * 3;
    for (int i = 0; i < 3; ++i)
        caption_[i] = sizeRect(client.right - reserve + i * buttonWidth, 0, buttonWidth, header());
    const bool multipleTabs = tabs_.size() > 1;
    int end = std::max(scale(54), static_cast<int>(client.right) - reserve - scale(multipleTabs ? 72 : 24));
    int tabWidth = scale(140), button = scale(52), x = scale(9);
    const bool overflow = multipleTabs && static_cast<int>(tabs_.size()) * tabWidth > end - x - button;
    tabPrevious_ = tabNext_ = {};
    size_t capacity = tabs_.size();
    if (overflow) {
        tabPrevious_ = sizeRect(x, scale(4), scale(20), scale(26));
        x += scale(24);
        tabNext_ = sizeRect(end - button - scale(22), scale(4), scale(20), scale(26));
        capacity = static_cast<size_t>(std::max(1, (end - button - scale(22) - x) / scale(70)));
        capacity = std::min(capacity, tabs_.size());
        if (active_ < tabOffset_) tabOffset_ = active_;
        if (active_ >= tabOffset_ + capacity) tabOffset_ = active_ - capacity + 1;
        tabOffset_ = std::min(tabOffset_, tabs_.size() - capacity);
        tabWidth = std::clamp((end - button - scale(22) - x) / static_cast<int>(capacity), scale(45), tabWidth);
    } else {
        tabOffset_ = 0;
        if (tabs_.size() == 1) {
            const auto title = terminal()->title();
            const int content = std::max(graphics_.labelWidth(title), graphics_.labelWidth(shellName(terminal()->shell())));
            const int preferred = std::clamp(content + scale(40), scale(104), scale(200));
            tabWidth = std::clamp(end - x - button, scale(45), preferred);
        }
    }
    for (size_t i = 0; i < tabs_.size(); ++i) {
        auto& tab = tabs_[i];
        visitLeaves(*tab.root, [&](Pane& pane) { pane.terminal->setVisible(i == active_); });
        tab.hit = tab.close = {};
        if (i < tabOffset_ || i >= tabOffset_ + capacity) continue;
        tab.hit = sizeRect(x, scale(4), tabWidth - scale(3), scale(26));
        if (multipleTabs)
            tab.close = sizeRect(tab.hit.right - scale(25), tab.hit.top + scale(2), scale(22), scale(22));
        x += tabWidth;
    }
    plus_ = sizeRect(overflow ? end - button : x + scale(5), scale(4), scale(26), scale(26));
    shellMenu_ = sizeRect(plus_.right, plus_.top, scale(20), scale(26));
    bool searching = searchInput_ && IsWindowVisible(searchInput_);
    int top = header();
    if (searching) {
        int inputWidth = std::min(scale(260), std::max(scale(100), static_cast<int>(client.right) - scale(185)));
        MoveWindow(searchInput_, scale(12), top + scale(5), inputWidth, scale(25), TRUE);
        MoveWindow(searchNext_, scale(18) + inputWidth, top + scale(5), scale(60), scale(25), TRUE);
        MoveWindow(searchClose_, scale(82) + inputWidth, top + scale(5), scale(32), scale(25), TRUE);
        top += scale(36);
    }
    if (!tabs_.empty()) layoutPane(*tabs_[active_].root, sizeRect(0, top, client.right, client.bottom - top));
}

int Window::captionAt(POINT point) const {
    for (int i = 0; i < 3; ++i) if (PtInRect(&caption_[i], point)) return i;
    return -1;
}

RECT Window::recoveryButtonRect(const Pane& pane) const {
    if (!pane.terminal || !pane.terminal->finished()) return {};
    const LONG left = pane.area.left + scale(19);
    const LONG top = pane.area.top + scale(16) + scale(31);
    const RECT button{left, top, std::min(pane.area.right - scale(10), left + scale(153)),
                      std::min(pane.area.bottom, top + scale(28))};
    return IsRectEmpty(&button) ? RECT{} : button;
}

void Window::paintPane(Pane& pane, const Pane* backgroundPane, const Frame* backgroundFrame) {
    if (!pane.terminal) {
        paintPane(*pane.first, backgroundPane, backgroundFrame);
        paintPane(*pane.second, backgroundPane, backgroundFrame);
        graphics_.fill(bounds(pane.divider), blend(config_.background, config_.foreground,
                                                   PtInRect(&pane.divider, hover_) ? 30 : 13));
        return;
    }
    if (pane.terminal->valid()) {
        const auto& frame = &pane == backgroundPane ? *backgroundFrame : pane.terminal->frame();
        hasBlinkingText_ |= frame.hasBlinkingText;
        graphics_.terminal(pane.terminal->id(), frame, pane.area, padding(), &pane == focus() &&
                           activated_ && GetFocus() == window_, blink_, textBlink_);
        if (const auto delay = pane.terminal->frameDelay())
            frameDelay_ = frameDelay_ ? std::min(frameDelay_, delay) : delay;
    }
    if (const auto* warning = pane.terminal->warning(); warning && !pane.terminal->finished()) {
        auto area = bounds(pane.area);
        area.top = std::max(area.top, area.bottom - scale(28));
        graphics_.fill(area, config_.background);
        graphics_.label(warning, area, config_.foreground);
    }
    if (auto status = pane.terminal->status(); !status.empty()) {
        auto area = bounds(pane.area);
        float x = area.left + scale(19), y = area.top + scale(16);
        graphics_.label(status, {x, y, area.right - scale(12), y + scale(28)}, config_.foreground);
        const auto button = recoveryButtonRect(pane);
        if (!IsRectEmpty(&button)) {
            auto label = bounds(button);
            graphics_.round(label,
                            static_cast<float>(scale(5)), blend(config_.background, config_.foreground, 13));
            label.left += scale(9);
            label.right -= scale(2);
            if (label.left < label.right)
                graphics_.label(recoveryLabel(pane.terminal->recovery()), label, config_.foreground);
        }
    }
}

void Window::paint(HDC dc) {
    frameDelay_ = 0;
    RECT client{};
    GetClientRect(window_, &client);
    Pane* backgroundPane = tabs_.empty() ? nullptr : tabs_[active_].root.get();
    while (backgroundPane && !backgroundPane->terminal) backgroundPane = backgroundPane->first.get();
    const Frame* backgroundFrame = backgroundPane && backgroundPane->terminal->valid()
        ? &backgroundPane->terminal->frame() : nullptr;
    const auto background = backgroundFrame ? backgroundFrame->background : config_.background;
    const auto foreground = backgroundFrame ? backgroundFrame->foreground : config_.foreground;
    const auto muted = blend(background, foreground, 68);
    if (!graphicsReady_ || !graphics_.begin(client.right, client.bottom, background)) {
        HBRUSH brush = CreateSolidBrush(winColor(config_.background));
        FillRect(dc, &client, brush);
        DeleteObject(brush);
        if (++graphicsFailures_ < 3) SetTimer(window_, FrameTimer, 100, nullptr);
        else {
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(232, 234, 239));
            constexpr wchar_t error[] = L"Direct2D graphics could not start.";
            TextOutW(dc, scale(14), header() + scale(12), error, ARRAYSIZE(error) - 1);
        }
        return;
    }
    graphicsFailures_ = 0;
    const auto chromeEdge = blend(background, foreground, 14);
    const float corner = static_cast<float>(scale(6));
    for (size_t i = 0; i < tabs_.size(); ++i) {
        auto& tab = tabs_[i];
        if (IsRectEmpty(&tab.hit)) continue;
        const bool hovered = PtInRect(&tab.hit, hover_) != FALSE;
        const bool selected = i == active_;
        if (selected) {
            graphics_.round(bounds(tab.hit), corner, blend(background, foreground, 7));
            graphics_.roundOutline(bounds(tab.hit), corner, chromeEdge);
        } else if (hovered) {
            graphics_.round(bounds(tab.hit), corner, blend(background, foreground, 4));
        }
        auto rect = bounds(tab.hit);
        rect.left += scale(9);
        rect.right = IsRectEmpty(&tab.close) ? rect.right - scale(9) : static_cast<float>(tab.close.left);
        if (rect.right - rect.left >= scale(50)) {
            const float x = std::floor(rect.left + 0.5f) + 0.5f;
            const float y = std::floor((rect.top + rect.bottom) / 2.f) + 0.5f;
            const auto ink = selected ? blend(background, foreground, 82) : muted;
            graphics_.roundOutline({x, y - scale(5), x + scale(12), y + scale(5)},
                                   static_cast<float>(scale(2)), ink);
            graphics_.line(x + scale(3), y - scale(2), x + scale(5), y, ink);
            graphics_.line(x + scale(5), y, x + scale(3), y + scale(2), ink);
            graphics_.line(x + scale(7), y + scale(2), x + scale(9), y + scale(2), ink);
            rect.left += scale(19);
        }
        if (tab.attention) {
            const float y = (rect.top + rect.bottom) / 2;
            graphics_.round({rect.left, y - scale(3), rect.left + scale(6), y + scale(3)},
                            static_cast<float>(scale(3)), foreground);
            rect.left += scale(10);
        }
        graphics_.label(tab.focus->terminal->title(), rect, selected ? foreground : muted);
        if (!IsRectEmpty(&tab.close) && (hovered || selected)) {
            if (PtInRect(&tab.close, hover_))
                graphics_.round(bounds(tab.close), static_cast<float>(scale(4)),
                                blend(background, foreground, 22));
            float x = (tab.close.left + tab.close.right) / 2.f;
            float y = (tab.close.top + tab.close.bottom) / 2.f;
            float radius = static_cast<float>(scale(3));
            graphics_.line(x - radius, y - radius, x + radius, y + radius, muted);
            graphics_.line(x - radius, y + radius, x + radius, y - radius, muted);
        }
    }
    const bool plusHovered = PtInRect(&plus_, hover_) != FALSE;
    const bool menuHovered = PtInRect(&shellMenu_, hover_) != FALSE;
    if (plusHovered || menuHovered) {
        auto hover = bounds(plusHovered ? plus_ : shellMenu_);
        hover.left += 1;
        hover.top += 1;
        hover.right -= 1;
        hover.bottom -= 1;
        graphics_.round(hover, static_cast<float>(scale(4)), blend(background, foreground, 9));
    }
    const auto controls = bounds({plus_.left, plus_.top, shellMenu_.right, shellMenu_.bottom});
    graphics_.roundOutline(controls, corner, chromeEdge);
    const float divider = static_cast<float>(shellMenu_.left) + 0.5f;
    graphics_.line(divider, controls.top + scale(4), divider, controls.bottom - scale(4), chromeEdge);
    float px = (plus_.left + plus_.right) / 2.f, py = (plus_.top + plus_.bottom) / 2.f;
    float radius = static_cast<float>(scale(4));
    px = std::floor(px) + 0.5f;
    py = std::floor(py) + 0.5f;
    graphics_.line(px - radius, py, px + radius, py, plusHovered ? foreground : muted);
    graphics_.line(px, py - radius, px, py + radius, plusHovered ? foreground : muted);
    const float sx = (shellMenu_.left + shellMenu_.right) / 2.f;
    const float arrow = static_cast<float>(scale(3));
    graphics_.line(sx - arrow, py - arrow / 2, sx, py + arrow / 2, menuHovered ? foreground : muted);
    graphics_.line(sx, py + arrow / 2, sx + arrow, py - arrow / 2, menuHovered ? foreground : muted);
    graphics_.label(L"‹", bounds(tabPrevious_), muted);
    graphics_.label(L"›", bounds(tabNext_), muted);
    for (int i = 0; i < 3; ++i) {
        auto button = bounds(caption_[i]);
        float x = std::floor((button.left + button.right) / 2.f) + 0.5f;
        float y = std::floor((button.top + button.bottom) / 2.f) + 0.5f;
        float d = static_cast<float>(scale(4));
        uint32_t ink = muted;
        if (captionHot_ == i) {
            graphics_.fill(button, i == 2 ? 0xc42b1c : blend(background, foreground, captionPressed_ == i ? 26 : 15));
            ink = i == 2 ? 0xffffff : foreground;
        }
        if (i == 0) graphics_.line(x - d, y, x + d, y, ink);
        if (i == 1 && !IsZoomed(window_)) graphics_.outline({x - d, y - d, x + d, y + d}, ink);
        if (i == 1 && IsZoomed(window_)) {
            graphics_.line(x - d + 2, y - d - 2, x + d + 2, y - d - 2, ink);
            graphics_.line(x + d + 2, y - d - 2, x + d + 2, y + d - 2, ink);
            graphics_.outline({x - d, y - d, x + d, y + d}, ink);
        }
        if (i == 2) {
            graphics_.line(x - d, y - d, x + d, y + d, ink);
            graphics_.line(x - d, y + d, x + d, y - d, ink);
        }
    }
    if (searchInput_ && IsWindowVisible(searchInput_)) {
        RECT end{};
        GetWindowRect(searchClose_, &end);
        POINT right{end.right, end.top};
        ScreenToClient(window_, &right);
        graphics_.label(searchStatus_, {static_cast<float>(right.x + scale(10)), static_cast<float>(header()),
                                        static_cast<float>(client.right), static_cast<float>(header() + scale(36))},
                        foreground);
    }
    const bool hadBlinkingText = std::exchange(hasBlinkingText_, false);
    if (!tabs_.empty()) paintPane(*tabs_[active_].root, backgroundPane, backgroundFrame);
    if (shutdownWarning_) {
        const auto banner = bounds(sizeRect(0, client.bottom - scale(28), client.right, scale(28)));
        graphics_.fill(banner, background);
        graphics_.label(L"A terminal session is taking longer than expected to close.", banner, foreground);
    }
    if (hasBlinkingText_ != hadBlinkingText) {
        if (hasBlinkingText_) SetTimer(window_, TextBlinkTimer, 500, nullptr);
        else {
            KillTimer(window_, TextBlinkTimer);
            textBlink_ = true;
        }
    }
    const bool presented = graphics_.end();
    if (!presented) {
        if (benchmarkEnabled()) benchmarkEvent(L"present-failed");
        SetTimer(window_, FrameTimer, 100, nullptr);
    }
    KillTimer(window_, FrameDeadlineTimer);
    frameFallbackAt_ = 0;
    if (frameDelay_ && !SetTimer(window_, FrameDeadlineTimer, frameDelay_, nullptr)) {
        frameFallbackAt_ = GetTickCount64() + frameDelay_;
        timerFallback = true;
    }
    if (presented && benchmarkEnabled()) {
        if (backgroundFrame && backgroundPane->terminal->benchmarkStress()) {
            if (benchmarkPending_) {
                auto marker = std::wstring(L"STILL-INPUT-") + benchmarkKey_;
                for (const auto& row : backgroundFrame->rows) {
                    if (row.size() < marker.size()) continue;
                    if (!std::equal(marker.begin(), marker.end(), row.begin(), [](wchar_t c, const Cell& cell) {
                        return cell.text.size() == 1 && cell.text.front() == c;
                    })) continue;
                    benchmarkEvent(L"stress-key-present");
                    benchmarkPending_ = false;
                    benchmarkKey_ = benchmarkKey_ == L'a' ? L'b' : L'a';
                    break;
                }
            }
            if (!benchmarkPending_) {
                const char key = static_cast<char>(benchmarkKey_);
                const auto physical = key == 'a' ? GHOSTTY_KEY_A : GHOSTTY_KEY_B;
                benchmarkEvent(L"stress-key");
                benchmarkPending_ = backgroundPane->terminal->key(physical, 0, GHOSTTY_KEY_ACTION_PRESS,
                                                                  {&key, 1}) == PasteResult::Queued;
            }
        }
        if (!firstFrame) {
            firstFrame = true;
            benchmarkEvent(graphics_.software() ? L"frame-warp" : L"frame-hardware");
            bool matched = true;
            for (int i = 0; i < 3; ++i) {
                const auto& rect = caption_[i];
                POINT point{(rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2};
                ClientToScreen(window_, &point);
                if (handle(WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y)) != CaptionHit[i]) matched = false;
            }
            benchmarkEvent(matched ? L"caption-hit-test-ok" : L"caption-hit-test-mismatch");
            RECT outer{};
            POINT clientTop{};
            if (GetWindowRect(window_, &outer) && ClientToScreen(window_, &clientTop)) {
                const auto style = GetWindowLongPtrW(window_, GWL_STYLE);
                const bool singleBar = !(style & (WS_CAPTION | WS_SYSMENU)) &&
                                       clientTop.y == outer.top;
                benchmarkEvent(singleBar ? L"single-titlebar-ok" : L"single-titlebar-mismatch");
                if (!singleBar) {
                    auto detail = L"titlebar-frame-inset-" + std::to_wstring(clientTop.y - outer.top) +
                                  L"-expected-zero-style-" + std::to_wstring(style);
                    benchmarkEvent(detail.c_str());
                }
            }
        }
        benchmarkEvent(L"present");
    }
}

POINT Window::contentPoint(const Pane& pane, POINT point) const {
    return {point.x - pane.area.left - padding(), point.y - pane.area.top - padding()};
}

void Window::click(POINT point, GhosttyMouseButton button, bool doubleClick) {
    if (pointerButtons_.any()) {
        const auto [x, y] = contentPoint(*pointerPane_, point);
        if (!pointerButtons_.test(button) &&
            pointerPane_->terminal->mouse(GHOSTTY_MOUSE_ACTION_PRESS, button, modifiers(),
                                          static_cast<float>(x), static_cast<float>(y), true)) {
            pointerButtons_.set(button);
            pointerButton_ = button;
        }
        hover_ = point;
        return;
    }
    cancelDrag();
    hover_ = point;
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && PtInRect(&plus_, point)) { newTab(); return; }
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && PtInRect(&shellMenu_, point)) { openShellMenu(); return; }
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && PtInRect(&tabPrevious_, point)) {
        if (active_ > 0) selectTab(active_ - 1);
        return;
    }
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && PtInRect(&tabNext_, point)) {
        if (active_ + 1 < tabs_.size()) selectTab(active_ + 1);
        return;
    }
    for (size_t i = 0; i < tabs_.size(); ++i) {
        if (!PtInRect(&tabs_[i].hit, point)) continue;
        if ((button == GHOSTTY_MOUSE_BUTTON_LEFT && PtInRect(&tabs_[i].close, point)) ||
            button == GHOSTTY_MOUSE_BUTTON_MIDDLE) closeTab(i);
        else if (button == GHOSTTY_MOUSE_BUTTON_LEFT && tabs_.size() > 1) {
            selectTab(i);
            tabDrag_ = active_;
            dragStart_ = point;
            SetCapture(window_);
        }
        return;
    }
    if (tabs_.empty()) return;
    auto* selected = paneAt(*tabs_[active_].root, point);
    if (!selected) return;
    if (!selected->terminal) {
        SetFocus(window_);
        if (button == GHOSTTY_MOUSE_BUTTON_LEFT) {
            dividerDrag_ = selected;
            SetCapture(window_);
        }
        return;
    }
    focusPane(selected);
    SetFocus(window_);
    const auto [x, y] = contentPoint(*selected, point);
    const auto recoveryButton = recoveryButtonRect(*selected);
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && PtInRect(&recoveryButton, point)) {
        recover();
        return;
    }
    pointerPane_ = selected;
    pointerButton_ = button;
    const bool appMouse = terminal()->mouse(GHOSTTY_MOUSE_ACTION_PRESS, button, modifiers(),
                                            static_cast<float>(x), static_cast<float>(y), true);
    if (appMouse) pointerButtons_.set(button);
    selectionDrag_ = button == GHOSTTY_MOUSE_BUTTON_LEFT && !appMouse && !doubleClick;
    if (selectionDrag_) dragStart_ = point;
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT && !appMouse) {
        if (searching()) resetSearch();
        terminal()->select(x / graphics_.cellWidth(), y / graphics_.cellHeight(), true, doubleClick);
    }
    if (selectionDrag_ || appMouse) SetCapture(window_);
    redraw();
}

void Window::move(POINT point) {
    TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, window_, 0};
    TrackMouseEvent(&tracking);
    bool headerChanged = point.y < header() || (hover_.y >= 0 && hover_.y < header());
    hover_ = point;
    if (tabDrag_ != SIZE_MAX) {
        if (std::abs(point.x - dragStart_.x) > GetSystemMetrics(SM_CXDRAG)) draggingTab_ = true;
        for (size_t i = 0; draggingTab_ && i < tabs_.size(); ++i) {
            if (i == tabDrag_ || !PtInRect(&tabs_[i].hit, point)) continue;
            if (i < tabDrag_) std::rotate(tabs_.begin() + i, tabs_.begin() + tabDrag_, tabs_.begin() + tabDrag_ + 1);
            else std::rotate(tabs_.begin() + tabDrag_, tabs_.begin() + tabDrag_ + 1, tabs_.begin() + i + 1);
            active_ = tabDrag_ = i;
            layout();
            break;
        }
    }
    if (dividerDrag_) {
        auto& pane = *dividerDrag_;
        int offset = pane.stacked ? point.y - pane.area.top : point.x - pane.area.left;
        int extent = pane.stacked ? pane.area.bottom - pane.area.top : pane.area.right - pane.area.left;
        pane.ratio = std::clamp(static_cast<double>(offset) / std::max(1, extent), 0.1, 0.9);
        layout();
        redraw();
        return;
    }
    const bool appMouse = pointerButtons_.any();
    auto* selected = selectionDrag_ || appMouse ? pointerPane_ : focus();
    if (selected && (selectionDrag_ || appMouse || PtInRect(&selected->area, point))) {
        const auto [x, y] = contentPoint(*selected, point);
        if (selectionDrag_) {
            if (!selectionStarted_ &&
                std::abs(point.x - dragStart_.x) < std::max(2, GetSystemMetricsForDpi(SM_CXDRAG, dpi_)) &&
                std::abs(point.y - dragStart_.y) < std::max(2, GetSystemMetricsForDpi(SM_CYDRAG, dpi_))) return;
            selectionStarted_ = true;
            if (point.y < selected->area.top) selected->terminal->scroll(-1);
            if (point.y >= selected->area.bottom) selected->terminal->scroll(1);
            selected->terminal->select(x / graphics_.cellWidth(), y / graphics_.cellHeight(), false);
            redraw();
        } else {
            selected->terminal->mouse(GHOSTTY_MOUSE_ACTION_MOTION,
                appMouse ? pointerButton_ : GHOSTTY_MOUSE_BUTTON_UNKNOWN, modifiers(),
                static_cast<float>(x), static_cast<float>(y), appMouse);
        }
    }
    if (headerChanged) redraw();
}

void Window::release(POINT point, GhosttyMouseButton button) {
    hover_ = point;
    if (pointerButtons_.any()) {
        if (!pointerButtons_.test(button)) return;
        releaseAppButton(point, button);
        if (pointerButtons_.any()) {
            for (auto held : {GHOSTTY_MOUSE_BUTTON_LEFT, GHOSTTY_MOUSE_BUTTON_RIGHT, GHOSTTY_MOUSE_BUTTON_MIDDLE})
                if (pointerButtons_.test(held)) { pointerButton_ = held; break; }
            return;
        }
    }
    cancelDrag();
}

void Window::releaseAppButton(POINT point, GhosttyMouseButton button) {
    pointerButtons_.reset(button);
    const auto [x, y] = contentPoint(*pointerPane_, point);
    pointerPane_->terminal->mouse(GHOSTTY_MOUSE_ACTION_RELEASE, button, modifiers() & ~GHOSTTY_MODS_SHIFT,
                                  static_cast<float>(x), static_cast<float>(y), pointerButtons_.any());
}

void Window::cancelDrag() {
    for (auto button : {GHOSTTY_MOUSE_BUTTON_LEFT, GHOSTTY_MOUSE_BUTTON_RIGHT, GHOSTTY_MOUSE_BUTTON_MIDDLE})
        if (pointerButtons_.test(button)) releaseAppButton(hover_, button);
    dividerDrag_ = pointerPane_ = nullptr;
    pointerButton_ = GHOSTTY_MOUSE_BUTTON_UNKNOWN;
    selectionDrag_ = selectionStarted_ = draggingTab_ = false;
    tabDrag_ = SIZE_MAX;
    if (std::exchange(captionPressed_, -1) >= 0) redraw();
    if (GetCapture() == window_) ReleaseCapture();
}

void Window::wheel(POINT point, int delta, bool horizontal) {
    if (tabs_.empty()) return;
    ScreenToClient(window_, &point);
    auto mod = modifiers();
    auto* selected = pointerButtons_.any() ? pointerPane_ : paneAt(*tabs_[active_].root, point);
    const auto target = selected && selected->terminal ? selected->terminal->id() : 0;
    if (!horizontal && (mod & GHOSTTY_MODS_CTRL) &&
        (config_.shortcutStyle != ShortcutStyle::Tui || !target ||
         (mod & GHOSTTY_MODS_SHIFT) || !selected->terminal->mouseReporting())) {
        wheelDelta_ = 0;
        zoomWheelDelta_ += delta;
        const int steps = zoomWheelDelta_ / WHEEL_DELTA;
        zoomWheelDelta_ %= WHEEL_DELTA;
        if (steps) zoomFont(steps);
        return;
    }
    zoomWheelDelta_ = 0;
    if (wheelTarget_ != target || wheelHorizontal_ != horizontal || wheelMods_ != mod) wheelDelta_ = 0;
    wheelTarget_ = target;
    wheelHorizontal_ = horizontal;
    wheelMods_ = mod;
    if (!target) return;
    wheelDelta_ += delta;
    int steps = wheelDelta_ / WHEEL_DELTA;
    wheelDelta_ %= WHEEL_DELTA;
    const auto [x, y] = contentPoint(*selected, point);
    while (steps) {
        bool up = steps > 0;
        selected->terminal->wheel(up, mod, static_cast<float>(x), static_cast<float>(y), pointerButtons_.any(),
                                  horizontal);
        steps += up ? -1 : 1;
    }
    redraw();
}

void Window::updateIme() {
    auto* selected = focus();
    if (!selected || !selected->terminal->valid()) return;
    HIMC context = ImmGetContext(window_);
    if (!context) return;
    auto& cursor = selected->terminal->frame().cursor;
    POINT point{selected->area.left + padding() + cursor.viewport_x * graphics_.cellWidth(),
                selected->area.top + padding() + cursor.viewport_y * graphics_.cellHeight()};
    COMPOSITIONFORM form{CFS_POINT, point, {}};
    ImmSetCompositionWindow(context, &form);
    CANDIDATEFORM candidate{0, CFS_EXCLUDE, {point.x, point.y + graphics_.cellHeight()},
                            sizeRect(point.x, point.y, graphics_.cellWidth(), graphics_.cellHeight())};
    ImmSetCandidateWindow(context, &candidate);
    LOGFONTW font{};
    font.lfHeight = -MulDiv(static_cast<int>(points_), graphics_.fontDpi(), 72);
    wcsncpy_s(font.lfFaceName, config_.font.c_str(), _TRUNCATE);
    ImmSetCompositionFontW(context, &font);
    ImmReleaseContext(window_, context);
}

void Window::insertText(std::wstring_view text) {
    if (!terminal() || text.empty()) return;
    terminal()->commitText(narrow(text));
    blink_ = true;
    redraw();
}

void Window::sendKey(size_t slot, GhosttyKey key, GhosttyMods mods, GhosttyKeyAction action,
                     uint32_t codepoint, std::string_view text) {
    auto* current = terminal();
    if (!current) return;
    if (action == GHOSTTY_KEY_ACTION_REPEAT && pressedKeys_[slot].key == GHOSTTY_KEY_UNIDENTIFIED) return;
    if (current->key(key, mods, action, text, codepoint) == PasteResult::Queued && action == GHOSTTY_KEY_ACTION_PRESS)
        pressedKeys_[slot] = {key, mods, codepoint};
    blink_ = true;
    redraw();
}

void Window::releaseKeys() {
    pendingTextKey_.reset();
    highSurrogate_ = 0;
    imeSession_ = 0;
    if (std::exchange(imeComposing_, false)) {
        if (auto context = ImmGetContext(window_)) {
            ImmNotifyIME(context, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
            ImmReleaseContext(window_, context);
        }
    }
    auto* current = terminal();
    for (auto& entry : pressedKeys_) {
        const auto pressed = std::exchange(entry, {});
        if (current && pressed.key != GHOSTTY_KEY_UNIDENTIFIED)
            current->key(pressed.key, pressed.mods, GHOSTTY_KEY_ACTION_RELEASE, {}, pressed.codepoint);
    }
}

void writeClipboard(HWND window, std::wstring_view text) {
    if (text.empty() || !OpenClipboard(window)) return;
    auto memory = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t));
    if (memory) {
        if (auto* buffer = static_cast<wchar_t*>(GlobalLock(memory))) {
            std::copy(text.begin(), text.end(), buffer);
            buffer[text.size()] = 0;
            GlobalUnlock(memory);
            if (EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory)) memory = nullptr;
        }
        if (memory) GlobalFree(memory);
    }
    CloseClipboard();
}

void Window::copy() {
    if (terminal()) writeClipboard(window_, terminal()->copy());
}

struct PasteReview {
    PasteReview(const Config& config, float fontPoints)
        : font(config.font), points(fontPoints), background(config.background), foreground(config.foreground) {
        highContrast = highContrastEnabled();
        surface = CreateSolidBrush(color(4, COLOR_WINDOW));
        field = CreateSolidBrush(color(0, COLOR_WINDOW));
        border = CreateSolidBrush(color(23, COLOR_WINDOWTEXT));
    }

    ~PasteReview() {
        const HGDIOBJ objects[]{surface, field, border, headingFont, editorFont};
        for (auto object : objects) if (object) DeleteObject(object);
    }

    COLORREF color(unsigned amount, int systemColor) const {
        return highContrast ? GetSysColor(systemColor) : winColor(blend(background, foreground, amount));
    }

    void setFonts(HWND dialog, UINT dpi) {
        LOGFONTW description{};
        description.lfHeight = -MulDiv(11, dpi, 72);
        description.lfWeight = FW_SEMIBOLD;
        wcscpy_s(description.lfFaceName, L"Segoe UI");
        auto title = CreateFontIndirectW(&description);
        description.lfHeight = -static_cast<LONG>(std::lround(points * dpi / 72.f));
        description.lfWeight = FW_NORMAL;
        wcsncpy_s(description.lfFaceName, font.c_str(), _TRUNCATE);
        auto editor = CreateFontIndirectW(&description);
        if (title) {
            SendDlgItemMessageW(dialog, IDC_PASTE_HEADING, WM_SETFONT, reinterpret_cast<WPARAM>(title), TRUE);
            if (headingFont) DeleteObject(headingFont);
            headingFont = title;
        }
        if (editor) {
            SendDlgItemMessageW(dialog, IDC_PASTE_TEXT, WM_SETFONT, reinterpret_cast<WPARAM>(editor), TRUE);
            if (editorFont) DeleteObject(editorFont);
            editorFont = editor;
        }
    }

    std::wstring text, font;
    float points;
    uint32_t background, foreground;
    bool highContrast = false;
    int wheelRemainder = 0;
    HBRUSH surface{}, field{}, border{};
    HFONT headingFont{}, editorFont{};
};

LRESULT CALLBACK pasteReviewEdit(HWND edit, UINT message, WPARAM wparam, LPARAM lparam,
                                 UINT_PTR id, DWORD_PTR data) {
    if (message == WM_NCDESTROY) RemoveWindowSubclass(edit, pasteReviewEdit, id);
    if (message != WM_MOUSEWHEEL) return DefSubclassProc(edit, message, wparam, lparam);

    auto& review = *reinterpret_cast<PasteReview*>(data);
    const int delta = review.wheelRemainder + GET_WHEEL_DELTA_WPARAM(wparam);
    const int steps = delta / WHEEL_DELTA;
    review.wheelRemainder = delta % WHEEL_DELTA;
    if (steps == 0) return 0;
    UINT lines = 3;
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    if (lines == WHEEL_PAGESCROLL) {
        for (int i = 0; i < std::abs(steps); ++i)
            SendMessageW(edit, EM_SCROLL, steps > 0 ? SB_PAGEUP : SB_PAGEDOWN, 0);
    } else {
        SendMessageW(edit, EM_LINESCROLL, 0, -steps * static_cast<int>(lines));
    }
    return 0;
}

void drawPasteButton(const PasteReview& review, const DRAWITEMSTRUCT& button) {
    const bool primary = button.CtlID == IDC_PASTE_SEND;
    const bool pressed = (button.itemState & ODS_SELECTED) != 0;
    const bool focused = (button.itemState & ODS_FOCUS) != 0;
    const auto dc = button.hDC;
    const auto saved = SaveDC(dc);
    auto rect = button.rcItem;
    FillRect(dc, &rect, review.surface);
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, review.color((primary ? 22 : 10) + (pressed ? 8 : 0), pressed ? COLOR_HIGHLIGHT : COLOR_BTNFACE));
    SetDCPenColor(dc, review.color(focused ? 78 : 27, COLOR_BTNTEXT));
    const int radius = MulDiv(8, GetDpiForWindow(button.hwndItem), 96);
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius, radius);
    auto font = SendMessageW(button.hwndItem, WM_GETFONT, 0, 0);
    if (font) SelectObject(dc, reinterpret_cast<HFONT>(font));
    wchar_t label[64]{};
    GetWindowTextW(button.hwndItem, label, 64);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, review.color(100, pressed ? COLOR_HIGHLIGHTTEXT : COLOR_BTNTEXT));
    DrawTextW(dc, label, -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_CENTER |
              ((button.itemState & ODS_NOACCEL) ? DT_HIDEPREFIX : 0));
    RestoreDC(dc, saved);
}

INT_PTR CALLBACK pasteReviewDialog(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam) try {
    if (message == WM_INITDIALOG) {
        auto& review = *reinterpret_cast<PasteReview*>(lparam);
        SetWindowLongPtrW(dialog, DWLP_USER, lparam);
        wchar_t title[64]{};
        GetDlgItemTextW(dialog, IDC_PASTE_HEADING, title, 64);
        SetWindowTextW(dialog, title);
        review.setFonts(dialog, GetDpiForWindow(dialog));
        const auto edit = GetDlgItem(dialog, IDC_PASTE_TEXT);
        if (review.highContrast || !SetWindowSubclass(edit, pasteReviewEdit, 1, reinterpret_cast<DWORD_PTR>(&review)))
            ShowScrollBar(edit, SB_VERT, TRUE);
        SendMessageW(edit, EM_SETLIMITTEXT, std::max(ClipboardTextLimit, review.text.size()), 0);
        if (!SetWindowTextW(edit, review.text.c_str()) ||
            static_cast<size_t>(GetWindowTextLengthW(edit)) != review.text.size()) {
            EndDialog(dialog, -1);
            return TRUE;
        }
        SendMessageW(edit, EM_SETSEL, 0, 0);
        SetFocus(edit);
        return FALSE;
    }
    auto* review = reinterpret_cast<PasteReview*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!review) return FALSE;

    const auto edit = GetDlgItem(dialog, IDC_PASTE_TEXT);
    switch (message) {
    case WM_ERASEBKGND: {
        const auto dc = reinterpret_cast<HDC>(wparam);
        RECT rect{};
        GetClientRect(dialog, &rect);
        FillRect(dc, &rect, review->surface);
        FrameRect(dc, &rect, review->border);
        GetWindowRect(edit, &rect);
        MapWindowPoints(nullptr, dialog, reinterpret_cast<POINT*>(&rect), 2);
        const int inset = MulDiv(7, GetDpiForWindow(dialog), 96);
        InflateRect(&rect, inset, inset);
        FillRect(dc, &rect, review->field);
        FrameRect(dc, &rect, review->border);
        return TRUE;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        const auto dc = reinterpret_cast<HDC>(wparam);
        const bool editing = reinterpret_cast<HWND>(lparam) == edit;
        const bool note = GetDlgCtrlID(reinterpret_cast<HWND>(lparam)) == IDC_PASTE_NOTE;
        SetTextColor(dc, review->color(note ? 77 : 100, COLOR_WINDOWTEXT));
        SetBkMode(dc, editing ? OPAQUE : TRANSPARENT);
        if (editing) SetBkColor(dc, review->color(0, COLOR_WINDOW));
        return reinterpret_cast<INT_PTR>(editing ? review->field : review->surface);
    }
    case WM_DRAWITEM:
        drawPasteButton(*review, *reinterpret_cast<const DRAWITEMSTRUCT*>(lparam));
        return TRUE;
    case WM_DPICHANGED:
        review->setFonts(dialog, HIWORD(wparam));
        break;
    case WM_NCHITTEST: {
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(dialog, &point);
        if (point.y >= 0 && point.y < MulDiv(42, GetDpiForWindow(dialog), 96)) {
            SetWindowLongPtrW(dialog, DWLP_MSGRESULT, HTCAPTION);
            return TRUE;
        }
        break;
    }
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wparam) == IDCANCEL)) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    if (message != WM_COMMAND || LOWORD(wparam) != IDC_PASTE_SEND) return FALSE;

    const auto length = GetWindowTextLengthW(edit);
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    if (GetWindowTextW(edit, text.data(), length + 1) != length) {
        EndDialog(dialog, -1);
        return TRUE;
    }
    text.resize(length);
    review->text = std::move(text);
    EndDialog(dialog, IDOK);
    return TRUE;
} catch (...) {
    EndDialog(dialog, -1);
    return TRUE;
}

bool reviewPaste(HWND owner, std::wstring& text, const Config& config, float points) {
    PasteReview review(config, points);
    auto& draft = review.text;
    draft.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'\r' || text[i] == L'\n') {
            if (text[i] == L'\r' && i + 1 < text.size() && text[i + 1] == L'\n') ++i;
            draft += L"\r\n";
        } else {
            draft += text[i];
        }
    }
    const auto result = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_PASTE_REVIEW), owner, pasteReviewDialog,
                                        reinterpret_cast<LPARAM>(&review));
    if (result == -1) {
        MessageBoxW(owner, L"Could not open the paste editor.", L"Paste failed", MB_OK | MB_ICONWARNING);
    }
    if (result != IDOK || draft.empty()) return false;
    text = std::move(draft);
    return true;
}

void Window::paste() {
    if (!terminal() || !OpenClipboard(window_)) return;
    std::wstring text;
    bool oversized = false;
    {
        struct ClipboardScope { ~ClipboardScope() { CloseClipboard(); } } clipboard;
        if (auto memory = GetClipboardData(CF_UNICODETEXT)) {
            if (auto* buffer = static_cast<const wchar_t*>(GlobalLock(memory))) {
                struct LockScope {
                    HGLOBAL memory;
                    ~LockScope() { GlobalUnlock(memory); }
                } unlock{memory};
                const auto limit = std::min(GlobalSize(memory) / sizeof(wchar_t), ClipboardTextLimit + 1);
                const auto* end = std::find(buffer, buffer + limit, L'\0');
                oversized = end == buffer + limit;
                if (!oversized) text.assign(buffer, end);
            }
        }
    }
    if (!oversized && text.empty()) return;
    const auto owner = window_;
    const auto session = terminal()->id();
    auto result = oversized ? PasteResult::QueueFull : terminal()->paste(text, false);
    if (result == PasteResult::NeedsConfirmation) {
        if (!reviewPaste(owner, text, config_, points_) ||
            reinterpret_cast<Window*>(GetWindowLongPtrW(owner, GWLP_USERDATA)) != this ||
            !terminal() || terminal()->id() != session) return;
        result = terminal()->paste(text, true);
    }
    if (result != PasteResult::Queued) {
        MessageBoxW(window_, result == PasteResult::QueueFull
            ? L"The text does not fit in the terminal input queue. Try a smaller paste or wait for the shell to catch up."
            : L"The terminal could not accept the paste.", L"Paste failed", MB_OK | MB_ICONWARNING);
    }
}

bool Window::locateBash() {
    std::wstring path(32768, L'\0');
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = window_;
    dialog.lpstrFile = path.data();
    dialog.nMaxFile = static_cast<DWORD>(path.size());
    dialog.lpstrTitle = L"Locate Git for Windows bin\\bash.exe";
    dialog.lpstrFilter = L"Git Bash (bash.exe)\0bash.exe\0";
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&dialog) || destroyed_) return false;
    path.resize(std::wcslen(path.c_str()));
    const auto name = std::wstring_view(path).substr(path.find_last_of(L"/\\") + 1);
    if (_wcsicmp(name.data(), L"bash.exe") || !isWindowsExecutable(path)) {
        MessageBoxW(window_, L"Select a valid bin\\bash.exe from Git for Windows.",
                    L"Still Terminal", MB_OK | MB_ICONINFORMATION);
        return false;
    }
    config_.bash = path;
    if (!saveBashPath(path))
        MessageBoxW(window_, L"The path will be used in this window. The settings file could not be written.",
                    L"Still Terminal", MB_OK | MB_ICONINFORMATION);
    return true;
}

void Window::retry(std::wstring directory) {
    auto* selected = focus();
    if (!selected || !selected->terminal->finished()) return;
    if (directory.empty()) directory = selected->terminal->retryDirectory();
    auto replacement = newTerminal(std::move(directory), selected->terminal->shell(), selected->terminal->profile());
    beginSessionSwitch();
    selected->terminal = std::move(replacement);
    layout();
    selected->terminal->start();
    finishSessionSwitch();
}

void Window::recover() {
    if (!terminal() || !terminal()->finished()) return;
    switch (terminal()->recovery()) {
    case RecoveryAction::LocateBash: {
        const auto session = terminal()->id();
        if (locateBash() && terminal() && terminal()->id() == session) retry();
        break;
    }
    case RecoveryAction::ChooseFolder: {
        const auto session = terminal()->id();
        auto directory = chooseFolder(window_);
        if (!directory.empty() && terminal() && terminal()->id() == session)
            retry(std::move(directory));
        break;
    }
    case RecoveryAction::Restart: retry(); break;
    }
}

void Window::readAccessibility(AccessibilitySnapshot& snapshot) {
    POINT origin{};
    ClientToScreen(window_, &origin);
    const bool visible = IsWindowVisible(window_) && !IsIconic(window_);
    auto screenRect = [&](RECT rectangle) {
        if (!visible || IsRectEmpty(&rectangle)) return RECT{};
        OffsetRect(&rectangle, origin.x, origin.y);
        return rectangle;
    };
    auto& root = snapshot.items.emplace_back();
    root.name = L"Still Terminal";
    if (visible) GetWindowRect(window_, &root.screen);
    for (size_t index = 0; index < tabs_.size(); ++index) {
        const auto& tab = tabs_[index];
        auto& item = snapshot.items.emplace_back();
        item.kind = AccessibleItem::Tab;
        item.id = tab.id;
        item.name = L"Tab " + std::to_wstring(index + 1) + L": " + tab.focus->terminal->title();
        if (tab.attention) item.name += L", attention requested";
        item.selected = index == active_;
        item.screen = screenRect(tab.hit);
    }
    if (tabs_.empty()) return;
    size_t number = 0;
    visitLeaves(*tabs_[active_].root, [&](Pane& pane) {
        auto& item = snapshot.items.emplace_back();
        item.kind = AccessibleItem::Pane;
        item.id = pane.terminal->id();
        item.name = L"Terminal pane " + std::to_wstring(++number);
        item.screen = screenRect(pane.area);
        item.focused = &pane == focus() && activated_ && GetFocus() == window_;
        const auto recovery = screenRect(recoveryButtonRect(pane));
        if (!IsRectEmpty(&recovery)) {
            auto& button = snapshot.items.emplace_back();
            button.kind = AccessibleItem::Recovery;
            button.id = pane.terminal->id();
            button.name = recoveryLabel(pane.terminal->recovery());
            button.screen = recovery;
        }
    });
}

void Window::toggleSearch(bool show) {
    cancelDrag();
    if (show && !searchInput_) {
        searchInput_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL,
            0, 0, 0, 0, window_, reinterpret_cast<HMENU>(SearchInput), instance, nullptr);
        searchNext_ = CreateWindowExW(0, L"BUTTON", L"Find", WS_CHILD | BS_PUSHBUTTON,
            0, 0, 0, 0, window_, reinterpret_cast<HMENU>(SearchNext), instance, nullptr);
        searchClose_ = CreateWindowExW(0, L"BUTTON", L"×", WS_CHILD | BS_PUSHBUTTON,
            0, 0, 0, 0, window_, reinterpret_cast<HMENU>(SearchClose), instance, nullptr);
        for (auto child : {searchInput_, searchNext_, searchClose_})
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        SendMessageW(searchInput_, EM_SETLIMITTEXT, 2048, 0);
    }
    for (auto child : {searchInput_, searchNext_, searchClose_}) if (child) ShowWindow(child, show ? SW_SHOW : SW_HIDE);
    if (show) {
        SetFocus(searchInput_);
        SendMessageW(searchInput_, EM_SETSEL, 0, -1);
    } else {
        resetSearch();
        SetFocus(window_);
    }
    layout();
    redraw();
}

void Window::search(bool reverse) {
    if (!searching() || !terminal()) return;
    std::wstring query(static_cast<size_t>(GetWindowTextLengthW(searchInput_)) + 1, L'\0');
    query.resize(GetWindowTextW(searchInput_, query.data(), static_cast<int>(query.size())));
    KillTimer(window_, SearchTimer);
    auto result = terminal()->find(query, reverse);
    if (!result && !SetTimer(window_, SearchTimer, 10, nullptr))
        result = L"Could not schedule search. Press Enter to retry.";
    showSearchResult(std::move(result));
}

void Window::resetSearch() {
    KillTimer(window_, SearchTimer);
    if (terminal()) terminal()->clearSearch();
    searchStatus_.clear();
}

void Window::showSearchResult(std::optional<std::wstring> result) {
    if (result) {
        KillTimer(window_, SearchTimer);
        searchStatus_ = std::move(*result);
    } else {
        searchStatus_ = L"Searching…";
    }
    redraw();
}

void Window::openConfig() {
    const auto file = configPath();
    if (!ensureConfigFile(file)) {
        const auto message = L"Could not create the configuration file:\n" + file;
        MessageBoxW(window_, message.c_str(), L"Still Terminal", MB_OK | MB_ICONERROR);
        return;
    }

    wchar_t system[MAX_PATH]{};
    const auto length = GetSystemDirectoryW(system, MAX_PATH);
    if (length && length < MAX_PATH) {
        const auto notepad = std::wstring(system, length) + L"\\notepad.exe";
        const auto argument = L"\"" + file + L"\"";
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(window_, L"open", notepad.c_str(), argument.c_str(),
                                                   nullptr, SW_SHOWNORMAL)) > 32) return;
    }
    const auto message = L"Could not open the configuration file in Notepad:\n" + file;
    MessageBoxW(window_, message.c_str(), L"Still Terminal", MB_OK | MB_ICONERROR);
}

void Window::zoomFont(int delta) {
    const float points = delta ? std::clamp(points_ + static_cast<float>(delta), 7.f, 48.f) : config_.points;
    if (!graphicsReady_) return;
    if (!graphics_.setFont(points, dpi_)) {
        OutputDebugStringW(L"Still Terminal: could not change font size.\n");
        MessageBeep(MB_ICONWARNING);
        return;
    }
    points_ = points;
    layout();
    redraw();
}

bool Window::shortcut(WPARAM key, GhosttyMods mods, HWND source, bool repeat) {
    const auto action = shortcutFor(config_.shortcutStyle, bindings_, key, mods);
    if (!action) return false;
    if (repeat && *action != ShortcutAction::ZoomIn && *action != ShortcutAction::ZoomOut &&
        *action != ShortcutAction::ScrollUp && *action != ShortcutAction::ScrollDown) return true;
    switch (*action) {
    case ShortcutAction::NewTab: newTab(); break;
    case ShortcutAction::ShellMenu: openShellMenu(); break;
    case ShortcutAction::NewWindow: openWindow(terminal() ? terminal()->directory() : L""); break;
    case ShortcutAction::Close: closePane(); break;
    case ShortcutAction::SplitRight: split(false); break;
    case ShortcutAction::SplitDown: split(true); break;
    case ShortcutAction::Search: toggleSearch(true); break;
    case ShortcutAction::OpenConfig: openConfig(); break;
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
        if (!tabs_.empty()) {
            const auto step = *action == ShortcutAction::PreviousTab ? tabs_.size() - 1 : 1;
            selectTab((active_ + step) % tabs_.size());
        }
        break;
    case ShortcutAction::PreviousPane: cyclePane(-1); break;
    case ShortcutAction::NextPane: cyclePane(1); break;
    case ShortcutAction::ZoomIn: zoomFont(1); break;
    case ShortcutAction::ZoomOut: zoomFont(-1); break;
    case ShortcutAction::ResetZoom: zoomFont(0); break;
    case ShortcutAction::ScrollUp:
    case ShortcutAction::ScrollDown:
        if (auto* current = terminal()) current->scroll(*action == ShortcutAction::ScrollUp ? -12 : 12);
        redraw();
        break;
    }
    return true;
}

bool Window::pretranslate(const MSG& message) try {
    const auto key = message.wParam;
    const bool trackKey = key < shortcutKeys_.size();
    if ((message.message == WM_KEYUP || message.message == WM_SYSKEYUP) && trackKey && shortcutKeys_[key]) {
        shortcutKeys_.reset(key);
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
    if (trackKey && !repeat) shortcutKeys_.reset(key);
    if (key == VK_OEM_COMMA && shortcutKeys_[key]) return true;
    if ((!repeat || (trackKey && shortcutKeys_[key])) &&
        (message.hwnd == window_ || config_.shortcutStyle == ShortcutStyle::Mac || key == VK_OEM_COMMA) &&
        shortcut(key, mods, message.hwnd, repeat)) {
        if (trackKey) shortcutKeys_.set(key);
        return true;
    }
    if (trackKey && shortcutKeys_[key]) return true;
    if (message.hwnd != window_) {
        if (!searching()) return false;
        if (key == VK_ESCAPE) { toggleSearch(false); return true; }
        if (key == VK_RETURN) { search((mods & GHOSTTY_MODS_SHIFT) != 0); return true; }
        return false;
    }
    textPhysical_ = physicalKey(key, message.lParam);
    textMods_ = mods;
    textBase_ = textPhysical_ == GHOSTTY_KEY_UNIDENTIFIED ? 0 : baseCodepoint(key);
    textAction_ = repeat ? GHOSTTY_KEY_ACTION_REPEAT : GHOSTTY_KEY_ACTION_PRESS;
    const bool keypad = textPhysical_ >= GHOSTTY_KEY_NUMPAD_0 && textPhysical_ <= GHOSTTY_KEY_NUMPAD_PAGE_DOWN;
    const bool appKeypad = keypad && terminal() && terminal()->applicationKeypad();
    pendingTextKey_.reset();
    if (key != VK_PACKET) highSurrogate_ = 0;
    if ((textKey(key) && !(mods & GHOSTTY_MODS_CTRL) && !appKeypad) ||
        key == VK_PROCESSKEY || imeComposing_) {
        if (!imeComposing_ && textPhysical_ != GHOSTTY_KEY_UNIDENTIFIED)
            pendingTextKey_ = keySlot(key, message.lParam);
        return false;
    }
    if (terminal() && textPhysical_ != GHOSTTY_KEY_UNIDENTIFIED) {
        sendKey(keySlot(key, message.lParam), textPhysical_, mods, textAction_, textBase_);
        return true;
    }
    return false;
} catch (...) {
    OutputDebugStringW(L"Still Terminal: input message processing failed.\n");
    return true;
}

LRESULT Window::handle(UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case ShellChosen: {
        if (destroyed_) return 0;
        if (wparam == AddGitBash) {
            if (locateBash()) newTab({}, Shell::Bash);
        } else if (wparam < std::size(BuiltinShells)) newTab({}, BuiltinShells[wparam]);
        else if (const auto index = wparam - std::size(BuiltinShells); index < config_.profiles.size())
            newTab({}, std::nullopt, &config_.profiles[index]);
        return 0;
    }
    case WM_GETOBJECT:
        if (static_cast<LONG>(lparam) == UiaRootObjectId)
            return accessibleWindowObject(accessibility_, wparam, lparam);
        break;
    case AccessibilityQuery: {
        AccessibilitySnapshot* request = nullptr;
        {
            std::lock_guard lock(accessibility_->mutex);
            if (auto entry = accessibility_->requests.find(wparam); entry != accessibility_->requests.end())
                request = entry->second;
        }
        if (!request || destroyed_) return FALSE;
        readAccessibility(*request);
        return TRUE;
    }
    case AccessibilityInvoke:
        if (destroyed_ || tabs_.empty()) return 0;
        if (wparam == AccessibleItem::Tab) {
            for (size_t index = 0; index < tabs_.size(); ++index)
                if (tabs_[index].id == static_cast<UINT_PTR>(lparam)) { selectTab(index); break; }
        } else {
            Pane* selected = nullptr;
            visitLeaves(*tabs_[active_].root, [&](Pane& pane) {
                if (pane.terminal->id() == static_cast<UINT_PTR>(lparam)) selected = &pane;
            });
            if (selected && wparam == AccessibleItem::Recovery) {
                const auto button = recoveryButtonRect(*selected);
                if (!IsWindowVisible(window_) || IsIconic(window_) || IsRectEmpty(&button)) return 0;
            }
            if (selected && (wparam == AccessibleItem::Pane || wparam == AccessibleItem::Recovery)) {
                focusPane(selected);
                SetFocus(window_);
                if (wparam == AccessibleItem::Recovery) recover();
            }
        }
        return 0;
    case WM_CREATE: {
        dpi_ = GetDpiForWindow(window_);
        graphicsReady_ = graphics_.initialize(window_, config_);
        BOOL dark = TRUE;
        DwmSetWindowAttribute(window_, 20, &dark, sizeof(dark));
        DwmSetWindowAttribute(window_, 19, &dark, sizeof(dark));
        newTab(std::move(initialDirectory_));
        ++windows;
        counted_ = true;
        auto blinkTime = GetCaretBlinkTime();
        if (blinkTime && blinkTime != INFINITE) SetTimer(window_, BlinkTimer, blinkTime, nullptr);
        SetTimer(window_, StartupTimer, 32, nullptr);
        return 0;
    }
    case WM_NCCALCSIZE: {
        RECT& client = wparam ? reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam)->rgrc[0]
                              : *reinterpret_cast<RECT*>(lparam);
        const LONG top = client.top;
        const UINT dpi = GetDpiForWindow(window_);
        DefWindowProcW(window_, message, wparam, lparam);
        client.top = top;
        if (IsZoomed(window_))
            client.top += GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
        return 0;
    }
    case WM_NCHITTEST: {
        auto native = DefWindowProcW(window_, message, wparam, lparam);
        if (native == HTLEFT || native == HTRIGHT || native == HTTOP || native == HTBOTTOM ||
            native == HTTOPLEFT || native == HTTOPRIGHT || native == HTBOTTOMLEFT || native == HTBOTTOMRIGHT)
            return native;
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(window_, &point);
        if (!IsZoomed(window_) && point.y < scale(4)) return HTTOP;
        if (int caption = captionAt(point); caption >= 0) return CaptionHit[caption];
        if (point.y >= header()) return HTCLIENT;
        if (PtInRect(&plus_, point) || PtInRect(&shellMenu_, point) || PtInRect(&tabPrevious_, point) ||
            PtInRect(&tabNext_, point)) return HTCLIENT;
        for (const auto& tab : tabs_) if (PtInRect(&tab.hit, point)) return HTCLIENT;
        return HTCAPTION;
    }
    case WM_NCMOUSEMOVE: {
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(window_, &point);
        int caption = captionAt(point);
        if (caption != captionHot_) { captionHot_ = caption; redraw(); }
        if (caption >= 0) {
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE | TME_NONCLIENT, window_, 0};
            TrackMouseEvent(&tracking);
        }
        break;
    }
    case WM_NCMOUSELEAVE: captionHot_ = -1; redraw(); break;
    case WM_NCLBUTTONDBLCLK:
        if (wparam == HTCAPTION) {
            ShowWindow(window_, IsZoomed(window_) ? SW_RESTORE : SW_MAXIMIZE);
            return 0;
        }
        break;
    case WM_NCLBUTTONDOWN:
        for (int i = 0; i < 3; ++i) if (wparam == static_cast<WPARAM>(CaptionHit[i])) {
            captionPressed_ = captionHot_ = i;
            SetCapture(window_);
            redraw();
            return 0;
        }
        break;
    case WM_GETMINMAXINFO: {
        auto& info = *reinterpret_cast<MINMAXINFO*>(lparam);
        info.ptMinTrackSize = {scale(400), scale(230)};
        return 0;
    }
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wparam);
        if (graphicsReady_ && !graphics_.setFont(points_, dpi_))
            OutputDebugStringW(L"Still Terminal: could not update fonts for the new display DPI.\n");
        auto& rect = *reinterpret_cast<RECT*>(lparam);
        SetWindowPos(window_, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                     SWP_NOACTIVATE | SWP_NOZORDER);
        layout();
        redraw();
        return 0;
    }
    case WM_ENTERSIZEMOVE:
        sizingWindow_ = true;
        return 0;
    case WM_EXITSIZEMOVE:
        sizingWindow_ = false;
        layout();
        redraw();
        return 0;
    case WM_SIZE:
        if (wparam == SIZE_MINIMIZED) {
            KillTimer(window_, FrameTimer);
            framePending_ = false;
            for (auto& tab : tabs_) visitLeaves(*tab.root, [](Pane& pane) { pane.terminal->setVisible(false); });
        } else {
            layout();
            redraw();
        }
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT paintInfo{};
        auto dc = BeginPaint(window_, &paintInfo);
        struct PaintScope {
            HWND window;
            PAINTSTRUCT& info;
            ~PaintScope() { EndPaint(window, &info); }
        } scope{window_, paintInfo};
        if (!IsIconic(window_)) paint(dc);
        return 0;
    }
    case SessionUpdate: {
        auto acknowledge = [&](auto&& visit, Pane& pane) -> Terminal* {
            if (pane.terminal) {
                return pane.terminal->id() == wparam ? pane.terminal.get() : nullptr;
            }
            if (auto* first = visit(visit, *pane.first)) return first;
            return visit(visit, *pane.second);
        };
        for (size_t i = 0; i < tabs_.size(); ++i) {
            auto* updated = acknowledge(acknowledge, *tabs_[i].root);
            if (!updated) continue;
            updated->acknowledge();
            const bool foreground = terminal() == updated && GetForegroundWindow() == window_;
            if (updated->takeBell() && !foreground) {
                tabs_[i].attention = true;
                redraw();
            }
            auto clipboard = updated->takeClipboardWrite();
            if (foreground && GetFocus() == window_ && !clipboard.empty())
                writeClipboard(window_, clipboard);
            if (i == active_ && !framePending_ && !IsIconic(window_)) {
                framePending_ = true;
                if (!SetTimer(window_, FrameTimer, 10, nullptr)) {
                    framePending_ = false;
                    redraw();
                }
            }
            break;
        }
        return 0;
    }
    case WM_TIMER:
        if (wparam == FrameDeadlineTimer) {
            KillTimer(window_, wparam);
            if (!IsIconic(window_)) redraw();
        } else if (wparam == FrameTimer || wparam == StartupTimer) {
            KillTimer(window_, wparam);
            framePending_ = false;
            if (wparam == StartupTimer) layout();
            redraw();
        } else if (wparam == BlinkTimer) {
            if (activated_ && GetFocus() == window_ && terminal() && !IsIconic(window_)) {
                auto& cursor = terminal()->frame().cursor;
                if (!cursor.visible || !cursor.blinking) break;
                blink_ = !blink_;
                redraw();
            }
        } else if (wparam == TextBlinkTimer) {
            if (hasBlinkingText_ && !IsIconic(window_)) {
                textBlink_ = !textBlink_;
                redraw();
            }
        } else if (wparam == SearchTimer) {
            if (searching() && terminal()) {
                if (auto result = terminal()->advanceSearch()) showSearchResult(std::move(result));
            }
            else resetSearch();
        } else if (wparam == ReapTimer) {
            std::erase_if(retired_, [](const auto& session) { return session->finished(); });
            const bool delayed = std::any_of(retired_.begin(), retired_.end(),
                                             [](const auto& session) { return session->shutdownOverdue(); });
            const bool wasDelayed = std::exchange(shutdownWarning_, delayed);
            if (delayed && !wasDelayed) {
                OutputDebugStringW(L"Still Terminal: ConPTY shutdown exceeded five seconds.\n");
                if (!destroyed_) {
                    MessageBeep(MB_ICONWARNING);
                }
            }
            if (delayed != wasDelayed && !destroyed_) redraw();
            if (delayed && destroyed_ && closingWindows == windows) {
                TerminateProcess(GetCurrentProcess(), ERROR_TIMEOUT);
            }
            if (retired_.empty()) {
                reapFallback_ = shutdownWarning_ = false;
                KillTimer(window_, ReapTimer);
                if (destroyed_) DestroyWindow(window_);
            }
        }
        return 0;
    case WM_MOUSEMOVE:
        if (captionPressed_ >= 0) {
            captionHot_ = captionAt({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
            redraw();
        } else move({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
        return 0;
    case WM_MOUSELEAVE: hover_ = {-1, -1}; redraw(); return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN:
        click({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}, message == WM_RBUTTONDOWN ? GHOSTTY_MOUSE_BUTTON_RIGHT :
              message == WM_MBUTTONDOWN ? GHOSTTY_MOUSE_BUTTON_MIDDLE : GHOSTTY_MOUSE_BUTTON_LEFT,
              message == WM_LBUTTONDBLCLK);
        return 0;
    case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP:
        if (message == WM_LBUTTONUP && captionPressed_ >= 0) {
            int button = captionPressed_;
            bool commit = captionAt({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}) == button;
            ReleaseCapture();
            if (commit) {
                if (button == 2) PostMessageW(window_, WM_CLOSE, 0, 0);
                else ShowWindow(window_, button == 0 ? SW_MINIMIZE : IsZoomed(window_) ? SW_RESTORE : SW_MAXIMIZE);
            }
            return 0;
        }
        release({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}, message == WM_RBUTTONUP ? GHOSTTY_MOUSE_BUTTON_RIGHT :
                message == WM_MBUTTONUP ? GHOSTTY_MOUSE_BUTTON_MIDDLE : GHOSTTY_MOUSE_BUTTON_LEFT);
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
    case WM_ACTIVATE:
        activated_ = LOWORD(wparam) != WA_INACTIVE;
        if (!activated_) {
            cancelDrag();
            releaseKeys();
        }
        if (activated_ && !tabs_.empty()) tabs_[active_].attention = false;
        if (terminal()) terminal()->focus(activated_ && GetFocus() == window_);
        redraw();
        break;
    case WM_SETFOCUS: case WM_KILLFOCUS:
        if (message == WM_KILLFOCUS) releaseKeys();
        if (terminal()) terminal()->focus(activated_ && message == WM_SETFOCUS);
        blink_ = true;
        redraw();
        break;
    case WM_COMMAND:
        if (LOWORD(wparam) == SearchInput && HIWORD(wparam) == EN_CHANGE) {
            resetSearch();
            redraw();
        }
        if (LOWORD(wparam) == SearchNext) search(false);
        if (LOWORD(wparam) == SearchClose) toggleSearch(false);
        return 0;
    case WM_KEYUP: case WM_SYSKEYUP: {
        const auto slot = keySlot(wparam, lparam);
        const auto pressed = std::exchange(pressedKeys_[slot], {});
        if (pendingTextKey_ == slot) pendingTextKey_.reset();
        if (terminal() && pressed.key != GHOSTTY_KEY_UNIDENTIFIED)
            terminal()->key(pressed.key, pressed.mods, GHOSTTY_KEY_ACTION_RELEASE, {}, pressed.codepoint);
        break;
    }
    case WM_CHAR: case WM_SYSCHAR: {
        auto character = static_cast<wchar_t>(wparam);
        if (character < L' ' || character == 0x7f) return 0;
        const auto scan = keyScan(lparam);
        if (IS_HIGH_SURROGATE(character)) {
            highSurrogate_ = character;
            surrogateScan_ = scan;
            return 0;
        }
        wchar_t text[]{character, 0};
        size_t length = 1;
        const auto leading = std::exchange(highSurrogate_, L'\0');
        if (IS_LOW_SURROGATE(character)) {
            if (!leading || surrogateScan_ != scan) return 0;
            text[0] = leading;
            text[1] = character;
            length = 2;
        }
        if (pendingTextKey_ && (!scan || scan == *pendingTextKey_)) {
            sendKey(*pendingTextKey_, textPhysical_, textMods_, textAction_, textBase_, narrow({text, length}));
            return 0;
        }
        if (!scan && message == WM_CHAR) insertText({text, length});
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
        imeComposing_ = true;
        imeSession_ = terminal() ? terminal()->id() : 0;
        pendingTextKey_.reset();
        highSurrogate_ = 0;
        updateIme();
        break;
    case WM_IME_ENDCOMPOSITION: imeComposing_ = false; imeSession_ = 0; break;
    case WM_IME_COMPOSITION:
        updateIme();
        if (lparam & GCS_RESULTSTR) {
            if (auto context = terminal() && terminal()->id() == imeSession_ ? ImmGetContext(window_) : nullptr) {
                LONG size = ImmGetCompositionStringW(context, GCS_RESULTSTR, nullptr, 0);
                if (size > 0) {
                    std::wstring text(size / sizeof(wchar_t), L'\0');
                    if (ImmGetCompositionStringW(context, GCS_RESULTSTR, text.data(), size) == size)
                        insertText(text);
                }
                ImmReleaseContext(window_, context);
            }
            lparam &= ~GCS_RESULTSTR;
        }
        break;
    case WM_CLOSE:
        if (!destroyed_) {
            destroyed_ = true;
            ++closingWindows;
            if (shellPopup_) shellPopup_->close(false);
            beginSessionSwitch();
            ShowWindow(window_, SW_HIDE);
            for (auto& tab : tabs_) retire(std::move(tab.root));
            tabs_.clear();
            if (retired_.empty()) DestroyWindow(window_);
        }
        return 0;
    case WM_DESTROY:
        if (destroyed_) --closingWindows;
        if (counted_ && --windows == 0) PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window_, message, wparam, lparam);
}

LRESULT CALLBACK Window::procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* self = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        auto& owner = *static_cast<std::unique_ptr<Window>*>(create->lpCreateParams);
        self = owner.get();
        SetLastError(0);
        if (!SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self)) && GetLastError())
            return FALSE;
        owner.release();
        self->window_ = window;
        self->accessibility_->window = window;
    }
    if (!self) return DefWindowProcW(window, message, wparam, lparam);
    if (message == WM_NCDESTROY) {
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        self->accessibility_->window = nullptr;
        delete self;
        return DefWindowProcW(window, message, wparam, lparam);
    }
    try {
        return self->handle(message, wparam, lparam);
    } catch (...) {
        OutputDebugStringW(L"Still Terminal: window message processing failed.\n");
        if (message == WM_CREATE) return -1;
        if (message == WM_PAINT) {
            self->graphics_.resetDevice();
            return 0;
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }
}

BOOL CALLBACK Window::maintainTimers(HWND window, LPARAM fallback) {
    if (reinterpret_cast<WNDPROC>(GetClassLongPtrW(window, GCLP_WNDPROC)) != procedure) return TRUE;
    auto* state = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!state) return TRUE;
    if (state->frameFallbackAt_ && state->frameFallbackAt_ <= GetTickCount64()) {
        state->frameFallbackAt_ = 0;
        SendMessageW(window, WM_TIMER, FrameDeadlineTimer, 0);
    }
    if (state->reapFallback_ || (state->destroyed_ && !state->retired_.empty()))
        SendMessageW(window, WM_TIMER, ReapTimer, 0);
    state = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (state && (state->reapFallback_ || state->frameFallbackAt_))
        *reinterpret_cast<bool*>(fallback) = true;
    return TRUE;
}

HWND createWindow(std::wstring directory) {
    if (!Terminal::hasCapacity()) { MessageBeep(MB_ICONWARNING); return nullptr; }
    auto state = std::make_unique<Window>(std::move(directory));
    UINT dpi = GetDpiForSystem();
    int width = MulDiv(940, dpi, 96), height = MulDiv(580, dpi, 96);
    POINT pointer{};
    GetCursorPos(&pointer);
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    RECT work{};
    if (GetMonitorInfoW(MonitorFromPoint(pointer, MONITOR_DEFAULTTOPRIMARY), &monitor))
        work = monitor.rcWork;
    else SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int x = work.left + std::max(0L, (work.right - work.left - width) / 2);
    const int y = work.top + std::max(0L, (work.bottom - work.top - height) / 2);
    // An overlapped window implicitly receives WS_CAPTION. Use a resizable popup as the taskbar window.
    constexpr DWORD style = WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_CLIPCHILDREN;
    return CreateWindowExW(WS_EX_APPWINDOW, ClassName, L"Still Terminal", style,
                           x, y, width, height, nullptr, nullptr, instance, &state);
}

void openWindow(std::wstring directory) {
    if (const HWND window = createWindow(std::move(directory))) {
        ShowWindow(window, SW_SHOWNORMAL);
        UpdateWindow(window);
    }
}

#ifdef STILL_WINDOW_TESTS
#include "window_scenarios.inl"
#endif
}

int WINAPI wWinMain(_In_ HINSTANCE module, _In_opt_ HINSTANCE, _In_ PWSTR arguments, _In_ int) try {
    if (std::wstring_view(arguments) == L"--check-dependencies") return checkVt() && checkConpty() ? 0 : 1;
    if (benchmarkEnabled()) benchmarkEvent(L"entry");
    instance = module;
#ifdef STILL_WINDOW_TESTS
    const bool simulateTimeout = std::wstring_view(arguments) == L"--shutdown-timeout";
    auto directory = simulateTimeout ? std::optional<std::wstring>(std::in_place)
                                     : launchDirectory(GetCommandLineW());
#else
    auto directory = launchDirectory(GetCommandLineW());
#endif
    if (!directory) {
        MessageBoxW(nullptr, L"Specify an existing folder with Still.exe --working-directory \"folder\".",
                    L"Still Terminal", MB_OK | MB_ICONERROR);
        return 2;
    }
    if (!checkVt()) {
        MessageBoxW(nullptr, L"Still Terminal requires the full libghostty-vt Windows release, version "
                    GHOSTTY_EXPECTED_VERSION L".",
                    L"Still Terminal", MB_OK | MB_ICONERROR);
        return 1;
    }
    if (!checkConpty()) {
        MessageBoxW(nullptr, L"Restore conpty.dll and OpenConsole.exe from the Still Terminal package.",
                    L"Still Terminal", MB_OK | MB_ICONERROR);
        return 1;
    }
    auto icon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    WNDCLASSEXW window{};
    window.cbSize = sizeof(window);
    window.style = CS_DBLCLKS;
    window.lpfnWndProc = Window::procedure;
    window.hInstance = instance;
    window.hIcon = window.hIconSm = icon;
    window.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window.lpszClassName = ClassName;
    if (!RegisterClassExW(&window)) return 1;
#ifdef STILL_WINDOW_TESTS
    return runWindowTests(simulateTimeout);
#else
    openWindow(std::move(*directory));
    if (!windows) return 1;
    MSG message{};
    BOOL status;
    ULONGLONG nextMaintenance = 0;
    for (;;) {
        if ((timerFallback || closingWindows) && GetTickCount64() >= nextMaintenance) {
            nextMaintenance = GetTickCount64() + 100;
            timerFallback = false;
            EnumThreadWindows(GetCurrentThreadId(), Window::maintainTimers, reinterpret_cast<LPARAM>(&timerFallback));
        }
        if (timerFallback || closingWindows) {
            if (!PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                MsgWaitForMultipleObjectsEx(0, nullptr, 100, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                continue;
            }
            status = message.message != WM_QUIT;
        } else {
            status = GetMessageW(&message, nullptr, 0, 0);
        }
        if (status <= 0) break;
        auto root = GetAncestor(message.hwnd, GA_ROOT);
        auto* state = root ? reinterpret_cast<Window*>(GetWindowLongPtrW(root, GWLP_USERDATA)) : nullptr;
        if (state && state->pretranslate(message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return status < 0 ? 1 : static_cast<int>(message.wParam);
#endif
} catch (...) {
    OutputDebugStringW(L"Still Terminal: fatal startup or message-loop error.\n");
    return 1;
}
