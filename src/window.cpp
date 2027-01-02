#include "window.h"
#include "diagnostics.h"
#include "win32_resource.h"
#include "resource.h"

#include <commctrl.h>
#include <commdlg.h>
#include <imm.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <uxtheme.h>
#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <functional>
#include <memory>
#include <utility>
#ifdef STILL_WINDOW_TESTS
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include <wrl/implements.h>

struct GraphicsTestAccess {
    static const std::wstring& font(const Graphics& graphics) { return graphics.font_; }
    static size_t paintedRows(const Graphics& graphics) { return graphics.paintedRows_; }
    static void failInitialize(Graphics& graphics) { graphics.failInitialize_ = true; }
    static void failBegin(Graphics& graphics) { graphics.failBegin_ = true; }
    static void failUpload(Graphics& graphics, bool fail) { graphics.failUpload_ = fail; }
    static void failPresent(Graphics& graphics) { graphics.failPresent_ = true; }
    static auto atlas(const Graphics& graphics) { return graphics.textAtlas_.counters(); }
    static auto atlasPages(const Graphics& graphics) { return graphics.textAtlas_.pageCount(); }
    static void directText(Graphics& graphics, bool value) { graphics.forceDirectText_ = value; }
    static size_t surfaces(const Graphics& graphics) { return graphics.paneSurfaces_.size(); }
    static bool retained(const Graphics& graphics, UINT_PTR session) {
        const auto pane = graphics.paneSurfaces_.find(session);
        return pane != graphics.paneSurfaces_.end() && pane->second.valid;
    }
    static bool sharing(Graphics& a, Graphics& b) {
        const auto draw = [](Graphics& g) { return g.begin(160, 96, 0) && g.end(); };
        if (!draw(a) || !draw(b)) return false;
        const auto device = a.device_;
        const auto swap = a.swap_;
        if ((a.monitor_ == b.monitor_ && device != b.device_) || a.context_ == b.context_ ||
            swap == b.swap_ || a.target_ == b.target_ || a.brush_ == b.brush_) return false;
        failPresent(b);
        if (draw(b) || b.device_ || !draw(a) || device != a.device_ || swap != a.swap_ || !draw(b)) return false;
        const auto forced = b.forceSoftware_;
        b.resetDevice();
        b.preferSoftware();
        if (!draw(b) || !b.device_->software || (!device->software && device == b.device_)) return false;
        b.resetDevice();
        b.forceSoftware_ = forced;
        return draw(b) && draw(a) && swap == a.swap_;
    }

    static bool layers(Graphics& g) {
        const bool backdrop = g.backdrop_;
        const bool experimental = g.experimentalLayers_;
        g.resetDevice();
        g.enableBackdrop(true);
        g.experimentalLayers_ = true;
        using Layer = Graphics::Layer;
        for (UINT width : {160u, 200u}) {
            if (!g.begin(width, 96, 0) || !g.layered()) return false;
            for (auto id : {Layer::Chrome, Layer::Dividers, Layer::Overlay}) {
                if (!g.beginLayer(id, id == Layer::Chrome ? 32 : 96)) return false;
                g.fill({2, 2, 10, 12}, 0xffffff);
                g.endLayer(id);
            }
            if (!g.end()) return false;
        }
        if (!g.begin(200, 96, 0) || !g.end() || g.layers_[2].surface) return false;
        if (!g.begin(200, 96, 0)) return false;
        g.layerResult_ = E_FAIL;
        if (g.end() || !g.begin(200, 96, 0) || g.layered() || !g.end()) return false;
        g.resetDevice();
        g.experimentalLayers_ = experimental;
        g.enableBackdrop(backdrop);
        return true;
    }

    static bool labelCache(Graphics& graphics) {
        Microsoft::WRL::ComPtr<IDWriteTextLayout> hot = graphics.labelLayout(L"Hot", 120, 24, false);
        if (!hot || graphics.labelLayout(L"Hot", 120, 24, true) == hot.Get() ||
            graphics.labelLayout(L"Hot", 100, 24, false) == hot.Get()) return false;
        for (int i = 0; i < 150; ++i) {
            if (!graphics.labelWidth(std::to_wstring(i)) ||
                graphics.labelLayout(L"Hot", 120, 24, false) != hot.Get()) return false;
        }
        if (graphics.labels_.size() != 128) return false;
        const auto scale = graphics.fontScale_;
        if (!graphics.setFont(scale.points, scale.dpi) ||
            graphics.labelLayout(L"Hot", 120, 24, false) != hot.Get()) return false;
        return graphics.setFont(scale.points, scale.dpi + 24) && graphics.labels_.empty() &&
               graphics.setFont(scale.points, scale.dpi);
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
        graphics.device_->d3d->GetImmediateContext(&d3dContext);
        D3D11_TEXTURE2D_DESC description{};
        buffer->GetDesc(&description);
        description.Usage = D3D11_USAGE_STAGING;
        description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        description.BindFlags = description.MiscFlags = 0;
        if (FAILED(graphics.device_->d3d->CreateTexture2D(&description, nullptr, &staging))) return {};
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
    static void delayShutdown(Terminal& terminal, DWORD delay) { terminal.runtime_.shutdownDelay_ = delay; }
    static void failNextTerminalFinalNotification() { Terminal::failNextTerminalFinalNotification_ = true; }
    static bool outputNotificationDeferred(const Terminal& terminal) { return terminal.updates_.deferred(); }
    static void setOutputTime(Terminal& terminal, std::chrono::steady_clock::time_point time) {
        terminal.updates_.setOutputTime(time);
    }
    static bool resizeGrid(Terminal& terminal, uint16_t columns, uint16_t rows, uint32_t width, uint32_t height) {
        return terminal.resizeGrid({columns, rows, width, height});
    }
    static auto requestedSize(Terminal& terminal) {
        return terminal.runtime_.grid_.latest().size;
    }
};
#endif

namespace still {
constexpr wchar_t ClassName[] = L"StillTerminal.Window";
constexpr UINT ShellChosen = WM_APP + 10;
constexpr UINT TerminalMenuChosen = WM_APP + 11;
constexpr UINT QuerySessions = WM_APP + 75, ActivateSession = WM_APP + 76;
constexpr ULONG_PTR SessionListVersion = 0x53544c31;
struct SessionEntry {
    UINT_PTR id;
    ULONGLONG lastFocused;
    unsigned attention;
    wchar_t label[768];
};

constexpr UINT PickerChosen = WM_APP + 74;
constexpr UINT HistoryAnchor = WM_APP + 73;

static void clearDesktopNotification(HWND window) {
    KillTimer(window, DesktopNotificationTimer);
    NOTIFYICONDATAW icon{sizeof(icon)};
    icon.hWnd = window;
    Shell_NotifyIconW(NIM_DELETE, &icon);
}

static void showDesktopNotification(HWND window, const Terminal::DesktopNotification& notice) {
    const auto copyText = [](auto& field, std::wstring_view text) {
        auto length = std::min(text.size(), std::size(field) - 1);
        if (length && IS_HIGH_SURROGATE(text[length - 1])) --length;
        std::copy_n(text.begin(), length, field);
    };
    NOTIFYICONDATAW icon{sizeof(icon)};
    icon.hWnd = window;
    icon.uFlags = NIF_INFO | NIF_ICON | NIF_TIP;
    icon.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_STILL));
    icon.dwInfoFlags = NIIF_INFO | NIIF_RESPECT_QUIET_TIME;
    copyText(icon.szTip, L"Still Terminal");
    copyText(icon.szInfoTitle, notice.title.empty() || notice.body.empty() ?
             std::wstring_view(L"Still Terminal") : notice.title);
    copyText(icon.szInfo, notice.body.empty() ? notice.title : notice.body);
    if (Shell_NotifyIconW(NIM_MODIFY, &icon) || Shell_NotifyIconW(NIM_ADD, &icon)) {
        if (!SetTimer(window, DesktopNotificationTimer, 30000, nullptr)) clearDesktopNotification(window);
    }
}
constexpr WPARAM DirectoryBase = std::size(commandRegistry);
constexpr WPARAM ManageProfiles = static_cast<WPARAM>(-1);
constexpr WPARAM LaunchCodex = static_cast<WPARAM>(-2);
constexpr WPARAM LaunchClaude = static_cast<WPARAM>(-3);
constexpr WPARAM ShowSettings = static_cast<WPARAM>(-4);
constexpr WPARAM CheckUpdates = static_cast<WPARAM>(-6);
constexpr WPARAM OpenUpdate = static_cast<WPARAM>(-7);
constexpr WPARAM ShowAbout = static_cast<WPARAM>(-8);

static ShortcutAction shellAction(WPARAM item) {
    switch (item) {
    case ShowSettings: return ShortcutAction::OpenConfig;
    case CheckUpdates: return ShortcutAction::Updates;
    case OpenUpdate: return ShortcutAction::Release;
    case ShowAbout: return ShortcutAction::About;
    case ManageProfiles: return ShortcutAction::Profiles;
    default: return ShortcutAction::LaunchProfile;
    }
}

struct PopupMenu {
    struct Item {
        std::wstring label;
        WPARAM command;
        bool enabled = true;
        std::wstring shortcut;
        ULONGLONG lastFocused = 0;
        bool checked = false;
    };

    PopupMenu(UINT dpi, const Config& config, UINT commandMessage, LPARAM commandContext = 0)
        : PopupMenu(dpi, ChromePalette(config, highContrastEnabled()), commandMessage, commandContext) {}

    PopupMenu(UINT dpi, const ChromePalette& colors, UINT commandMessage, LPARAM commandContext = 0) : dpi(dpi),
        commandMessage(commandMessage), commandContext(commandContext), palette(colors),
        surface(winColor(palette.panel)), highlight(winColor(palette.selected)),
        text(winColor(palette.ink)), edge(winColor(palette.edge)),
        highlightedText(winColor(palette.selectedInk)), disabledText(winColor(palette.disabled)) {
        LOGFONTW font{};
        font.lfHeight = -scale(ChromeMetrics::textSize);
        font.lfWeight = FW_NORMAL;
        wcscpy_s(font.lfFaceName, ChromeMetrics::textFace);
        regular = CreateFontIndirectW(&font);
        brush = CreateSolidBrush(surface);
    }

    ~PopupMenu() {
        if (window) DestroyWindow(window);
        if (brush) DeleteObject(brush);
        if (regular) DeleteObject(regular);
    }

    void append(std::wstring label, WPARAM command, bool isDefault = false, bool enabled = true,
                std::wstring shortcut = {}) {
        if (isDefault && enabled) defaultIndex = static_cast<int>(items.size());
        items.push_back({std::move(label), command, enabled, std::move(shortcut)});
    }

    int scale(int dip) const { return pixels(dip, dpi); }

    int width(HWND parent) const {
        if (history) return scale(commandMessage == PickerChosen &&
            commandContext == static_cast<LPARAM>(ShortcutAction::Sessions) ? 640 : 490);
        LONG content = 0;
        if (const auto dc = GetDC(parent)) {
            const auto previous = SelectObject(dc, regular);
            for (const auto& item : items) {
                SIZE size{};
                GetTextExtentPoint32W(dc, item.label.c_str(), static_cast<int>(item.label.size()), &size);
                SIZE hint{};
                if (!item.shortcut.empty()) {
                    GetTextExtentPoint32W(dc, item.shortcut.c_str(), static_cast<int>(item.shortcut.size()), &hint);
                    hint.cx += scale(28);
                }
                content = std::max(content, size.cx + hint.cx);
            }
            SelectObject(dc, previous);
            ReleaseDC(parent, dc);
        }
        return std::clamp(static_cast<int>(content) + scale(commandMessage == ShellChosen ? 48 : 32), scale(166), scale(340));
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
        const auto& item = items[draw.itemID];
        const bool selected = item.enabled && (draw.itemState & ODS_SELECTED) != 0;
        const auto dc = draw.hDC;
        RECT row = draw.rcItem;
        FillRect(dc, &row, brush);
        const int saved = SaveDC(dc);
        if (!saved) return;
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(NULL_PEN));
        const auto colorBrush = reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH));
        if (draw.itemID == dividerIndex || std::ranges::find(dividers, draw.itemID) != dividers.end()) {
            const RECT divider{row.left + scale(ChromeMetrics::gap), row.top, row.right - scale(ChromeMetrics::gap), row.top + 1};
            SetDCBrushColor(dc, edge);
            FillRect(dc, &divider, colorBrush);
        }
        if (selected) {
            SetDCBrushColor(dc, highlight);
            const int radius = scale(8);
            RoundRect(dc, row.left + scale(3), row.top + scale(1), row.right - scale(3), row.bottom - scale(1),
                      radius, radius);
        }
        SelectObject(dc, regular);
        if (item.checked || (commandMessage == ShellChosen && static_cast<int>(draw.itemID) == defaultIndex)) {
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, selected ? highlightedText : text);
            auto mark = row;
            mark.left += scale(8);
            DrawTextW(dc, L"✓", -1, &mark, DT_SINGLELINE | DT_VCENTER);
        }
        row.left += scale(commandMessage == ShellChosen || item.checked ? 26 : 14);
        row.right -= scale(10);
        SetTextColor(dc, item.enabled ? (selected ? highlightedText : text) : disabledText);
        SetBkMode(dc, TRANSPARENT);
        auto labelRow = row;
        if (!item.shortcut.empty()) {
            SIZE size{};
            GetTextExtentPoint32W(dc, item.shortcut.c_str(), static_cast<int>(item.shortcut.size()), &size);
            labelRow.right -= size.cx + scale(10);
        }
        DrawTextW(dc, item.label.c_str(), static_cast<int>(item.label.size()), &labelRow,
                  DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        if (!item.shortcut.empty()) {
            row.right -= scale(4);
            if (item.enabled && !selected) SetTextColor(dc, winColor(palette.muted));
            DrawTextW(dc, item.shortcut.c_str(), -1, &row, DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
        }
        RestoreDC(dc, saved);
    }

    bool create(HWND parent, POINT anchor, const wchar_t* title, int aboveGap = 0);
    bool show(HWND parent, POINT anchor, const wchar_t* title, int aboveGap = 0);
    void close(bool restoreFocus);
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK listProcedure(HWND list, UINT message, WPARAM wparam, LPARAM lparam,
                                          UINT_PTR id, DWORD_PTR data);

    HWND owner{}, window{}, list{};
    UINT dpi;
    UINT commandMessage;
    LPARAM commandContext;
    LPARAM ticket = 0;
    LPARAM generation = 0;
    UINT_PTR session = 0;
    WindowId destination{};
    bool output = false;
    ChromePalette palette;
    COLORREF surface, highlight, text, edge, highlightedText, disabledText;
    HBRUSH brush{};
    HFONT regular{};
    int defaultIndex = -1;
    std::vector<size_t> dividers;
    size_t dividerIndex = SIZE_MAX;
    std::vector<Item> items;
    bool history = false, userSelected = false;
    std::vector<Item> options;
    std::wstring prompt;
    std::vector<std::pair<HWND, UINT_PTR>> sessions;

    bool matches(std::wstring_view label) const {
        size_t pos = 0;
        for (auto ch : query) {
            if (ch == L' ') continue;
            while (pos < label.size() && towlower(label[pos]) != towlower(ch)) ++pos;
            if (pos == label.size()) return false;
            ++pos;
        }
        return true;
    }

    int firstEnabled() const {
        for (int i = 1; i < static_cast<int>(items.size()); ++i)
            if (items[i].enabled) return i;
        return -1;
    }
    std::vector<std::wstring> commands;
    std::wstring query;
    int choice = 0;
    int maxRows = 0;

    void rankSessions() {
        std::stable_sort(options.begin(), options.end(), [](const auto& a, const auto& b) {
            if ((a.shortcut == L"Attention") != (b.shortcut == L"Attention")) return a.shortcut == L"Attention";
            if ((a.shortcut == L"Current") != (b.shortcut == L"Current")) return b.shortcut == L"Current";
            return a.lastFocused > b.lastFocused;
        });
    }

    void filterHistory() {
        const auto previous = list && userSelected ? SendMessageW(list, LB_GETCURSEL, 0, 0) : LB_ERR;
        const auto keep = static_cast<size_t>(previous) < items.size() ? items[previous].command : 0;
        items.clear();
        if (commandMessage == PickerChosen) {
            append(prompt + query, 0, false, false);
            if (commandContext == static_cast<LPARAM>(ShortcutAction::RenameTab)) {
                append(query.empty() ? L"Restore automatic title" : L"Use this title", 1);
            } else {
                for (const auto& item : options)
                    if (matches(item.label) || (commandContext == static_cast<LPARAM>(ShortcutAction::Palette) &&
                        matches(shortcutName(item.command)))) items.push_back(item);
            }
        } else append(query.empty() ? L"Search history…" : L"History   " + query, 0, false, false);
        for (size_t i = 0; i < commands.size(); ++i) {
            const auto& label = commands[i];
            if (query.empty() || FindStringOrdinal(FIND_FROMSTART, label.c_str(), -1, query.c_str(), -1, TRUE) >= 0)
                append(label, i + 100);
        }
        if (items.size() == 1) {
            const bool sessionPicker = commandMessage == PickerChosen && commandContext == static_cast<LPARAM>(ShortcutAction::Sessions);
            append(sessionPicker ? L"No matching sessions" : L"No matching commands", 0, false, false);
        }
        if (!list) return;
        SendMessageW(list, WM_SETREDRAW, FALSE, 0);
        SendMessageW(list, LB_RESETCONTENT, 0, 0);
        for (const auto& item : items)
            SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item.label.c_str()));
        const int rows = std::min(maxRows, static_cast<int>(items.size()));
        const int height = rows * scale(ChromeMetrics::compactHeight);
        RECT area{};
        GetClientRect(window, &area);
        constexpr auto flags = SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE;
        SetWindowPos(window, nullptr, 0, 0, area.right, height + 2 * scale(4), flags);
        SetWindowPos(list, nullptr, 0, 0, area.right - 2 * scale(4), height, flags);
        int selected = firstEnabled();
        if (keep) {
            const auto found = std::ranges::find(items, keep, &Item::command);
            if (found != items.end()) selected = static_cast<int>(found - items.begin());
        }
        SendMessageW(list, LB_SETCURSEL, selected, 0);
        SendMessageW(list, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(list, nullptr, FALSE);
    }
};

std::shared_ptr<PopupMenu> openEditMenu(HWND edit, POINT anchor, const ChromePalette& palette) {
    SetFocus(edit);
    if (anchor.x == -1 && anchor.y == -1) {
        RECT format{};
        SendMessageW(edit, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&format));
        POINT caret{};
        if (!GetCaretPos(&caret)) caret = {format.left, format.top};
        anchor = {caret.x, std::min(format.bottom, caret.y + pixels(18, GetDpiForWindow(edit)))};
        ClientToScreen(edit, &anchor);
    }
    const auto style = GetWindowLongPtrW(edit, GWL_STYLE);
    const bool writable = !(style & ES_READONLY);
    DWORD start{}, end{};
    SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    const bool selected = start != end;
    const bool canCopy = selected && !(style & ES_PASSWORD);
    auto menu = std::make_shared<PopupMenu>(GetDpiForWindow(edit), palette, EditMenuChosen);
    menu->append(L"Undo", WM_UNDO, false, writable && SendMessageW(edit, EM_CANUNDO, 0, 0), L"Ctrl+Z");
    menu->append(L"Cut", WM_CUT, false, writable && canCopy, L"Ctrl+X");
    menu->append(L"Copy", WM_COPY, canCopy, canCopy, L"Ctrl+C");
    menu->append(L"Paste", WM_PASTE, false, writable && IsClipboardFormatAvailable(CF_UNICODETEXT), L"Ctrl+V");
    menu->append(L"Delete", WM_CLEAR, false, writable && selected, L"Del");
    menu->dividerIndex = menu->items.size();
    menu->append(L"Select all", EM_SETSEL, false, end - start < static_cast<DWORD>(GetWindowTextLengthW(edit)), L"Ctrl+A");
    if (!menu->show(edit, anchor, L"Edit")) return {};
    return menu;
}

bool PopupMenu::create(HWND parent, POINT anchor, const wchar_t* title, int aboveGap) {
    if (!brush || !regular || items.empty()) return false;
    constexpr wchar_t name[] = L"StillTerminal.PopupMenu";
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
    const int row = scale(ChromeMetrics::compactHeight), inset = scale(4);
    const int visible = std::clamp<int>((work.bottom - work.top - 2 * inset) / row, 1,
                                        history ? std::clamp<int>(static_cast<int>(commands.size() + options.size()) + 1,
                                            commandMessage == PickerChosen ? 9 : 2, 9)
                                                : static_cast<int>(items.size()));
    const bool scroll = commandMessage == PickerChosen || visible < static_cast<int>(history ? commands.size() + options.size() + 1 : items.size());
    maxRows = visible;
    const int height = std::min(visible, static_cast<int>(items.size())) * row + 2 * inset;
    const int widthPx = std::min<int>(width(parent) + (scroll ? GetSystemMetricsForDpi(SM_CXVSCROLL, dpi) : 0),
                                      work.right - work.left);
    anchor.x = std::clamp<LONG>(anchor.x, work.left, work.right - widthPx);
    if (anchor.y + visible * row + 2 * inset > work.bottom) anchor.y -= visible * row + 2 * inset + aboveGap;
    anchor.y = std::clamp<LONG>(anchor.y, work.top, std::max(work.top, work.bottom - height));
    owner = parent;
    window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_COMPOSITED, name, title, WS_POPUP | WS_CLIPCHILDREN,
                             anchor.x, anchor.y, widthPx, height, parent, nullptr, instance, this);
    if (!window) return false;
    const DWORD style = WS_CHILD | WS_VISIBLE | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT;
    list = CreateWindowExW(0, L"LISTBOX", title, style, inset, inset, widthPx - 2 * inset,
                           height - 2 * inset, window, nullptr, instance, nullptr);
    if (!list || !SetWindowSubclass(list, listProcedure, 1, reinterpret_cast<DWORD_PTR>(this))) {
        DestroyWindow(window);
        return false;
    }
    if (scroll) styleChromeScroll(list, palette, ScrollControl::Menu);
    SendMessageW(list, WM_SETFONT, reinterpret_cast<WPARAM>(regular), FALSE);
    SendMessageW(list, LB_SETITEMHEIGHT, 0, row);
    for (const auto& item : items) {
        if (SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item.label.c_str())) < 0) {
            DestroyWindow(window);
            return false;
        }
    }
    return true;
}

bool PopupMenu::show(HWND parent, POINT anchor, const wchar_t* title, int aboveGap) {
    if (!create(parent, anchor, title, aboveGap)) return false;
    ShowWindow(window, SW_SHOW);
    if (history) {
        SendMessageW(list, LB_SETCURSEL, firstEnabled(), 0);
        if (GetForegroundWindow() != window) {
            DestroyWindow(window);
            return false;
        }
    }
    SetFocus(list);
    return true;
}

void PopupMenu::close(bool restoreFocus) {
    if (window) DestroyWindow(window);
    if (restoreFocus && IsWindowVisible(owner)) SetFocus(owner);
}

LRESULT CALLBACK PopupMenu::procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, 0, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* popup = reinterpret_cast<PopupMenu*>(GetWindowLongPtrW(window, 0));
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

LRESULT CALLBACK PopupMenu::listProcedure(HWND list, UINT message, WPARAM wparam, LPARAM lparam,
                                           UINT_PTR id, DWORD_PTR data) {
    auto& popup = *reinterpret_cast<PopupMenu*>(data);
    if (popup.history && message == WM_CHAR) {
        if (wparam == VK_BACK && !popup.query.empty()) {
            popup.query.pop_back();
            if (!popup.query.empty() && IS_HIGH_SURROGATE(popup.query.back())) popup.query.pop_back();
        } else if (wparam >= 32 && popup.query.size() < (popup.commandMessage == PickerChosen ? 128u : 4096u)) {
            popup.query.push_back(static_cast<wchar_t>(wparam));
        } else return 0;
        popup.userSelected = false;
        popup.filterHistory();
        return 0;
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(list, listProcedure, id);
    if (message == WM_KEYDOWN && wparam == VK_ESCAPE) {
        popup.close(true);
        return 0;
    }
    if (message == WM_KEYDOWN && (wparam == VK_UP || wparam == VK_DOWN || wparam == VK_HOME || wparam == VK_END)) {
        popup.userSelected = true;
        const int count = static_cast<int>(popup.items.size());
        const int step = wparam == VK_UP || wparam == VK_END ? -1 : 1;
        auto index = static_cast<int>(SendMessageW(list, LB_GETCURSEL, 0, 0));
        if (wparam == VK_HOME || wparam == VK_END || index == LB_ERR) index = step > 0 ? -1 : count;
        for (index += step; index >= 0 && index < count; index += step) {
            if (!popup.items[index].enabled) continue;
            SendMessageW(list, LB_SETCURSEL, index, 0);
            break;
        }
        return 0;
    }
    const bool clicked = message == WM_LBUTTONUP || message == WM_RBUTTONUP;
    if (message == WM_MOUSEMOVE || clicked) {
        popup.userSelected = true;
        const auto hit = SendMessageW(list, LB_ITEMFROMPOINT, 0, lparam);
        if (!HIWORD(hit)) {
            const auto index = LOWORD(hit);
            if (index >= popup.items.size() || !popup.items[index].enabled) {
                SendMessageW(list, LB_SETCURSEL, index, 0);
                if (clicked && GetCapture() == list) ReleaseCapture();
                return 0;
            }
            if (index != SendMessageW(list, LB_GETCURSEL, 0, 0)) SendMessageW(list, LB_SETCURSEL, index, 0);
        }
        if (clicked && HIWORD(hit)) return DefSubclassProc(list, message, wparam, lparam);
    } else if (message != WM_KEYDOWN || wparam != VK_RETURN) {
        return DefSubclassProc(list, message, wparam, lparam);
    }
    if (message == WM_MOUSEMOVE) return DefSubclassProc(list, message, wparam, lparam);
    auto selected = SendMessageW(list, LB_GETCURSEL, 0, 0);
    if (selected == LB_ERR && popup.commandMessage == EditMenuChosen) return 0;
    if (selected == LB_ERR) selected = std::max(0, popup.defaultIndex);
    if (static_cast<size_t>(selected) >= popup.items.size() || !popup.items[selected].enabled) return 0;
    const auto owner = popup.owner;
    const auto commandMessage = popup.commandMessage;
    const auto commandContext = popup.ticket ? popup.ticket : popup.commandContext;
    const auto command = popup.items[selected].command;
    if (popup.history && commandMessage != PickerChosen) {
        popup.choice = static_cast<int>(command);
        popup.close(false);
        return 0;
    }
    popup.close(true);
    PostMessageW(owner, commandMessage, command, commandContext);
    return 0;
}

int runHistoryPicker() {
    const auto pipe = GetStdHandle(STD_INPUT_HANDLE);
    if (GetFileType(pipe) != FILE_TYPE_PIPE) return 1;
    std::string input;
    char buffer[8192];
    DWORD count = 0;
    while (ReadFile(pipe, buffer, sizeof(buffer), &count, nullptr) && count) {
        if (input.size() + count > 8 * 1024 * 1024) return 1;
        input.append(buffer, count);
    }
    const auto parent = GetForegroundWindow();
    wchar_t name[64]{};
    if (!GetClassNameW(parent, name, 64) || wcscmp(name, ClassName)) return 1;
    DWORD_PTR position = 0;
    if (!SendMessageTimeoutW(parent, HistoryAnchor, 0, 0, SMTO_ABORTIFHUNG, 500, &position) || !position) return 1;
    std::wstring error;
    PopupMenu menu(GetDpiForWindow(parent), readStartupConfig(error), 0);
    menu.history = true;
    std::string_view lines(input);
    bool first = true;
    while (!lines.empty()) {
        const auto end = lines.find('\n');
        if (end == lines.npos || menu.commands.size() >= 32768) return 1;
        auto label = widen(lines.substr(0, end));
        if (!label.empty() && label.back() == '\r') label.pop_back();
        if (first) menu.query = std::move(label);
        else menu.commands.push_back(std::move(label));
        first = false;
        lines.remove_prefix(end + 1);
    }
    menu.filterHistory();
    POINT anchor{GET_X_LPARAM(position), GET_Y_LPARAM(position)};
    if (GetForegroundWindow() != parent || !menu.show(parent, anchor, L"Command History", menu.scale(22))) return 1;
    MSG message{};
    while (menu.window && GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return menu.choice;
}

const wchar_t* recoveryLabel(RecoveryAction action) {
    switch (action) {
    case RecoveryAction::LocateBash: return L"Locate Git Bash…";
    case RecoveryAction::ChooseFolder: return L"Choose Folder…";
    case RecoveryAction::Restart: return L"Restart Shell";
    }
    return L"Restart Shell";
}

// Only exchange session labels with other windows from the same Still executable.
static bool peerWindow(HWND handle) {
    wchar_t name[64]{};
    DWORD pid{};
    if (!GetClassNameW(handle, name, 64) || wcscmp(name, ClassName) || !IsWindowVisible(handle) ||
        !GetWindowThreadProcessId(handle, &pid) || pid == GetCurrentProcessId()) return false;
    const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    std::wstring peer(4096, L'\0'), self(4096, L'\0');
    DWORD length = static_cast<DWORD>(peer.size());
    const bool same = QueryFullProcessImageNameW(process, 0, peer.data(), &length) &&
        GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size())) == length &&
        !_wcsicmp(self.c_str(), peer.c_str());
    CloseHandle(process);
    return same;
}

// A short-lived view of the menu inputs. The popup and its selection context
// survive message dispatch in MenuState. No controller retains a Window.
class MenuController {
public:
    using Query = std::function<CommandState(ShortcutAction, const CommandArgs&)>;
    MenuController(MenuState& state, HWND owner, UINT dpi, const Config& config,
                   const std::vector<ShortcutBinding>& bindings, const ConfigStatus& status,
                   UINT_PTR& sequence, SessionId session, Query query) :
        state_(state), window_(owner), dpi_(dpi), config_(config), bindings_(bindings),
        status_(status), sequence_(sequence), session_(session), commandState(std::move(query)) {}

    void prepareMenu(PopupMenu& menu);
    void populateCommands(PopupMenu& menu);
    void populateShellMenu(PopupMenu& popup, bool hasBash, bool hasPowerShell7, bool hasCodex = false,
                           bool hasClaude = false, bool hasPowerShell7Alias = false) const;
    void openPicker(ShortcutAction mode, const std::function<void(PopupMenu&)>& collect);
    void openShellMenu(POINT anchor, std::wstring_view version);
    void openTerminalMenu(POINT screenPoint, const ViewerImage& image, bool output);
    void openDirectories(const std::vector<std::wstring>& recent);
    std::unique_ptr<PopupMenu> takeChoice(UINT message, WPARAM command, LPARAM ticket, bool active);
    static void collectSessions(PopupMenu& menu, HWND owner, Workspace& workspace, bool local);
    void reply(HWND requester, Workspace& workspace, const ChromePalette& palette);
    bool receive(HWND peer, const COPYDATASTRUCT* data);

private:
    int scale(int dip) const { return pixels(dip, dpi_); }
    MenuState& state_;
    HWND window_;
    UINT dpi_;
    const Config& config_;
    const std::vector<ShortcutBinding>& bindings_;
    const ConfigStatus& status_;
    UINT_PTR& sequence_;
    SessionId session_;
    Query commandState;
};

MenuController Window::menus() {
    return {menu_, window_, dpi_, config_, bindings_, manager_.configStatus, manager_.menuSequence,
            terminal() ? terminal()->id() : 0,
            [this](ShortcutAction action, const CommandArgs& args) { return commandState(action, args); }};
}

std::unique_ptr<PopupMenu> MenuController::takeChoice(UINT message, WPARAM command, LPARAM ticket, bool active) {
    auto& popup = state_.popup;
    if (!popup || popup->commandMessage != message || popup->ticket != ticket || popup->window) return {};
    auto choice = std::move(popup);
    if (!active || choice->generation != status_.generation || !session_ || session_ != choice->session ||
        !std::ranges::any_of(choice->items, [&](const auto& item) {
            return item.enabled && item.command == command;
        })) return {};
    return choice;
}

void MenuController::collectSessions(PopupMenu& menu, HWND owner, Workspace& workspace, bool local) {
    size_t number = 0;
    for (auto& tab : workspace.tabs()) {
        ++number;
        size_t paneIndex = 0;
        visitLeaves(*tab.root, [&](Pane& pane) {
            auto& term = *pane.terminal;
            auto dir = term.inheritedDirectory(true);
            const auto& title = tab.customTitle.empty() ? term.title() : tab.customTitle;
            auto label = std::to_wstring(number) + L"." + std::to_wstring(++paneIndex) + L"   " + title;
            if (title != shellName(term.shell())) label += std::wstring(L"   ·   ") + shellName(term.shell());
            label += L"   " +
                (!dir.path.empty() ? dir.path : !dir.previous.empty() ? dir.previous : dir.fallback.value_or(L""));
            menu.sessions.emplace_back(owner, term.id());
            const bool attention = pane.notificationPending ||
                term.programSummary().command == ProgramStatus::CommandState::Failed;
            menu.options.push_back({std::move(label), menu.sessions.size(), true,
                                    attention ? L"Attention" : local && &pane == workspace.focus() ? L"Current" : L"", pane.lastFocused});
        });
    }
}

void Window::activateSession(UINT_PTR id) {
    if (!lifecycle_.active() || !IsWindowEnabled(window_)) return;
    const auto& tabs = workspace_.tabs();
    for (size_t i = 0; i < tabs.size(); ++i) {
        if (auto* pane = findSessionPane(*tabs[i].root, id)) {
            selectTab(i);
            focusPane(pane);
            if (IsIconic(window_)) ShowWindow(window_, SW_RESTORE);
            SetForegroundWindow(window_);
            SetFocus(window_);
            return;
        }
    }
}

void MenuController::prepareMenu(PopupMenu& menu) {
    // UI thread only. A second popup can replace a closed one before its posted choice arrives.
    menu.generation = status_.generation;
    menu.ticket = static_cast<LPARAM>(++sequence_);
    menu.session = session_;
}

void MenuController::populateCommands(PopupMenu& menu) {
    auto order = state_.recent;
    for (const auto& entry : commandRegistry) {
        if (entry.context != CommandContext::Menu && entry.action != ShortcutAction::Palette &&
            std::ranges::find(order, entry.action) == order.end()) order.push_back(entry.action);
    }
    for (auto action : order) {
        const auto state = commandState(action, {});
        if (state.destination.handle) menu.destination = state.destination;
        auto hint = state.enabled() ? actionHint(config_.shortcutStyle, bindings_, action) : std::wstring(state.reason);
        menu.options.push_back({std::wstring(commandDefinition(action).label), static_cast<WPARAM>(action),
                                state.enabled(), std::move(hint), 0, state.checked});
    }
    std::stable_partition(menu.options.begin(), menu.options.end(), [](const auto& item) { return item.enabled; });
}

void Window::openPicker(ShortcutAction mode) {
    if (!focus()) return;
    menus().openPicker(mode, [this](PopupMenu& menu) {
        for (auto* owner : WindowManager::snapshot())
            if (!owner->lifecycle_.retiring())
                MenuController::collectSessions(menu, owner->window_, owner->workspace_, owner == this);
    });
}

void MenuController::openPicker(ShortcutAction mode, const std::function<void(PopupMenu&)>& collect) {
    if (state_.popup && state_.popup->window) state_.popup->close(false);
    auto menu = std::make_unique<PopupMenu>(dpi_, config_, PickerChosen, static_cast<LPARAM>(mode));
    prepareMenu(*menu);
    menu->history = true;
    const bool sessions = mode == ShortcutAction::Sessions;
    const bool rename = mode == ShortcutAction::RenameTab;
    const auto title = sessions ? L"Switch session" : rename ? L"Rename tab" : L"Command palette";
    menu->prompt = std::wstring(title) + L"   ›   ";
    if (sessions) {
        collect(*menu);
        menu->rankSessions();
    } else if (!rename) {
        populateCommands(*menu);
    }
    menu->filterHistory();
    RECT client{};
    GetClientRect(window_, &client);
    POINT anchor{(client.right - menu->width(window_)) / 2, scale(ChromeMetrics::captionHeight) + scale(12)};
    ClientToScreen(window_, &anchor);
    if (!menu->show(window_, anchor, title)) return;
    state_.popup = std::move(menu);
    if (sessions) {
        EnumWindows([](HWND peer, LPARAM request) -> BOOL {
            if (peerWindow(peer)) PostMessageW(peer, QuerySessions, static_cast<WPARAM>(request), 0);
            return TRUE;
        }, reinterpret_cast<LPARAM>(window_));
    }
}

void Window::openShellMenu() {
    menus().openShellMenu({chrome_.plus.left, chrome_.shellMenu.bottom + scale(3)}, manager_.availableUpdate());
}

void MenuController::openShellMenu(POINT anchor, std::wstring_view version) {
    if (state_.popup && state_.popup->window) {
        const bool shellMenu = state_.popup->commandMessage == ShellChosen;
        state_.popup->close(true);
        if (shellMenu) return;
    }
    auto popup = std::make_unique<PopupMenu>(dpi_, config_, ShellChosen, status_.generation);
    prepareMenu(*popup);
    const bool powerShell7 = !shellPath(Shell::PowerShell7, config_).empty();
    populateShellMenu(*popup, !shellPath(Shell::Bash, config_).empty(), powerShell7,
                      detectLaunchProfile(CodexProfileName).has_value(), detectLaunchProfile(ClaudeProfileName).has_value(),
                      !powerShell7 && !powerShell7Alias().empty());
    popup->dividers.push_back(popup->items.size());
    const auto append = [&](WPARAM item, std::wstring label = {}) {
        const auto action = shellAction(item);
        if (label.empty()) label = commandDefinition(action).label;
        popup->append(std::move(label), item);
    };
    append(ManageProfiles);
    append(ShowSettings, !status_.warning ? L"Settings…" : L"Settings…  ·  Config error");
    popup->dividers.push_back(popup->items.size());
    if (!version.empty())
        append(OpenUpdate, std::wstring(commandDefinition(ShortcutAction::Release).label) + L" · " + std::wstring(version));
    else append(CheckUpdates);
    append(ShowAbout);
    for (auto& item : popup->items) {
        const auto action = shellAction(item.command);
        const auto state = commandState(action, {.index = item.command});
        item.enabled = state.enabled();
        if (!item.enabled && action == ShortcutAction::Updates) item.label = state.reason;
        else item.shortcut = item.enabled ? actionHint(config_.shortcutStyle, bindings_, action) : std::wstring(state.reason);
    }
    ClientToScreen(window_, &anchor);
    if (popup->show(window_, anchor, L"Choose Launch Profile", scale(32))) state_.popup = std::move(popup);
}

void MenuController::populateShellMenu(PopupMenu& popup, bool hasBash, bool hasPowerShell7, bool hasCodex,
                               bool hasClaude, bool hasPowerShell7Alias) const {
    hasCodex = hasCodex && !findLaunchProfile(config_, CodexProfileName);
    hasClaude = hasClaude && !findLaunchProfile(config_, ClaudeProfileName);
    const bool defaultIsDetectedCodex = hasCodex && (_wcsicmp(config_.defaultProfile.c_str(), CodexProfileName) == 0 ||
                                                     _wcsicmp(config_.defaultProfile.c_str(), L"Codex") == 0);
    const bool defaultIsDetectedClaude = hasClaude && _wcsicmp(config_.defaultProfile.c_str(), ClaudeProfileName) == 0;
    const auto* defaultProfile = findLaunchProfile(config_, config_.defaultProfile);
    const bool hasDefaultProfile = defaultProfile || defaultIsDetectedCodex || defaultIsDetectedClaude;
    auto defaultShell = parseShell(config_.defaultProfile).value_or(config_.shell);
    if ((defaultShell == Shell::Bash && !hasBash) ||
        (defaultShell == Shell::PowerShell7 && !hasPowerShell7 && !hasPowerShell7Alias))
        defaultShell = Shell::PowerShell;
    for (size_t i = 0; i < std::size(BuiltinShells); ++i) {
        const auto shell = BuiltinShells[i];
        if ((shell == Shell::Bash && !hasBash) || (shell == Shell::PowerShell7 && !hasPowerShell7 && !hasPowerShell7Alias))
            continue;
        popup.append(shellName(shell), i, !hasDefaultProfile && shell == defaultShell);
    }
    popup.dividerIndex = popup.items.size();
    if (hasCodex) popup.append(CodexProfileName, LaunchCodex, defaultIsDetectedCodex);
    if (hasClaude) popup.append(ClaudeProfileName, LaunchClaude, defaultIsDetectedClaude);
    for (size_t i = 0; i < config_.profiles.size(); ++i) {
        const auto& profile = config_.profiles[i];
        popup.append(profile.name, i + std::size(BuiltinShells), &profile == defaultProfile);
    }
}

void Window::openTerminalMenu(POINT screenPoint) {
    if (lifecycle_.retiring() || workspace_.tabs().empty()) return;
    auto* pane = focus();
    ViewerImage targetImage;
    POINT cell{-1, -1};
    if (screenPoint.x == -1 && screenPoint.y == -1) {
        if (!pane || IsRectEmpty(&pane->area)) return;
        screenPoint = {pane->area.left + padding(), pane->area.top + padding()};
        if (!ClientToScreen(window_, &screenPoint)) return;
    } else {
        auto point = screenPoint;
        if (!ScreenToClient(window_, &point)) return;
        pane = paneAt(*workspace_.visibleRoot(), point);
        if (pane) {
            const auto bar = scrollbarLayout(*pane);
            if (PtInRect(&bar.track, point)) return;
            targetImage = imageAt(*pane, point);
            const auto [x, y] = contentPoint(*pane, point);
            if (x >= 0 && y >= 0 && graphics_.cellWidth() && graphics_.cellHeight())
                cell = {x / graphics_.cellWidth(), y / graphics_.cellHeight()};
        }
    }
    if (!pane || !pane->terminal) return;
    if (menu_.popup && menu_.popup->window) menu_.popup->close(false);
    focusPane(pane);
    SetFocus(window_);

    menus().openTerminalMenu(screenPoint, targetImage, pane->terminal->trackCommandOutput(cell));
}

void MenuController::openTerminalMenu(POINT screenPoint, const ViewerImage& targetImage, bool output) {
    auto popup = std::make_unique<PopupMenu>(dpi_, config_, TerminalMenuChosen, static_cast<LPARAM>(session_));
    prepareMenu(*popup);
    state_.image = targetImage;
    popup->output = output;
    const auto append = [&](ShortcutAction action) {
        const auto state = commandState(action, {.output = popup->output});
        auto hint = state.enabled() ? actionHint(config_.shortcutStyle, bindings_, action) : std::wstring(state.reason);
        popup->append(std::wstring(commandDefinition(action).label), static_cast<WPARAM>(action),
                      state.checked, state.enabled(), std::move(hint));
    };
    if (targetImage) append(ShortcutAction::ViewImage);
    for (const auto action : {ShortcutAction::Paste, ShortcutAction::Copy, ShortcutAction::SelectAll,
                              ShortcutAction::CopyInput, ShortcutAction::InsertInput, ShortcutAction::CopyCommand,
                              ShortcutAction::OpenDirectory, ShortcutAction::RecentDirectories, ShortcutAction::SaveScreen,
                              ShortcutAction::SaveSelection, ShortcutAction::SaveHistory, ShortcutAction::ClearScreen})
        append(action);
    if (Terminal::snapshotsAvailable()) {
        append(ShortcutAction::SaveSnapshot);
        append(ShortcutAction::OpenSnapshot);
    }
    if (popup->show(window_, screenPoint, L"Terminal Context Menu")) state_.popup = std::move(popup);
}

void MenuController::reply(HWND requester, Workspace& workspace, const ChromePalette& palette) {
    PopupMenu list(dpi_, palette, PickerChosen);
    collectSessions(list, window_, workspace, false);
    if (list.options.empty()) return;
    std::vector<SessionEntry> entries(list.options.size());
    for (size_t i = 0; i < entries.size(); ++i) {
        auto& entry = entries[i];
        entry.id = list.sessions[i].second;
        entry.lastFocused = list.options[i].lastFocused;
        entry.attention = list.options[i].shortcut == L"Attention";
        wcsncpy_s(entry.label, list.options[i].label.c_str(), _TRUNCATE);
    }
    COPYDATASTRUCT data{SessionListVersion, static_cast<DWORD>(entries.size() * sizeof(SessionEntry)), entries.data()};
    SendMessageTimeoutW(requester, WM_COPYDATA, reinterpret_cast<WPARAM>(window_), reinterpret_cast<LPARAM>(&data),
                        SMTO_ABORTIFHUNG | SMTO_BLOCK, 75, nullptr);
}

bool MenuController::receive(HWND peer, const COPYDATASTRUCT* data) {
    if (!state_.popup || !state_.popup->list || state_.popup->commandMessage != PickerChosen ||
        state_.popup->commandContext != static_cast<LPARAM>(ShortcutAction::Sessions) ||
        !data || data->dwData != SessionListVersion || !data->lpData || data->cbData % sizeof(SessionEntry) ||
        data->cbData > SessionLimit * sizeof(SessionEntry) || !peerWindow(peer) ||
        std::ranges::any_of(state_.popup->sessions, [peer](auto session) { return session.first == peer; })) return false;
    const auto* entries = static_cast<const SessionEntry*>(data->lpData);
    for (size_t i = 0; i < data->cbData / sizeof(SessionEntry); ++i) {
        const auto& entry = entries[i];
        if (!entry.id || entry.label[std::size(entry.label) - 1]) continue;
        state_.popup->sessions.emplace_back(peer, entry.id);
        state_.popup->options.push_back({entry.label, state_.popup->sessions.size(), true,
                                   entry.attention ? L"Attention" : L"Other window", entry.lastFocused});
    }
    state_.popup->rankSessions();
    state_.popup->filterHistory();
    return true;
}

void MenuController::openDirectories(const std::vector<std::wstring>& recent) {
    state_.directories = recent;
    auto menu = std::make_unique<PopupMenu>(dpi_, config_, TerminalMenuChosen, session_);
    prepareMenu(*menu);
    for (size_t i = 0; i < state_.directories.size(); ++i)
        menu->append(state_.directories[i], DirectoryBase + i);
    POINT anchor{};
    GetCursorPos(&anchor);
    if (menu->show(window_, anchor, L"Open Directory in New Tab")) state_.popup = std::move(menu);
}

void Window::recover() {
    if (!terminal() || !terminal()->canRecover()) return;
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

bool openInNotepad(HWND owner, const std::wstring& file) {
    wchar_t system[MAX_PATH]{};
    const auto length = GetSystemDirectoryW(system, MAX_PATH);
    if (length && length < MAX_PATH) {
        const auto notepad = std::wstring(system, length) + L"\\notepad.exe";
        const auto argument = L"\"" + file + L"\"";
        return reinterpret_cast<INT_PTR>(ShellExecuteW(owner, L"open", notepad.c_str(), argument.c_str(),
                                                      nullptr, SW_SHOWNORMAL)) > 32;
    }
    return false;
}

void openConfigFile(HWND owner) {
    const auto file = configPath();
    if (!ensureConfigFile(file)) {
        const auto message = L"Could not create the configuration file:\n" + file;
        showNotice(owner, L"Still Terminal", message.c_str());
        return;
    }
    if (openInNotepad(owner, file)) return;
    const auto message = L"Could not open the configuration file in Notepad:\n" + file;
    showNotice(owner, L"Still Terminal", message.c_str());
}

void Window::updateRefreshRate(bool force) {
    const auto monitor = MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST);
    if (!force && monitor == monitor_) return;
    monitor_ = monitor;
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    const bool found = GetMonitorInfoW(monitor, &info) &&
        EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode);
    scheduler_.setRefreshRate(found ? mode.dmDisplayFrequency : 0);
}

void Window::updateCaption() {
    if (tabTip_) {
        SetWindowTheme(tabTip_, L"", L"");
        SendMessageW(tabTip_, TTM_SETTIPBKCOLOR, winColor(palette_.panel), 0);
        SendMessageW(tabTip_, TTM_SETTIPTEXTCOLOR, winColor(palette_.ink), 0);
    }
    systemChrome_ = ChromePalette(config_, true);
    graphics_.enableBackdrop(styleWindowFrame(window_, palette_, FrameMaterial::MicaAlt));
    headerDirty_ = true;
}

void Window::openConfig() {
    openSettings(window_, settingsConfig(window_).value_or(config_),
                 !manager_.configStatus.warning ? SettingsTarget::Default : SettingsTarget::File);
}

std::optional<Config> Window::settingsConfig(HWND owner) {
    if (!owner || reinterpret_cast<WNDPROC>(GetClassLongPtrW(owner, GCLP_WNDPROC)) != procedure)
        return std::nullopt;
    const auto* state = reinterpret_cast<Window*>(GetWindowLongPtrW(owner, GWLP_USERDATA));
    if (!state || state->lifecycle_.retiring()) return std::nullopt;
    auto config = state->config_;
    if (state->graphicsReady_ && !state->graphics_.fontFamily().empty())
        config.font = state->graphics_.fontFamily();
    return config;
}

void Window::showConfigStatus(ConfigStatus& status, const std::wstring& error) {
    status.warning = !error.empty();
    EnumThreadWindows(GetCurrentThreadId(), [](HWND handle, LPARAM warning) -> BOOL {
        if (reinterpret_cast<WNDPROC>(GetClassLongPtrW(handle, GCLP_WNDPROC)) == procedure)
            SetWindowTextW(handle, warning ? L"Still Terminal — configuration needs attention" : L"Still Terminal");
        return TRUE;
    }, status.warning);
}

void Window::checkForUpdates(HWND owner) {
    auto* window = WindowManager::lookup(GetAncestor(owner, GA_ROOTOWNER));
    if (window && window->manager_.updates) window->manager_.updates->check(owner);
}

void Window::redrawUpdateStatus() {
    EnumThreadWindows(GetCurrentThreadId(), [](HWND handle, LPARAM) -> BOOL {
        if (reinterpret_cast<WNDPROC>(GetClassLongPtrW(handle, GCLP_WNDPROC)) == procedure)
            InvalidateRect(handle, nullptr, FALSE);
        return TRUE;
    }, 0);
}

bool Window::applyConfig(const Config& config, Config* active, const std::vector<ShortcutBinding>* parsedBindings) {
    return updateConfig(config, active, parsedBindings, false);
}

std::wstring Window::configSaveError(const Config& config) {
    std::wstring error;
    const auto bindings = readBindings(config.shortcuts, &error);
    if (error.empty() && !updateConfig(config, nullptr, &bindings, true))
        error = L"Choose an installed monospaced terminal font before saving.";
    return error;
}

bool Window::updateConfig(const Config& config, Config* active, const std::vector<ShortcutBinding>* parsedBindings,
                          bool validateOnly) {
    static_assert(std::is_nothrow_move_assignable_v<Config>);
    struct Update {
        Window* window;
        Config config;
        std::vector<ShortcutBinding> bindings;
        std::unique_ptr<Graphics> font;
        float points;
        bool colorsChanged, layoutChanged, keysChanged;
        WindowId id;
    };
    auto targets = WindowManager::snapshot();
    if (targets.empty()) {
        if (!validateOnly && active) *active = config;
        return true;
    }
    auto& manager = targets.front()->manager_;
    auto& configGeneration = manager.configStatus.generation;
    const auto generation = configGeneration;
    std::erase_if(targets, [](Window* window) { return window->lifecycle_.retiring(); });
    auto nextActive = active ? std::optional(config) : std::nullopt;
    std::vector<Update> updates;
    updates.reserve(targets.size());
    const auto bindings = parsedBindings ? std::vector<ShortcutBinding>{} : readBindings(config.shortcuts);
    const auto& candidateBindings = parsedBindings ? *parsedBindings : bindings;
    for (auto* window : targets) {
        const auto& previous = window->config_;
        const auto points = std::clamp(config.points + window->zoomOffset_,
                                       static_cast<float>(MinFontPoints), static_cast<float>(MaxFontPoints));
        std::unique_ptr<Graphics> font;
        const ConfigDiff changes(previous, config);
        if (changes.typography || points != window->points_) {
            font = std::make_unique<Graphics>();
            auto fontConfig = config;
            fontConfig.points = points;
            if (!font->prepareFont(fontConfig, GetDpiForWindow(window->window_), !changes.family)) return false;
        }
        if (validateOnly) continue;
        Update update{window, config, candidateBindings, std::move(font), points,
                      changes.colors, changes.layout, changes.keys,
                      window->id()};
        update.layoutChanged |= static_cast<bool>(update.font) || previous.tabTitle != config.tabTitle;
        updates.push_back(std::move(update));
    }
    if (generation != configGeneration) return false;
    if (validateOnly) return true;
    const auto current = [](const Update& update) {
        return WindowManager::resolve(update.id) == update.window &&
               !update.window->lifecycle_.retiring();
    };
    // Release keys using the old encoder before committing the new settings.
    for (const auto& update : updates)
        if (update.keysChanged && current(update)) update.window->releaseKeys();

    if (generation != configGeneration) return false;
    ++configGeneration;
    for (auto& update : updates) {
        if (!current(update)) continue;
        auto& window = *update.window;
        if (update.font) {
            window.graphics_.adoptFont(*update.font);
            window.points_ = update.points;
        }
        window.config_ = std::move(update.config);
        if (update.colorsChanged) window.palette_ = ChromePalette(window.config_, window.palette_.highContrast);
        window.bindings_ = std::move(update.bindings);
        for (const auto& tab : window.workspace_.tabs())
            visitLeaves(*tab.root, [&](Pane& pane) { pane.terminal->applyLiveConfig(window.config_, update.colorsChanged); });
    }
    if (active) *active = std::move(*nextActive);
    if (std::ranges::any_of(updates, [](const Update& update) { return update.colorsChanged; })) {
        EnumThreadWindows(GetCurrentThreadId(), [](HWND dialog, LPARAM) -> BOOL {
            if (GetPropW(dialog, ThemeListener)) SendMessageW(dialog, ThemeChanged, 0, 0);
            return TRUE;
        }, 0);
    }
    if (manager.updates) manager.updates->setPreferences(config.automaticUpdateChecks, config.updateChannel);

    for (const auto& update : updates) {
        if (!current(update)) continue;
        try {
            auto& window = *update.window;
            if (window.menu_.popup && window.menu_.popup->window) window.menu_.popup->close(false);
            if (!current(update)) continue;
            if (update.colorsChanged) window.updateCaption();
            if (update.colorsChanged && window.searchBar_.input()) InvalidateRect(window.searchBar_.input(), nullptr, TRUE);
            if (update.layoutChanged) window.layout();
            window.redraw();
        } catch (...) {
            diagnoseException(DiagnosticOperation::WindowMessage);
            if (current(update)) {
                SetTimer(update.id.handle, StartupTimer, 100, nullptr);
                InvalidateRect(update.id.handle, nullptr, FALSE);
            }
        }
    }
    return true;
}

void Window::zoomFont(int delta) {
    const float points = delta ? std::clamp(points_ + static_cast<float>(delta), static_cast<float>(MinFontPoints),
                                           static_cast<float>(MaxFontPoints)) : config_.points;
    if (!graphicsReady_) return;
    if (!graphics_.setFont(points, dpi_)) {
        OutputDebugStringW(L"Still Terminal: could not change font size.\n");
        MessageBeep(MB_ICONWARNING);
        return;
    }
    points_ = points;
    zoomOffset_ = points - config_.points;
    layout();
    redraw();
}

void Window::scheduleFrameDeadline(FrameScheduler::Clock::duration delay) {
    KillTimer(window_, FrameDeadlineTimer);
    scheduler_.setFallback(0);
    manager_.timers.cancelAnimationWake(window_);
    if (delay <= FrameScheduler::Clock::duration::zero()) return;
    // The modal-loop fallback stays armed independently of the foreground wake.
    if (activated_) manager_.timers.scheduleAnimationWake(window_, delay);
    const auto ms = static_cast<UINT>(std::chrono::ceil<std::chrono::milliseconds>(delay).count());
    if (!SetTimer(window_, FrameDeadlineTimer, ms, nullptr)) {
        scheduler_.setFallback(GetTickCount64() + ms);
        manager_.timerFallback = true;
    }
}

void Window::finishOutputFrame() {
    if (benchmarkStagesEnabled()) benchmarkEvent(L"workload-timer-fired");
    KillTimer(window_, FrameTimer);
    manager_.timers.cancelFrameWake(window_);
    scheduler_.finish();
    if (!workspace_.tabs().empty()) {
        visitLeaves(*workspace_.tabs()[workspace_.active()].root, [](Pane& pane) {
            pane.terminal->deferOutputNotification(false);
        });
    }
}

void Window::updateTabTips() {
    if (!tabTip_) return;
    TOOLINFOW tool{sizeof(tool)};
    tool.hwnd = window_;
    tool.uFlags = TTF_SUBCLASS;
    tool.lpszText = LPSTR_TEXTCALLBACKW;
    const auto count = static_cast<size_t>(SendMessageW(tabTip_, TTM_GETTOOLCOUNT, 0, 0));
    for (size_t i = count; i > chrome_.tabs.size(); --i) {
        tool.uId = i;
        SendMessageW(tabTip_, TTM_DELTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
    }
    for (size_t i = 0; i < chrome_.tabs.size(); ++i) {
        tool.uId = i + 1;
        tool.rect = chrome_.tabs[i].hit;
        if (!IsRectEmpty(&chrome_.tabs[i].close)) tool.rect.right = chrome_.tabs[i].close.left;
        SendMessageW(tabTip_, i < count ? TTM_NEWTOOLRECTW : TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
    }
}

std::optional<LRESULT> Window::menuMessage(UINT message, WPARAM wparam, LPARAM lparam) {
    std::unique_ptr<PopupMenu> choice;
    if (message == ShellChosen || message == PickerChosen || message == TerminalMenuChosen) {
        choice = menus().takeChoice(message, wparam, lparam, lifecycle_.active());
        if (!choice) return 0;
        lparam = choice->commandContext;
    }
    switch (message) {
    case WM_NOTIFY: {
        auto* info = reinterpret_cast<NMTTDISPINFOW*>(lparam);
        if (tabTip_ && info && info->hdr.hwndFrom == tabTip_ && info->hdr.code == TTN_GETDISPINFOW &&
            info->hdr.idFrom && info->hdr.idFrom <= workspace_.tabs().size()) {
            const auto& tab = workspace_.tabs()[info->hdr.idFrom - 1];
            tipText_ = tab.displayTitle + L"\n" + tab.details;
            info->lpszText = tipText_.data();
            return 0;
        }
        break;
    }
    case ShellChosen: {
        execute(shellAction(wparam), {.index = wparam});
        return 0;
    }
    case HistoryAnchor: {
        if (!terminal() || !focus()) return 0;
        const auto& cursor = terminal()->publishedFrame().cursor;
        if (!cursor.viewport_has_value) return 0;
        POINT anchor{focus()->area.left + padding() + cursor.viewport_x * graphics_.cellWidth(),
                     focus()->area.top + padding() + (cursor.viewport_y + 1) * graphics_.cellHeight()};
        ClientToScreen(window_, &anchor);
        return MAKELPARAM(anchor.x, anchor.y);
    }
    case QuerySessions: {
        const auto requester = reinterpret_cast<HWND>(wparam);
        if (lifecycle_.retiring() || !peerWindow(requester) ||
            GetAncestor(GetForegroundWindow(), GA_ROOTOWNER) != requester) return 0;
        menus().reply(requester, workspace_, palette_);
        return 0;
    }
    case WM_COPYDATA: {
        const auto peer = reinterpret_cast<HWND>(wparam);
        const auto* data = reinterpret_cast<const COPYDATASTRUCT*>(lparam);
        return menus().receive(peer, data);
    }
    case ActivateSession:
        if (GetForegroundWindow() == window_) activateSession(wparam);
        return 0;
    case PickerChosen: {
        auto menu = std::move(choice);
        if (static_cast<ShortcutAction>(lparam) == ShortcutAction::RenameTab) {
            workspace_.rename(menu->query);
            layout();
            redraw();
        } else if (static_cast<ShortcutAction>(lparam) == ShortcutAction::Sessions) {
            if (!wparam || wparam > menu->sessions.size()) return 0;
            const auto [handle, id] = menu->sessions[wparam - 1];
            if (peerWindow(handle)) {
                if (IsIconic(handle)) ShowWindowAsync(handle, SW_RESTORE);
                SetForegroundWindow(handle);
                PostMessageW(handle, ActivateSession, id, 0);
            } else {
                for (auto* owner : WindowManager::snapshot())
                    if (owner->window_ == handle) owner->activateSession(id);
            }
        } else {
            execute(static_cast<ShortcutAction>(wparam), {.destination = menu->destination, .palette = true});
        }
        return 0;
    }
    case TerminalMenuChosen:
        if (wparam >= DirectoryBase) execute(ShortcutAction::Directory, {.index = wparam - DirectoryBase});
        else execute(static_cast<ShortcutAction>(wparam), {.output = choice->output});
        return 0;
    }
    return std::nullopt;
}

bool Window::executeMenu(ShortcutAction action, const CommandArgs& args) {
    const auto session = terminal()->id();
    switch (action) {
    case ShortcutAction::Updates: checkForUpdates(window_); break;
    case ShortcutAction::Release:
        if (manager_.updates) manager_.updates->openRelease(window_);
        break;
    case ShortcutAction::About: showNotice(window_, L"About Still Terminal", L"Version " STILL_VERSION); break;
    case ShortcutAction::Profiles:
        openSettings(window_, settingsConfig(window_).value_or(config_), SettingsTarget::Profiles);
        break;
    case ShortcutAction::LaunchProfile:
        if (args.index == LaunchCodex || args.index == LaunchClaude) {
            const auto* name = args.index == LaunchCodex ? CodexProfileName : ClaudeProfileName;
            if (const auto profile = resolveLaunchProfile(config_, name)) newTab({}, std::nullopt, &*profile);
            else showNotice(window_, L"Still Terminal", (std::wstring(name) + L" is no longer available.").c_str());
        } else {
            WPARAM command = 0;
            for (const auto shell : BuiltinShells) {
                if (args.index != command++) continue;
                // Resolve the selected shell again so the session can recover if it disappeared.
                newTab({}, shell, nullptr, availableShellPath(shell, config_, true).value_or(std::wstring{}));
                return true;
            }
            if (const auto index = args.index - std::size(BuiltinShells); index < config_.profiles.size())
                newTab({}, std::nullopt, &config_.profiles[index]);
        }
        break;
    case ShortcutAction::Directory: newTab(menu_.directories[args.index]); break;
    case ShortcutAction::RecentDirectories: {
        menus().openDirectories(recentDirectories_);
        break;
    }
    case ShortcutAction::OpenDirectory: {
        const auto path = terminal()->directory();
        if (directoryExists(path)) ShellExecuteW(window_, L"explore", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    }
    case ShortcutAction::CopyInput: {
        const auto text = terminal()->commandInput();
        if (!text.empty()) writeClipboard(window_, text);
        break;
    }
    case ShortcutAction::InsertInput: {
        auto text = terminal()->commandInput();
        if (text.empty() || !terminal()->atShellPrompt()) break;
        auto result = terminal()->paste(text, false);
        if (result == PasteResult::NeedsConfirmation) {
            const auto owner = window_;
            if (!reviewPaste(owner, text, config_, points_) || !ownsWindow(owner, this)) return false;
            auto* target = focusedSession(session);
            if (!target || !target->atShellPrompt()) return false;
            result = target->paste(text, true);
        }
        showPasteResult(result);
        break;
    }
    case ShortcutAction::SelectAll:
        resetSearch();
        terminal()->selectAll();
        redraw();
        break;
    case ShortcutAction::CopyCommand: copy(true); break;
    case ShortcutAction::SaveScreen: saveTerminalOutput(OutputRange::Viewport); break;
    case ShortcutAction::SaveSelection: saveTerminalOutput(OutputRange::Selection); break;
    case ShortcutAction::SaveHistory: saveTerminalOutput(OutputRange::History); break;
    case ShortcutAction::SaveSnapshot: saveTerminalSnapshot(); break;
    case ShortcutAction::OpenSnapshot: openTerminalSnapshot(); break;
    case ShortcutAction::ViewImage: openImage(menu_.image.lock()); break;
    case ShortcutAction::ClearScreen:
        resetSearch();
        terminal()->clearScreen();
        redraw();
        break;
    default: return false;
    }
    return true;
}

std::optional<LRESULT> Window::chromeMessage(UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_NCCALCSIZE:
        adjustChromeClient(window_, wparam, lparam);
        return 0;
    case WM_NCPAINT:
        paintWindowFrame(window_, palette_);
        return 0;
    case WM_NCACTIVATE:
        return DefWindowProcW(window_, message, wparam, -1);
    case WM_NCHITTEST: {
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(window_, &point);
        const auto caption = chrome_.captionAt(point);
        const int target = caption >= 0 ? CaptionHit[caption] : chrome_.containsTabControl(point) ? HTCLIENT : HTCAPTION;
        return chromeHitTest(window_, point, header(), target);
    }
    case WM_NCMOUSEMOVE: {
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(window_, &point);
        int caption = chrome_.captionAt(point);
        if (input_.hoverCaption(caption)) redraw(Refresh::Visual);
        if (caption >= 0) {
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE | TME_NONCLIENT, window_, 0};
            TrackMouseEvent(&tracking);
        }
        break;
    }
    case WM_NCMOUSELEAVE:
        if (input_.hoverCaption(-1)) redraw(Refresh::Visual);
        break;
    case WM_NCLBUTTONDBLCLK:
        if (wparam == HTCAPTION) {
            ShowWindow(window_, IsZoomed(window_) ? SW_RESTORE : SW_MAXIMIZE);
            return 0;
        }
        break;
    case WM_NCLBUTTONDOWN:
        for (int i = 0; i < 3; ++i) if (wparam == static_cast<WPARAM>(CaptionHit[i])) {
            input_.pressCaption(i);
            SetCapture(window_);
            redraw(Refresh::Visual);
            return 0;
        }
        break;
    case WM_GETMINMAXINFO: {
        auto& info = *reinterpret_cast<MINMAXINFO*>(lparam);
        info.ptMinTrackSize = {scale(400), scale(230)};
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        if (GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor)) {
            const auto& work = monitor.rcWork;
            info.ptMaxPosition = {work.left - monitor.rcMonitor.left, work.top - monitor.rcMonitor.top};
            info.ptMaxSize = {work.right - work.left, work.bottom - work.top};
        }
        return 0;
    }
    case WM_DPICHANGED: {
        updateRefreshRate(false);
        dpi_ = HIWORD(wparam);
        updateCaption();
        for (const auto& tab : workspace_.tabs())
            visitLeaves(*tab.root, [&](Pane& pane) { pane.terminal->setWindowDpi(dpi_); });
        if (tabTip_) SendMessageW(tabTip_, TTM_SETMAXTIPWIDTH, 0, scale(420));
        if (searchBar_.input()) searchBar_.setFont(scale(ChromeMetrics::textSize));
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
        if (wparam != SIZE_MINIMIZED) updateRefreshRate(false);
        if (wparam == SIZE_MINIMIZED) {
            if (input_.gesture().scrollbarPane) cancelDrag();
            layout();
            queueAccessibility();
            KillTimer(window_, FrameTimer);
            manager_.timers.cancelFrameWake(window_);
            scheduleFrameDeadline({});
            scheduler_.reset();
            for (auto& tab : workspace_.tabs()) visitLeaves(*tab.root, [](Pane& pane) { pane.terminal->setVisible(false); });
        } else {
            layout();
            redraw(sizingWindow_ ? Refresh::ChangedPanes : Refresh::All);
        }
        return 0;
    case WM_DISPLAYCHANGE:
        graphics_.displayChanged(true);
        updateCaption();
        updateRefreshRate(true);
        redraw(Refresh::Visual);
        break;
    case WM_MOVE:
        graphics_.displayChanged();
        updateRefreshRate(false);
        queueAccessibility();
        break;
    }
    return std::nullopt;
}

std::optional<LRESULT> Window::updateMessage(UINT message, WPARAM wparam) {
    switch (message) {
    case SessionUpdate: {
        for (size_t i = 0; i < workspace_.tabs().size(); ++i) {
            auto* source = findSessionPane(*workspace_.tabs()[i].root, wparam);
            if (!source) continue;
            auto* updated = source->terminal.get();
            const bool foreground = terminal() == updated && GetForegroundWindow() == window_;
            updated->acknowledge();
            source->needsSnapshot = true;
            const bool interactiveOutput = updated->takeInteractiveOutput();
            auto notices = updated->takeDesktopNotifications();
            const auto completed = updated->takeLongCommand();
            if (!foreground && config_.longCommandNotifications && notices.empty() &&
                completed != ProgramStatus::CommandState::None) {
                notices.push_back({L"Still Terminal", completed == ProgramStatus::CommandState::Failed ?
                                   L"Background command failed" : L"Background command completed"});
            }
            const bool bell = updated->takeBell();
            if (!foreground && (bell || !notices.empty()) && !source->notificationPending) {
                source->notificationPending = true;
                headerDirty_ = true;
                redraw(Refresh::ChangedPanes);
            }
            if (!foreground) {
                for (const auto& notice : notices) {
                    if (!manager_.deliverToast || !manager_.deliverToast(notice.title, notice.body))
                        showDesktopNotification(window_, notice);
                }
            }
            updateTabProgress(i);
            const bool statusChanged = updated->takeProgramStatusChange();
            if (statusChanged && !updated->readOnly()) {
                auto path = updated->inheritedDirectory().path;
                if (!path.empty()) {
                    std::erase_if(recentDirectories_, [&](const auto& old) { return !_wcsicmp(old.c_str(), path.c_str()); });
                    recentDirectories_.insert(recentDirectories_.begin(), std::move(path));
                    if (recentDirectories_.size() > 12) recentDirectories_.pop_back();
                }
            }
            const bool titleChanged = updated->takeTitleChange();
            if (statusChanged || titleChanged || updated->finished()) {
                workspace_.tabs()[i].invalidateLabel();
                headerDirty_ = true;
                RECT client{};
                if (!IsIconic(window_) &&
                    GetClientRect(window_, &client) && !IsRectEmpty(&client)) {
                    layoutChrome(client.right);
                    if (workspace_.tabs()[i].successUntil > GetTickCount64())
                        SetTimer(window_, SuccessTimer, 250, nullptr);
                    client.bottom = header();
                    InvalidateRect(window_, &client, FALSE);
                } else if (i < chrome_.tabs.size()) {
                    InvalidateRect(window_, &chrome_.tabs[i].hit, FALSE);
                }
                queueAccessibility();
            }
            if (const auto request = updated->takeWindowResizeRequest(); request && foreground && GetFocus() == window_)
                applyTerminalResize(*request);
            if (i == workspace_.active() && !IsIconic(window_)) {
                const auto now = FrameScheduler::nowMs();
                const auto action = scheduler_.output(now, interactiveOutput && foreground && GetFocus() == window_);
                if (action == FrameScheduler::Action::Redraw) {
                    redraw(Refresh::ChangedPanes);
                } else if (action == FrameScheduler::Action::ArmTimer) {
                    if (SetTimer(window_, FrameTimer, static_cast<UINT>(FrameScheduler::FallbackInterval.count()), nullptr)) {
                        if (const auto delay = scheduler_.arm(now, FrameScheduler::Clock::now(), activated_,
                                                              updated->bulkOutput(), graphics_.software()))
                            manager_.timers.scheduleFrameWake(window_, *delay);
                        if (updated->benchmarkStress() && benchmarkStagesEnabled()) benchmarkEvent(L"workload-timer-armed");
                    } else {
                        redraw(Refresh::ChangedPanes);
                    }
                }
                // A pending frame already covers more output from this pane.
                if (scheduler_.pending()) updated->deferOutputNotification(true);
            }
            const auto owner = window_;
            handleClipboardRequests(*updated, foreground);
            if (ownsWindow(owner, this) && GetForegroundWindow() == owner && !files_.writing()) {
                if (auto* current = terminal(); current && current->id() == wparam) {
                    if (auto download = current->takeDownload()) saveTerminalDownload(std::move(*download));
                }
            }
            break;
        }
        return 0;
    }
    case FrameProbe: {
        if (!scheduler_.pending()) return 0;
        std::chrono::steady_clock::time_point last{};
        if (!workspace_.tabs().empty()) {
            visitLeaves(*workspace_.tabs()[workspace_.active()].root, [&](Pane& pane) {
                last = std::max(last, pane.terminal->lastOutputTime());
            });
        }
        const auto now = std::chrono::steady_clock::now();
        const auto target = scheduler_.target(last);
        if (now < target) {
            manager_.timers.scheduleFrameWake(window_, target - now);
            return 0;
        }
        finishOutputFrame();
        redraw(Refresh::ChangedPanes);
        return 0;
    }
    case WM_TIMER:
        if (wparam == SuccessTimer) {
            const auto now = GetTickCount64();
            if (std::ranges::none_of(workspace_.tabs(), [now](const Tab& tab) { return tab.successUntil > now; }))
                KillTimer(window_, SuccessTimer);
            redraw();
        } else if (wparam == PaneFocusTimer) {
            KillTimer(window_, PaneFocusTimer);
            redraw(Refresh::Visual);
        } else if (wparam == TabHintTimer || wparam == LeaderTimer) {
            KillTimer(window_, wparam);
            if (wparam == LeaderTimer) leader_ = false;
            else tabHints_ = GetKeyState(VK_LMENU) < 0 && GetFocus() == window_;
            redraw();
        } else if (wparam == DesktopNotificationTimer) {
            clearDesktopNotification(window_);
        } else if (wparam == ScrollPageTimer) {
            repeatScrollbarPage();
        } else if (wparam == AccessibilityTimer) {
            updateAccessibility();
        } else if (wparam == ClipboardTimer) {
            completePaste();
        } else if (wparam == FrameDeadlineTimer) {
            scheduleFrameDeadline({});
            if (!IsIconic(window_)) redraw(Refresh::ChangedPanes);
        } else if (wparam == FrameTimer) {
            if (!scheduler_.pending()) return 0;
            finishOutputFrame();
            redraw(Refresh::ChangedPanes);
        } else if (wparam == StartupTimer) {
            KillTimer(window_, wparam);
            layout();
            redraw();
        } else if (wparam == BlinkTimer) {
            if (activated_ && GetFocus() == window_ && terminal() && !IsIconic(window_)) {
                auto& cursor = terminal()->publishedFrame().cursor;
                if (!cursor.visible || !cursor.viewport_has_value || !cursor.blinking) break;
                blink_ = !blink_;
                redraw(Refresh::Visual);
            }
        } else if (wparam == TextBlinkTimer) {
            if (hasBlinkingText_ && !IsIconic(window_)) {
                textBlink_ = !textBlink_;
                redraw(Refresh::Visual);
            }
        } else if (wparam == SearchTimer) {
            if (searching() && terminal()) {
                if (auto result = searchBar_.advance(window_, *terminal())) showSearchResult(std::move(result));
            }
            else resetSearch();
        } else if (wparam == FileTimer) {
            advanceFileTasks();
        } else if (wparam == ReapTimer) {
            reapSessions();
        }
        return 0;
    }
    return std::nullopt;
}

LRESULT Window::handle(UINT message, WPARAM wparam, LPARAM lparam) {
    if (lifecycle_.retiring()) {
        if (message == WM_TIMER && wparam != ReapTimer && wparam != FileTimer) return 0;
        if (message == WM_COMMAND || message == SessionUpdate || message == FrameProbe ||
            message == WM_CLOSE || message == WM_SIZE || message == WM_DPICHANGED ||
            (message >= WM_KEYFIRST && message <= WM_KEYLAST) ||
            (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST)) return 0;
    }
    if (taskbar_.created(message)) {
        if (!lifecycle_.retiring() && taskbar_.connect()) updateTaskbarProgress();
        return 0;
    }
    if (!lifecycle_.retiring()) {
        if (const auto input = inputMessage(message, wparam, lparam)) return *input;
    }
    if (const auto result = menuMessage(message, wparam, lparam)) return *result;
    if (const auto result = chromeMessage(message, wparam, lparam)) return *result;
    if (const auto result = updateMessage(message, wparam)) return *result;
    switch (message) {
    case WM_GETOBJECT:
        if (static_cast<LONG>(lparam) == UiaRootObjectId && !lifecycle_.retiring()) {
            if (!accessibilityObserved_) {
                accessibilityObserved_ = true;
                updateAccessibility();
            }
            return accessibleWindowObject(accessibility_, wparam, lparam);
        }
        break;
    case AccessibilityScroll:
    case AccessibilityInvoke:
        if (lifecycle_.retiring() || workspace_.tabs().empty()) return 0;
        if (message == AccessibilityInvoke && wparam == AccessibleItem::Tab) {
            for (size_t index = 0; index < workspace_.tabs().size(); ++index)
                if (workspace_.tabs()[index].id == static_cast<UINT_PTR>(lparam)) { execute(ShortcutAction::SelectTab, {.index = index}); break; }
        } else {
            Pane* selected = nullptr;
            visitLeaves(*workspace_.tabs()[workspace_.active()].root, [&](Pane& pane) {
                if (pane.terminal->id() == static_cast<UINT_PTR>(lparam)) selected = &pane;
            });
            if (selected && message == AccessibilityScroll) {
                auto& terminal = *selected->terminal;
                switch (wparam) {
                case AccessibilityLineUp: terminal.scroll(-1); break;
                case AccessibilityLineDown: terminal.scroll(1); break;
                case AccessibilityPageUp: terminal.scrollPage(-1); break;
                case AccessibilityPageDown: terminal.scrollPage(1); break;
                default:
                    if (wparam <= AccessibilitySetScroll + AccessibilityScrollScale)
                        terminal.scrollTo(double(wparam - AccessibilitySetScroll) / AccessibilityScrollScale);
                    break;
                }
                redrawPane(*selected);
                return 0;
            }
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
        updateRefreshRate(true);
        taskbar_.listen();
        tabTip_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_NOPREFIX,
                                  CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                                  window_, nullptr, instance, nullptr);
        if (tabTip_) {
            SendMessageW(tabTip_, TTM_SETDELAYTIME, TTDT_INITIAL, 400);
            SendMessageW(tabTip_, TTM_SETMAXTIPWIDTH, 0, pixels(420, GetDpiForWindow(window_)));
        }
        palette_ = ChromePalette(config_, highContrastEnabled());
        updateCaption();
        animateProgress_ = chromeAnimationsEnabled(palette_);
        dpi_ = GetDpiForWindow(window_);
        graphicsReady_ = graphics_.initialize(window_, config_);
        applyStartupSize(initialLaunch_.windowGrid);
        manager_.opened();
        counted_ = true;
        lifecycle_.activate();
        if (start_ == WindowStart::ReceiveTab) return 0;
        auto launch = std::move(initialLaunch_);
        const auto* profile = launch.resolvedProfile ? &*launch.resolvedProfile : findLaunchProfile(config_, launch.profile);
        auto directory = launch.inheritedDirectory ? std::move(*launch.inheritedDirectory)
                                                   : StartingDirectory(std::move(launch.directory));
        newTab(std::move(directory), launch.shell, profile, std::move(launch.executable));
        SetTimer(window_, StartupTimer, 32, nullptr);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT paintInfo{};
        auto dc = BeginPaint(window_, &paintInfo);
        struct PaintScope {
            HWND window;
            PAINTSTRUCT& info;
            ~PaintScope() { EndPaint(window, &info); }
        } scope{window_, paintInfo};
        // The HWND can outlive its tabs while retired sessions finish shutting down.
        if (lifecycle_.canRender() && !IsIconic(window_)) {
            // A full repaint already covers pending output. Re-enable notifications
            // before capturing so writes racing the snapshot get their own frame.
            if (scheduler_.pending() && scheduler_.typingIdle(FrameScheduler::nowMs())) finishOutputFrame();
            flushDividerDrag();
            // The HWND redirection bitmap sits between DirectComposition and DWM.
            // Clear its extended strip, including newly exposed pixels during resize.
            if (dc && paintInfo.rcPaint.top < header()) {
                RECT strip = paintInfo.rcPaint;
                strip.bottom = std::min<LONG>(strip.bottom, header());
                FillRect(dc, &strip, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            }
            paint(dc);
        }
        return 0;
    }
    case WM_ACTIVATE:
        activated_ = LOWORD(wparam) != WA_INACTIVE;
        if (!activated_) {
            cancelPaste();
            cancelDrag();
            releaseKeys();
        }
        if (auto* current = terminal()) {
            current->focus(activated_ && GetFocus() == window_);
            if (activated_) {
                focus()->notificationPending = false;
                current->notifyPendingDownload();
            }
        }
        resetCursorBlink();
        redraw();
        break;
    case WM_SETFOCUS: case WM_KILLFOCUS:
        if (message == WM_KILLFOCUS) {
            hints_.clear();
            headerFocus_ = HeaderFocus::None;
            leader_ = tabHints_ = false;
            KillTimer(window_, LeaderTimer);
            KillTimer(window_, TabHintTimer);
            cancelPaste();
            releaseKeys();
        }
        if (terminal()) terminal()->focus(activated_ && message == WM_SETFOCUS);
        resetCursorBlink();
        redraw();
        break;
    case WM_SETTINGCHANGE:
        resetCursorBlink();
        [[fallthrough]];
    case WM_SYSCOLORCHANGE:
    case WM_DWMCOMPOSITIONCHANGED:
    case WM_THEMECHANGED: {
        if (menu_.popup && menu_.popup->window) menu_.popup->close(false);
        palette_ = ChromePalette(config_, highContrastEnabled());
        updateCaption();
        animateProgress_ = chromeAnimationsEnabled(palette_);
        redraw();
        if (searchBar_.input()) RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
        break;
    }
    case WM_CTLCOLOREDIT:
        if (searchBar_.input() && reinterpret_cast<HWND>(lparam) == searchBar_.input()) {
            const auto dc = reinterpret_cast<HDC>(wparam);
            const auto& palette = palette_;
            SetTextColor(dc, winColor(palette.ink));
            const auto background = winColor(palette.editor(true, false, GetFocus() == searchBar_.input()).fill);
            SetBkColor(dc, background);
            SetDCBrushColor(dc, background);
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
        break;
    case WM_DRAWITEM: {
        const auto& button = *reinterpret_cast<const DRAWITEMSTRUCT*>(lparam);
        if (button.hwndItem != searchBar_.next() && button.hwndItem != searchBar_.closeButton()) break;
        drawDialogButton(button, palette_, button.hwndItem == searchBar_.next());
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(wparam) == SearchInput) {
            if (HIWORD(wparam) == EN_CHANGE) resetSearch();
            if (HIWORD(wparam) == EN_SETFOCUS || HIWORD(wparam) == EN_KILLFOCUS)
                InvalidateRect(searchBar_.input(), nullptr, TRUE);
            redraw();
        }
        if (LOWORD(wparam) == SearchNext) search(false);
        if (LOWORD(wparam) == SearchClose) toggleSearch(false);
        return 0;
    case WM_CLOSE:
        if (!lifecycle_.retiring() && menu_.popup) menu_.popup->close(false);
        closeWindowSessions();
        return 0;
    case WM_DESTROY:
        manager_.timers.cancelFrameWake(window_);
        manager_.timers.cancelAnimationWake(window_);
        clearDesktopNotification(window_);
        if (counted_) manager_.destroyed(lifecycle_.retiring());
        lifecycle_.destroying();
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
        self->generation_ = self->manager_.nextGeneration();
        self->window_ = window;
        self->accessibility_->window = window;
    }
    if (!self) return DefWindowProcW(window, message, wparam, lparam);
    if (message == WM_NCDESTROY) {
        self->lifecycle_.destroyed();
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        self->accessibility_->window = nullptr;
        self->accessibility_->snapshot = nullptr;
        delete self;
        return DefWindowProcW(window, message, wparam, lparam);
    }
    try {
        return self->handle(message, wparam, lparam);
    } catch (...) {
        diagnoseException(DiagnosticOperation::WindowMessage);
        if (message == WM_CREATE) return -1;
        if (message == WM_CLOSE) return 0;
        if (message == WM_PAINT) {
            self->graphicsFailure();
            return 0;
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }
}

BOOL CALLBACK Window::maintainTimers(HWND window, LPARAM fallback) {
    auto* state = WindowManager::lookup(window);
    if (!state) return TRUE;
    const auto id = state->id();
    if (state->scheduler_.fallback() && state->scheduler_.fallback() <= GetTickCount64()) {
        state->scheduler_.setFallback(0);
        SendMessageW(window, WM_TIMER, FrameDeadlineTimer, 0);
        state = WindowManager::resolve(id);
        if (!state) return TRUE;
    }
    if (state->clipboardTimerFallback()) SendMessageW(window, WM_TIMER, ClipboardTimer, 0);
    state = WindowManager::resolve(id);
    if (!state) return TRUE;
    if (state->reapFallback_ || (state->lifecycle_.retiring() && !state->reaper_.pending().empty()))
        SendMessageW(window, WM_TIMER, ReapTimer, 0);
    state = WindowManager::resolve(id);
    if (state && (state->reapFallback_ || state->scheduler_.fallback() || state->clipboardTimerFallback()))
        *reinterpret_cast<bool*>(fallback) = true;
    return TRUE;
}

BOOL CALLBACK Window::reportShutdownTimeouts(HWND window, LPARAM timedOut) {
    if (reinterpret_cast<WNDPROC>(GetClassLongPtrW(window, GCLP_WNDPROC)) != procedure) return TRUE;
    const auto* state = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!state || !state->lifecycle_.retiring()) return TRUE;
    for (const auto& session : state->reaper_.pending()) {
        if (session->finished()) continue;
        *reinterpret_cast<bool*>(timedOut) = true;
        session->reportOverdueShutdown();
        wchar_t message[96]{};
        swprintf_s(message, L"Still Terminal: shutdown timed out for session %llu.\n",
                   static_cast<unsigned long long>(session->id()));
        OutputDebugStringW(message);
    }
    return TRUE;
}

void Window::maintainWindows(WindowManager& manager) {
    auto& timerFallback = manager.timerFallback;
    const auto thread = GetCurrentThreadId();
    timerFallback = false;
    EnumThreadWindows(thread, maintainTimers, reinterpret_cast<LPARAM>(&timerFallback));
    if (manager.shutdownExpired()) {
        bool timedOut = false;
        EnumThreadWindows(thread, reportShutdownTimeouts, reinterpret_cast<LPARAM>(&timedOut));
        if (timedOut) TerminateProcess(GetCurrentProcess(), ERROR_TIMEOUT);
    }
}

BOOL CALLBACK Window::dispatchPendingSessionUpdates(HWND window, LPARAM) {
    if (reinterpret_cast<WNDPROC>(GetClassLongPtrW(window, GCLP_WNDPROC)) != procedure) return TRUE;
    auto* state = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!state || state->lifecycle_.retiring()) return TRUE;
    // Clipboard and download prompts can run a nested message loop. Save IDs before dispatch.
    std::array<UINT_PTR, SessionLimit> pending{};
    size_t count = 0;
    for (const auto& tab : state->workspace_.tabs()) {
        visitLeaves(*tab.root, [&](const Pane& pane) {
            if (pane.terminal->needsUpdateDispatch()) pending[count++] = pane.terminal->id();
        });
    }
    const auto id = state->id();
    for (size_t index = 0; index < count && WindowManager::resolve(id) && !state->lifecycle_.retiring(); ++index)
        SendMessageW(window, SessionUpdate, pending[index], 0);
    return TRUE;
}

void Window::dispatchPendingSessionUpdates() {
    EnumThreadWindows(GetCurrentThreadId(), dispatchPendingSessionUpdates, 0);
}

HWND createWindow(WindowManager& manager, LaunchOptions options, Config config, bool rememberSize, WindowStart start) {
    if (start == WindowStart::Launch && !Terminal::hasCapacity()) { MessageBeep(MB_ICONWARNING); return nullptr; }
    auto state = std::make_unique<Window>(manager, std::move(options), std::move(config), rememberSize, start);
    UINT dpi = GetDpiForSystem();
    int width = pixels(940, dpi), height = pixels(580, dpi);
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
    const auto title = !manager.configStatus.warning ? L"Still Terminal" : L"Still Terminal — configuration needs attention";
    return CreateWindowExW(WS_EX_APPWINDOW, ClassName, title, style,
                           x, y, width, height, nullptr, nullptr, instance, &state);
}

void openWindow(WindowManager& manager, LaunchOptions options, Config config) {
    if (const HWND window = createWindow(manager, std::move(options), std::move(config), true)) {
        ShowWindow(window, SW_SHOWNORMAL);
        UpdateWindow(window);
    }
}

#ifdef STILL_WINDOW_TESTS
#include "render_scheduling.inl"
#include "window_scenarios.inl"
#endif

Window::Window(WindowManager& manager, LaunchOptions options, Config config, bool rememberSize, WindowStart start) :
    config_(std::move(config)), bindings_(readBindings(config_.shortcuts)),
    graphics_(manager.devices), points_(config_.points),
    rememberSize_(rememberSize && !options.windowGrid), start_(start), manager_(manager) {
    initialLaunch_ = std::move(options);
}

Window::~Window() = default;

bool registerWindowClass(HINSTANCE module) {
    auto icon = LoadIconW(module, MAKEINTRESOURCEW(IDI_STILL));
    WNDCLASSEXW window{};
    window.cbSize = sizeof(window);
    window.style = CS_DBLCLKS;
    window.lpfnWndProc = Window::procedure;
    window.hInstance = module;
    window.hIcon = window.hIconSm = icon;
    window.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window.lpszClassName = ClassName;
    return RegisterClassExW(&window) != 0;
}

}
