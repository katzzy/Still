#include "window.h"
#include "kitty_image.h"
#include "diagnostics.h"
#include "win32_resource.h"
#include "resource.h"
#include "updates.h"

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
#include <semaphore>
#include <utility>
#ifdef STILL_WINDOW_TESTS
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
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
    static bool labelCache(Graphics& graphics) {
        Microsoft::WRL::ComPtr<IDWriteTextLayout> hot = graphics.labelLayout(L"Hot", 120, 24, false);
        if (!hot || graphics.labelLayout(L"Hot", 120, 24, true) == hot.Get() ||
            graphics.labelLayout(L"Hot", 100, 24, false) == hot.Get()) return false;
        for (int i = 0; i < 150; ++i) {
            if (!graphics.labelWidth(std::to_wstring(i)) ||
                graphics.labelLayout(L"Hot", 120, 24, false) != hot.Get()) return false;
        }
        if (graphics.labels_.size() != 128) return false;
        graphics.clearFontCaches();
        return graphics.labels_.empty();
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
enum class TerminalMenuAction : WPARAM {
    Paste, Copy, SelectAll, CopyCommand, SaveScreen, SaveSelection, SaveHistory, ClearScreen, SaveSnapshot, OpenSnapshot,
    ViewImage, CopyInput, InsertInput, OpenDirectory, RecentDirectories, DirectoryBase,
};
constexpr WPARAM ManageProfiles = static_cast<WPARAM>(-1);
constexpr WPARAM LaunchCodex = static_cast<WPARAM>(-2);
constexpr WPARAM LaunchClaude = static_cast<WPARAM>(-3);
constexpr WPARAM ShowSettings = static_cast<WPARAM>(-4);
constexpr WPARAM CheckUpdates = static_cast<WPARAM>(-6);
constexpr WPARAM OpenUpdate = static_cast<WPARAM>(-7);
constexpr WPARAM ShowAbout = static_cast<WPARAM>(-8);
static LPARAM configGeneration = 0;
static std::wstring configWarning;
HINSTANCE instance;
int windows = 0;
int closingWindows = 0;
bool timerFallback = false;

// Only the foreground window uses the precise wakeup. Keep its WM_TIMER as a
// fallback for modal message loops and systems without high-resolution timers.
static Win32Handle frameWake;
static HWND frameOwner = nullptr;

static constexpr UINT FrameProbe = WM_APP + 12;

static Win32Handle animationWake;
static HWND animationOwner = nullptr;

static bool armWake(HANDLE timer, FrameScheduler::Clock::duration delay) {
    if (!timer) return false;
    using TimerTicks = std::chrono::duration<LONGLONG, std::ratio<1, 10000000>>;
    LARGE_INTEGER due{};
    due.QuadPart = -std::chrono::ceil<TimerTicks>(delay).count();
    return SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) != FALSE;
}

static void scheduleFrameWake(HWND window, FrameScheduler::Clock::duration delay = FrameScheduler::QuietTime) {
    if (armWake(frameWake.get(), delay)) frameOwner = window;
}

static void cancelAnimationWake(HWND window) {
    if (animationOwner != window) return;
    animationOwner = nullptr;
    CancelWaitableTimer(animationWake.get());
}

static void dispatchAnimationWake() {
    if (auto owner = std::exchange(animationOwner, nullptr))
        SendMessageW(owner, WM_TIMER, FrameDeadlineTimer, 0);
}

static void cancelFrameWake(HWND window) {
    if (frameOwner != window) return;
    frameOwner = nullptr;
    CancelWaitableTimer(frameWake.get());
}

static void dispatchFrameWake() {
    if (auto owner = std::exchange(frameOwner, nullptr)) SendMessageW(owner, FrameProbe, 0, 0);
}

static ULONGLONG shutdownDeadline = 0;
static SRWLOCK shutdownLock = SRWLOCK_INIT;

static void scheduleShutdownTimer(PTP_TIMER timer, ULONGLONG milliseconds) {
    const ULONGLONG relative = 0ull - milliseconds * 10000;
    FILETIME due{static_cast<DWORD>(relative), static_cast<DWORD>(relative >> 32)};
    SetThreadpoolTimer(timer, &due, 0, 0);
}

static PTP_TIMER shutdownTimer() {
    static PTP_TIMER timer = CreateThreadpoolTimer([](PTP_CALLBACK_INSTANCE, void*, PTP_TIMER current) {
        AcquireSRWLockExclusive(&shutdownLock);
        if (shutdownDeadline) {
            const auto now = GetTickCount64();
            if (now >= shutdownDeadline) TerminateProcess(GetCurrentProcess(), ERROR_TIMEOUT);
            else scheduleShutdownTimer(current, shutdownDeadline - now);
        }
        ReleaseSRWLockExclusive(&shutdownLock);
    }, nullptr, nullptr);
    return timer;
}

void armShutdownDeadline() {
    if (!closingWindows || closingWindows != windows) return;
    const auto timer = shutdownTimer();
    AcquireSRWLockExclusive(&shutdownLock);
    if (!shutdownDeadline) {
        shutdownDeadline = GetTickCount64() + SessionShutdownGraceMs;
        if (timer) scheduleShutdownTimer(timer, SessionShutdownGraceMs);
    }
    ReleaseSRWLockExclusive(&shutdownLock);
}

static void cancelShutdownDeadline() {
    AcquireSRWLockExclusive(&shutdownLock);
    if (shutdownDeadline) {
        shutdownDeadline = 0;
        if (const auto timer = shutdownTimer()) SetThreadpoolTimer(timer, nullptr, 0, 0);
    }
    ReleaseSRWLockExclusive(&shutdownLock);
}

struct PopupMenu {
    struct Item {
        std::wstring label;
        WPARAM command;
        bool enabled = true;
        std::wstring shortcut;
        ULONGLONG lastFocused = 0;
    };

    PopupMenu(UINT dpi, const Config& config, UINT commandMessage, LPARAM commandContext = 0)
        : PopupMenu(dpi, ChromePalette(config, highContrastEnabled()), commandMessage, commandContext) {}

    PopupMenu(UINT dpi, const ChromePalette& colors, UINT commandMessage, LPARAM commandContext = 0) : dpi(dpi),
        commandMessage(commandMessage), commandContext(commandContext), palette(colors),
        surface(winColor(palette.panel)), highlight(winColor(palette.selected)),
        text(winColor(palette.ink)), edge(winColor(palette.edge)),
        highlightedText(winColor(palette.selectedInk)), disabledText(winColor(palette.disabled)) {
        LOGFONTW font{};
        font.lfHeight = -scale(13);
        font.lfWeight = FW_NORMAL;
        wcscpy_s(font.lfFaceName, L"Segoe UI");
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

    int scale(int dip) const { return MulDiv(dip, dpi, 96); }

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
        if (commandMessage == ShellChosen && static_cast<int>(draw.itemID) == defaultIndex) {
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, selected ? highlightedText : text);
            auto mark = row;
            mark.left += scale(8);
            DrawTextW(dc, L"✓", -1, &mark, DT_SINGLELINE | DT_VCENTER);
        }
        row.left += scale(commandMessage == ShellChosen ? 26 : 14);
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

    bool show(HWND parent, POINT anchor, const wchar_t* title, int aboveGap = 0);
    void close(bool restoreFocus);
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK listProcedure(HWND list, UINT message, WPARAM wparam, LPARAM lparam,
                                          UINT_PTR id, DWORD_PTR data);

    HWND owner{}, window{}, list{};
    UINT dpi;
    UINT commandMessage;
    LPARAM commandContext;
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
                    if (matches(item.label)) items.push_back(item);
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
        anchor = {caret.x, std::min(format.bottom, caret.y + MulDiv(18, GetDpiForWindow(edit), 96))};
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

bool PopupMenu::show(HWND parent, POINT anchor, const wchar_t* title, int aboveGap) {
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
    const auto commandContext = popup.commandContext;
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

namespace {
struct DialogApartment {
    const HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ~DialogApartment() { if (SUCCEEDED(result)) CoUninitialize(); }
};

HRESULT dialogPath(IFileDialog* dialog, std::wstring& path) {
    Microsoft::WRL::ComPtr<IShellItem> item;
    if (const auto result = dialog->GetResult(&item); FAILED(result)) return result;
    PWSTR raw = nullptr;
    const auto result = item->GetDisplayName(SIGDN_FILESYSPATH, &raw);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> selected(raw, CoTaskMemFree);
    if (SUCCEEDED(result)) path = selected.get();
    return result;
}
}

std::wstring chooseFolder(HWND owner) {
    DialogApartment apartment;
    const auto pick = [&](std::wstring& folder) -> HRESULT {
        if (FAILED(apartment.result)) return apartment.result;
        Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
        HRESULT result = CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
        if (FAILED(result)) return result;
        if (FAILED(result = dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
                                               FOS_NOCHANGEDIR))) return result;
        if (FAILED(result = dialog->SetTitle(L"Choose a starting folder"))) return result;
        if (FAILED(result = dialog->Show(owner))) return result;
        return dialogPath(dialog.Get(), folder);
    };
    std::wstring folder;
    const auto result = pick(folder);
    if (FAILED(result) && result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
        showNotice(owner, L"Still Terminal", L"Could not open the folder picker.");
    return folder;
}

namespace {
HRESULT commitTerminalDownload(const std::wstring& target, std::span<const uint8_t> bytes,
                               const auto& confirmOverwrite) {
    const auto separator = target.find_last_of(L"\\/");
    if (separator == target.npos) return E_INVALIDARG;
    GUID id{};
    if (const auto result = CoCreateGuid(&id); FAILED(result)) return result;
    wchar_t suffix[40]{};
    if (!StringFromGUID2(id, suffix, std::size(suffix))) return E_UNEXPECTED;
    const auto path = target.substr(0, separator + 1) + L".still-download-" + suffix + L".tmp";
    StagedFile staged(path);
    if (const auto result = staged.write(std::as_bytes(bytes)); FAILED(result)) return result;
    if (!MoveFileExW(path.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) {
        const auto error = GetLastError();
        if (error != ERROR_ALREADY_EXISTS && error != ERROR_FILE_EXISTS) return HRESULT_FROM_WIN32(error);
        if (!confirmOverwrite()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        if (!MoveFileExW(path.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH | MOVEFILE_REPLACE_EXISTING))
            return HRESULT_FROM_WIN32(GetLastError());
    }
    staged.committed();
    return S_OK;
}

using FileSlots = std::counting_semaphore<2>;
FileSlots viewerReads(2), snapshotReads(2), fileWrites(2);

template<class Result, class Work>
HRESULT startWindowFileJob(FileSlots& slots, HWND window, UINT_PTR timer, std::future<Result>& result, Work work) {
    if (result.valid()) return HRESULT_FROM_WIN32(ERROR_BUSY);
    try {
        std::packaged_task<Result()> task(std::move(work));
        auto pending = task.get_future();
        // Bound each kind of file operation, including stalled calls on network shares.
        if (!slots.try_acquire()) return HRESULT_FROM_WIN32(ERROR_BUSY);
        auto release = [](auto* semaphore) { semaphore->release(); };
        std::unique_ptr<FileSlots, decltype(release)> slot(&slots, release);
        if (!SetTimer(window, timer, 15, nullptr)) return E_FAIL;
        // A packaged task's future does not wait for a worker when the window closes.
        std::thread([task = std::move(task), slot = std::move(slot)]() mutable {
            task();
            slot.reset();
        }).detach();
        result = std::move(pending);
        return S_OK;
    } catch (...) {
        diagnoseException(DiagnosticOperation::Snapshot, 0);
        return E_FAIL;
    }
}
}

HRESULT startImageViewerRead(HWND window, UINT_PTR timer, std::future<ViewerImage>& result, std::wstring path,
                             std::shared_ptr<std::atomic_bool> cancelled) {
    return startWindowFileJob(viewerReads, window, timer, result,
        [path = std::move(path), cancelled = std::move(cancelled)]() -> ViewerImage {
            const auto bytes = readKittyImage(narrow(path), 0, 0, false, *cancelled);
            if (*cancelled) return {};
            auto image = decodeRaster(bytes, 64 * 1024 * 1024);
            if (*cancelled || image.bgra.empty()) return {};
            return std::make_shared<RasterImage>(std::move(image));
        });
}

void Window::saveTerminalDownload(Terminal::Download download) {
    const auto owner = window_;
    DialogApartment apartment;
    const auto save = [&]() -> HRESULT {
        if (FAILED(apartment.result)) return apartment.result;
        Microsoft::WRL::ComPtr<IFileSaveDialog> dialog;
        auto result = CoCreateInstance(__uuidof(FileSaveDialog), nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&dialog));
        if (FAILED(result)) return result;
        if (FAILED(result = dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR |
                                               FOS_NOREADONLYRETURN))) return result;
        if (FAILED(result = dialog->SetTitle(L"Save terminal download"))) return result;
        if (FAILED(result = dialog->SetFileName(download.name.c_str()))) return result;
        if (FAILED(result = dialog->Show(owner))) return result;
        std::wstring path;
        if (FAILED(result = dialogPath(dialog.Get(), path))) return result;
        if (!ownsWindow(owner, this)) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        return files_.startWrite(owner, Save::Download, std::move(path),
            [bytes = std::move(download.bytes)](const auto& target, const auto& confirm) {
                return commitTerminalDownload(target, bytes, confirm);
            });
    };
    const auto result = save();
    if (FAILED(result) && result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
        showNotice(owner, L"Still Terminal", L"Could not save the terminal download.");
}

void Window::saveTerminalOutput(OutputRange range) {
    if (!terminal()) return;
    const auto session = terminal()->id();
    DialogApartment apartment;
    const auto save = [&]() -> HRESULT {
        if (FAILED(apartment.result)) return apartment.result;
        Microsoft::WRL::ComPtr<IFileSaveDialog> dialog;
        auto result = CoCreateInstance(__uuidof(FileSaveDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
        if (FAILED(result)) return result;
        constexpr COMDLG_FILTERSPEC types[]{
            {L"Plain text (*.txt)", L"*.txt"}, {L"HTML (*.html)", L"*.html"}, {L"VT sequences (*.vt)", L"*.vt"},
        };
        constexpr GhosttyFormatterFormat formats[]{
            GHOSTTY_FORMATTER_FORMAT_PLAIN, GHOSTTY_FORMATTER_FORMAT_HTML, GHOSTTY_FORMATTER_FORMAT_VT,
        };
        if (FAILED(result = dialog->SetFileTypes(static_cast<UINT>(std::size(types)), types)) ||
            FAILED(result = dialog->SetDefaultExtension(L"txt")) ||
            FAILED(result = dialog->SetTitle(L"Save terminal output")) ||
            FAILED(result = dialog->SetFileName(L"terminal-output")) ||
            FAILED(result = dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR |
                                               FOS_NOREADONLYRETURN)) ||
            FAILED(result = dialog->Show(window_))) return result;
        UINT index = 0;
        if (FAILED(result = dialog->GetFileTypeIndex(&index))) return result;
        if (index == 0 || index > std::size(formats)) return E_INVALIDARG;
        std::wstring path;
        if (FAILED(result = dialogPath(dialog.Get(), path))) return result;
        if (!terminal() || terminal()->id() != session) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        if (files_.writing()) return HRESULT_FROM_WIN32(ERROR_BUSY);
        auto bytes = terminal()->exportOutput(range, formats[index - 1]);
        if (bytes.empty()) return HRESULT_FROM_WIN32(ERROR_NO_DATA);
        if (formats[index - 1] == GHOSTTY_FORMATTER_FORMAT_HTML)
            bytes = "<!doctype html><meta charset=\"utf-8\"><title>Terminal output</title>" + bytes;
        return files_.startWrite(window_, Save::Output, std::move(path),
            [bytes = std::move(bytes)](const auto& target, const auto& confirm) {
                return commitTerminalDownload(target,
                    {reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()}, confirm);
            });
    };
    const auto result = save();
    if (result == HRESULT_FROM_WIN32(ERROR_BUSY))
        showNotice(window_, L"Still Terminal", L"A save is already in progress. Try again when it finishes.");
    else if (FAILED(result) && result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
        showNotice(window_, L"Still Terminal", L"Could not save the requested terminal output.");
}

void Window::saveTerminalSnapshot() {
    if (!terminal()) return;
    const auto session = terminal()->id();
    DialogApartment apartment;
    const auto save = [&]() -> HRESULT {
        if (FAILED(apartment.result)) return apartment.result;
        Microsoft::WRL::ComPtr<IFileSaveDialog> dialog;
        auto result = CoCreateInstance(__uuidof(FileSaveDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
        if (FAILED(result)) return result;
        constexpr COMDLG_FILTERSPEC type{L"Still snapshot (*.stillsnapshot)", L"*.stillsnapshot"};
        if (FAILED(result = dialog->SetFileTypes(1, &type)) ||
            FAILED(result = dialog->SetDefaultExtension(L"stillsnapshot")) ||
            FAILED(result = dialog->SetTitle(L"Save terminal snapshot")) ||
            FAILED(result = dialog->SetFileName(L"terminal")) ||
            FAILED(result = dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR |
                                               FOS_NOREADONLYRETURN)) ||
            FAILED(result = dialog->Show(window_))) return result;
        std::wstring path;
        if (FAILED(result = dialogPath(dialog.Get(), path))) return result;
        if (destroyed_ || !terminal() || terminal()->id() != session) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        if (files_.writing()) return HRESULT_FROM_WIN32(ERROR_BUSY);
        return startSnapshotWrite(std::move(path), focus()->terminal);
    };
    const auto result = save();
    if (result == HRESULT_FROM_WIN32(ERROR_BUSY))
        showNotice(window_, L"Still Terminal", L"A save is already in progress. Try again when it finishes.");
    else if (FAILED(result) && result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
        showNotice(window_, L"Still Terminal", L"Could not save the terminal snapshot.");
}

template<class Work>
HRESULT WindowFileTasks::startRead(HWND window, Work work) {
    return startWindowFileJob(snapshotReads, window, FileTimer, snapshotRead_, std::move(work));
}

template<class Work>
HRESULT WindowFileTasks::startWrite(HWND window, Save kind, std::wstring path, Work work) {
    if (writing()) return HRESULT_FROM_WIN32(ERROR_BUSY);
    kind_ = kind;
    target_ = path;
    conflict_ = std::make_shared<std::atomic_bool>(false);
    approval_ = {};
    // Keep the staged file on the worker, including cleanup after a refused replacement.
    return startWindowFileJob(fileWrites, window, FileTimer, write_,
        [path = std::move(path), work = std::move(work), conflict = conflict_,
         answer = approval_.get_future()]() mutable {
            return work(path, [&] {
                conflict->store(true);
                try {
                    return answer.get();
                } catch (const std::future_error&) {
                    return false;
                }
            });
        });
}

bool WindowFileTasks::advance(std::vector<Terminal*>& loading) {
    bool completed = false;
    const auto started = std::chrono::steady_clock::now();
    while (!loading.empty()) {
        nextSnapshotRestore_ %= loading.size();
        if (loading[nextSnapshotRestore_]->loadSnapshotStep()) {
            ++nextSnapshotRestore_;
        } else {
            loading.erase(loading.begin() + nextSnapshotRestore_);
            completed = true;
        }
        if (std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(4)) break;
    }
    return completed;
}

HRESULT Window::startSnapshotWrite(std::wstring path, std::shared_ptr<Terminal> session) {
    return files_.startWrite(window_, Save::Snapshot, std::move(path),
        [session = std::move(session)](const auto& target, const auto& confirm) mutable -> HRESULT {
            auto snapshot = session->encodeSnapshot();
            session.reset();
            if (!snapshot) return HRESULT_FROM_WIN32(ERROR_NO_DATA);
            return commitTerminalDownload(target, snapshot->bytes, confirm);
        });
}

HRESULT Window::finishWrite() {
    try {
        return files_.takeWrite();
    } catch (...) {
        diagnoseException(DiagnosticOperation::Snapshot, 0);
        return E_FAIL;
    }
}

void Window::openTerminalSnapshot() {
    DialogApartment apartment;
    const auto open = [&]() -> HRESULT {
        if (FAILED(apartment.result)) return apartment.result;
        Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
        auto result = CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
        if (FAILED(result)) return result;
        constexpr COMDLG_FILTERSPEC type{L"Still snapshot (*.stillsnapshot)", L"*.stillsnapshot"};
        if (FAILED(result = dialog->SetFileTypes(1, &type)) ||
            FAILED(result = dialog->SetTitle(L"Open terminal snapshot")) ||
            FAILED(result = dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_NOCHANGEDIR)) ||
            FAILED(result = dialog->Show(window_))) return result;
        std::wstring path;
        if (FAILED(result = dialogPath(dialog.Get(), path))) return result;
        return startSnapshotRead(std::move(path));
    };
    const auto result = open();
    if (result == HRESULT_FROM_WIN32(ERROR_BUSY))
        showNotice(window_, L"Still Terminal", L"Another snapshot is still opening. Try again when it finishes.");
    else if (FAILED(result) && result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
        showNotice(window_, L"Still Terminal", L"Could not open the terminal snapshot. Check its size and Still version.");
}

HRESULT Window::startSnapshotRead(std::wstring path) {
    if (destroyed_) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
    if (!Terminal::hasCapacity()) return HRESULT_FROM_WIN32(ERROR_TOO_MANY_SESS);
    return files_.startRead(window_,
        [path = std::move(path), compressHistory = config_.scrollbackCompression]() -> SnapshotFile {
        Win32Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (!file) return {HRESULT_FROM_WIN32(GetLastError()), {}, {}};
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file.get(), &size)) return {HRESULT_FROM_WIN32(GetLastError()), {}, {}};
        if (size.QuadPart <= 0 || size.QuadPart > static_cast<LONGLONG>(Terminal::SnapshotFileLimit))
            return {HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE), {}, {}};
        auto buffer = Terminal::allocateSnapshotBuffer(static_cast<size_t>(size.QuadPart));
        if (!buffer) return {E_OUTOFMEMORY, {}, {}};
        auto& bytes = buffer->bytes;
        for (size_t offset = 0; offset < bytes.size();) {
            DWORD count = 0;
            if (!ReadFile(file.get(), bytes.data() + offset,
                          static_cast<DWORD>(std::min<size_t>(1024 * 1024, bytes.size() - offset)),
                          &count, nullptr)) return {HRESULT_FROM_WIN32(GetLastError()), {}, {}};
            if (!count) return {HRESULT_FROM_WIN32(ERROR_HANDLE_EOF), {}, {}};
            offset += count;
        }
        HRESULT status = S_OK;
        auto restore = Terminal::prepareSnapshot(std::move(*buffer), compressHistory, status);
        if (!restore) return {status, {}, {}};
        return {S_OK, path.substr(path.find_last_of(L"\\/") + 1), std::move(restore)};
    });
}

HRESULT Window::finishSnapshotRead() {
    try {
        auto file = files_.takeRead();
        if (FAILED(file.status)) return file.status;
        // Other tabs or windows may have filled the process session limit during the read.
        if (!Terminal::hasCapacity()) return HRESULT_FROM_WIN32(ERROR_TOO_MANY_SESS);
        auto root = pane(config_.directory, config_.shell);
        auto* leaf = root.get();
        auto& session = *leaf->terminal;
        if (!session.openSnapshot(std::move(file.restore), std::move(file.name)))
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        beginSessionSwitch();
        workspace_.add(std::move(root));
        layout();
        finishSessionSwitch();
        return S_OK;
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    } catch (...) {
        diagnoseException(DiagnosticOperation::Snapshot, 0);
        return E_FAIL;
    }
}

void Window::advanceFileTasks() {
    if (destroyed_) {
        files_.cancel();
        KillTimer(window_, FileTimer);
        return;
    }
    HRESULT opened = S_OK;
    if (files_.readReady())
        opened = finishSnapshotRead();

    std::vector<Terminal*> loading;
    for (auto& tab : workspace_.tabs())
        visitLeaves(*tab.root, [&](Pane& pane) {
            if (pane.terminal->snapshotLoading()) {
                tab.invalidateLabel();
                loading.push_back(pane.terminal.get());
            }
        });
    const bool changed = !loading.empty();
    const bool completed = files_.advance(loading);
    if (loading.empty() && files_.idle()) KillTimer(window_, FileTimer);
    if (completed) layout();
    if (changed) redraw();
    if (FAILED(opened)) {
        const auto* message = opened == E_OUTOFMEMORY
            ? L"Could not open the terminal snapshot. Close other snapshot tabs to free memory, then try again."
            : L"Could not open the terminal snapshot. Check its size and Still version.";
        showNotice(window_, L"Still Terminal", message);
        return;
    }
    if (!destroyed_ && !closeReviewActive_ && files_.writing()) advanceSave();
}

void Window::advanceSave() {
    const auto owner = window_;
    const auto kind = files_.kind();
    if (files_.needsApproval()) {
        const auto message = L"Replace the existing file?\r\n\r\n" + files_.target();
        const auto title = kind == Save::Snapshot ? L"Save terminal snapshot" :
                           kind == Save::Output ? L"Save terminal output" : L"Save terminal download";
        closeReviewActive_ = true;
        const bool replace = showNotice(owner, title, message.c_str(), L"&Replace");
        if (!ownsWindow(owner, this)) return;
        closeReviewActive_ = false;
        files_.approve(replace);
    } else if (files_.writeReady()) {
        const auto written = finishWrite();
        if (FAILED(written) && written != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
            const auto message = kind == Save::Snapshot ? L"Could not save the terminal snapshot." :
                                 kind == Save::Output ? L"Could not save the requested terminal output." :
                                                        L"Could not save the terminal download.";
            showNotice(owner, L"Still Terminal", message);
            if (!ownsWindow(owner, this)) return;
        }
        if (terminal()) terminal()->notifyPendingDownload();
        if (files_.takeClose()) closeWindowSessions();
    } else if (files_.closeExpired()) {
        files_.cancelClose();
        closeReviewActive_ = true;
        const bool close = showNotice(owner, L"File still saving",
            L"Closing may interrupt the save. Cancel keeps this window open and lets the save continue.", L"Close &anyway");
        if (!ownsWindow(owner, this)) return;
        closeReviewActive_ = false;
        if (close) closeWindowSessions(false);
    }
}

static std::vector<Window*> threadWindows() {
    struct Enumeration {
        std::vector<Window*> windows;
        std::exception_ptr failed;
    } enumeration;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND handle, LPARAM context) -> BOOL {
        auto& result = *reinterpret_cast<Enumeration*>(context);
        try {
            if (reinterpret_cast<WNDPROC>(GetClassLongPtrW(handle, GCLP_WNDPROC)) == Window::procedure)
                if (auto* window = reinterpret_cast<Window*>(GetWindowLongPtrW(handle, GWLP_USERDATA)))
                    result.windows.push_back(window);
            return TRUE;
        } catch (...) {
            result.failed = std::current_exception();
            return FALSE;
        }
    }, reinterpret_cast<LPARAM>(&enumeration));
    if (enumeration.failed) std::rethrow_exception(enumeration.failed);
    return std::move(enumeration.windows);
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

void Window::collectSessions(PopupMenu& menu, bool local) {
    size_t number = 0;
    for (auto& tab : workspace_.tabs()) {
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
            menu.sessions.emplace_back(window_, term.id());
            const bool attention = pane.notificationPending ||
                term.programSummary().command == ProgramStatus::CommandState::Failed;
            menu.options.push_back({std::move(label), menu.sessions.size(), true,
                                    attention ? L"Attention" : local && &pane == focus() ? L"Current" : L"", pane.lastFocused});
        });
    }
}

void Window::activateSession(UINT_PTR id) {
    if (destroyed_ || !IsWindowEnabled(window_)) return;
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

void Window::openPicker(ShortcutAction mode) {
    if (!focus()) return;
    if (popup_ && popup_->window) popup_->close(false);
    auto menu = std::make_unique<PopupMenu>(dpi_, config_, PickerChosen, static_cast<LPARAM>(mode));
    menu->history = true;
    const bool sessions = mode == ShortcutAction::Sessions;
    const bool rename = mode == ShortcutAction::RenameTab;
    const auto title = sessions ? L"Switch session" : rename ? L"Rename tab" : L"Command palette";
    menu->prompt = std::wstring(title) + L"   ›   ";
    if (sessions) {
        for (auto* owner : threadWindows())
            if (!owner->destroyed_) owner->collectSessions(*menu, owner == this);
        menu->rankSessions();
    } else if (!rename) {
        auto order = recentCommands_;
        for (size_t i = 0; !shortcutName(i).empty(); ++i) {
            const auto action = static_cast<ShortcutAction>(i);
            if (action != ShortcutAction::Palette && std::find(order.begin(), order.end(), action) == order.end())
                order.push_back(action);
        }
        for (auto action : order) {
            std::wstring label(shortcutName(static_cast<size_t>(action)));
            bool upper = true;
            for (auto& c : label) {
                if (c == L'-') c = L' ';
                if (upper) c = static_cast<wchar_t>(towupper(c));
                upper = c == L' ';
            }
            auto hint = actionHint(config_.shortcutStyle, bindings_, action);
            bool enabled = true;
            if (action == ShortcutAction::Leader && hint.empty()) {
                enabled = false;
                hint = L"Assign a shortcut first";
            }
            if ((action >= ShortcutAction::FocusLeft && action <= ShortcutAction::EqualizePanes) ||
                action == ShortcutAction::PreviousPane || action == ShortcutAction::NextPane) {
                if (workspace_.tabs()[workspace_.active()].root->terminal) {
                    enabled = false;
                    hint = L"Requires a split";
                }
            }
            if (action >= ShortcutAction::Tab1 && action <= ShortcutAction::Tab9 &&
                static_cast<size_t>(action) - static_cast<size_t>(ShortcutAction::Tab1) >= workspace_.tabs().size()) {
                enabled = false;
                hint = L"Tab unavailable";
            }
            if ((action == ShortcutAction::MoveTabLeft && !workspace_.active()) ||
                (action == ShortcutAction::MoveTabRight && workspace_.active() + 1 == workspace_.tabs().size()) ||
                (action == ShortcutAction::LastTab && workspace_.lastTab() == workspace_.active()) ||
                ((action == ShortcutAction::PreviousTab || action == ShortcutAction::NextTab) && workspace_.tabs().size() < 2)) {
                enabled = false;
                hint = L"No target tab";
            }
            if (action >= ShortcutAction::FocusLeft && action <= ShortcutAction::FocusRight && enabled &&
                !workspace_.neighbor((action == ShortcutAction::FocusRight) - (action == ShortcutAction::FocusLeft),
                                     (action == ShortcutAction::FocusDown) - (action == ShortcutAction::FocusUp))) {
                enabled = false;
                hint = L"No adjacent pane";
            }
            if (action >= ShortcutAction::ResizeLeft && action <= ShortcutAction::ResizeRight &&
                workspace_.tabs()[workspace_.active()].maximized) {
                enabled = false;
                hint = L"Restore panes first";
            }
            if (action == ShortcutAction::Copy && !terminal()->hasSelection()) {
                enabled = false;
                hint = L"No selection";
            }
            menu->options.push_back({std::move(label), static_cast<WPARAM>(action), enabled, std::move(hint)});
        }
        std::stable_partition(menu->options.begin(), menu->options.end(), [](const auto& item) { return item.enabled; });
    }
    menu->filterHistory();
    RECT client{};
    GetClientRect(window_, &client);
    POINT anchor{(client.right - menu->width(window_)) / 2, header() + scale(12)};
    ClientToScreen(window_, &anchor);
    if (!menu->show(window_, anchor, title)) return;
    popup_ = std::move(menu);
    if (sessions) {
        EnumWindows([](HWND peer, LPARAM request) -> BOOL {
            if (peerWindow(peer)) PostMessageW(peer, QuerySessions, static_cast<WPARAM>(request), 0);
            return TRUE;
        }, reinterpret_cast<LPARAM>(window_));
    }
}

void Window::openShellMenu() {
    if (popup_ && popup_->window) {
        const bool shellMenu = popup_->commandMessage == ShellChosen;
        popup_->close(true);
        if (shellMenu) return;
    }
    auto popup = std::make_unique<PopupMenu>(dpi_, config_, ShellChosen, configGeneration);
    const bool powerShell7 = !shellPath(Shell::PowerShell7, config_).empty();
    populateShellMenu(*popup, !shellPath(Shell::Bash, config_).empty(), powerShell7,
                      detectLaunchProfile(CodexProfileName).has_value(), detectLaunchProfile(ClaudeProfileName).has_value(),
                      !powerShell7 && !powerShell7Alias().empty());
    popup->dividers.push_back(popup->items.size());
    popup->append(L"Manage profiles…", ManageProfiles);
    popup->append(configWarning.empty() ? L"Settings…" : L"Settings…  ·  Config error", ShowSettings,
                  false, true, actionHint(config_.shortcutStyle, bindings_, ShortcutAction::OpenConfig));
    popup->dividers.push_back(popup->items.size());
    if (const auto version = availableUpdate(); !version.empty())
        popup->append(L"Update available · " + std::wstring(version), OpenUpdate);
    else if (updateCheckInProgress()) popup->append(L"Checking for updates…", CheckUpdates, false, false);
    else popup->append(L"Check for updates…", CheckUpdates);
    popup->append(L"About Still Terminal…", ShowAbout);
    POINT anchor{chrome_.plus.left, chrome_.shellMenu.bottom + scale(3)};
    ClientToScreen(window_, &anchor);
    if (popup->show(window_, anchor, L"Choose Launch Profile", scale(32))) popup_ = std::move(popup);
}

void Window::populateShellMenu(PopupMenu& popup, bool hasBash, bool hasPowerShell7, bool hasCodex,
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
    if (destroyed_ || workspace_.tabs().empty()) return;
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
    if (popup_ && popup_->window) popup_->close(false);
    focusPane(pane);
    SetFocus(window_);

    auto popup = std::make_unique<PopupMenu>(dpi_, config_, TerminalMenuChosen, static_cast<LPARAM>(pane->terminal->id()));
    menuImage_ = targetImage;
    if (targetImage) popup->append(L"View Image", static_cast<WPARAM>(TerminalMenuAction::ViewImage));
    popup->append(L"Paste", static_cast<WPARAM>(TerminalMenuAction::Paste), false, !pane->terminal->readOnly());
    popup->append(L"Copy", static_cast<WPARAM>(TerminalMenuAction::Copy), false, pane->terminal->hasSelection());
    popup->append(L"Select All", static_cast<WPARAM>(TerminalMenuAction::SelectAll));
    const bool output = pane->terminal->trackCommandOutput(cell);
    const bool input = output && !pane->terminal->commandInput().empty();
    popup->append(L"Copy Command", static_cast<WPARAM>(TerminalMenuAction::CopyInput), false, input);
    popup->append(L"Insert Command", static_cast<WPARAM>(TerminalMenuAction::InsertInput), false,
                  input && pane->terminal->atShellPrompt());
    popup->append(L"Copy This Command's Output", static_cast<WPARAM>(TerminalMenuAction::CopyCommand), false, output);
    popup->append(L"Open Current Directory", static_cast<WPARAM>(TerminalMenuAction::OpenDirectory),
                  false, !pane->terminal->readOnly());
    popup->append(L"Recent Directories…", static_cast<WPARAM>(TerminalMenuAction::RecentDirectories),
                  false, !recentDirectories_.empty());
    popup->append(L"Save Screen…", static_cast<WPARAM>(TerminalMenuAction::SaveScreen));
    popup->append(L"Save Selection…", static_cast<WPARAM>(TerminalMenuAction::SaveSelection),
                  false, pane->terminal->hasSelection());
    popup->append(L"Save History…", static_cast<WPARAM>(TerminalMenuAction::SaveHistory));
    popup->append(L"Clear Screen", static_cast<WPARAM>(TerminalMenuAction::ClearScreen), false, !pane->terminal->readOnly());
    if (Terminal::snapshotsAvailable()) {
        popup->append(L"Save Snapshot…", static_cast<WPARAM>(TerminalMenuAction::SaveSnapshot),
                      false, !pane->terminal->snapshotLoading() && !pane->terminal->snapshotIncomplete());
        popup->append(L"Open Snapshot…", static_cast<WPARAM>(TerminalMenuAction::OpenSnapshot));
    }
    if (popup->show(window_, screenPoint, L"Terminal Context Menu")) popup_ = std::move(popup);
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

void SearchBar::setFont(int height) {
    LOGFONTW description{};
    description.lfHeight = -height;
    description.lfWeight = FW_NORMAL;
    wcscpy_s(description.lfFaceName, L"Segoe UI");
    const auto font = CreateFontIndirectW(&description);
    if (!font) return;
    for (auto child : {searchInput_, searchNext_, searchClose_})
        SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    if (searchFont_) DeleteObject(searchFont_);
    searchFont_ = font;
}

bool SearchBar::show(HWND owner, bool show, int height, const ChromePalette& palette) {
    if (show && !searchInput_) {
        searchInput_ = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL,
            0, 0, 0, 0, owner, reinterpret_cast<HMENU>(SearchInput), instance, nullptr);
        searchNext_ = CreateWindowExW(0, L"BUTTON", L"Find", WS_CHILD | BS_OWNERDRAW,
            0, 0, 0, 0, owner, reinterpret_cast<HMENU>(SearchNext), instance, nullptr);
        searchClose_ = CreateWindowExW(0, L"BUTTON", L"Close", WS_CHILD | BS_OWNERDRAW,
            0, 0, 0, 0, owner, reinterpret_cast<HMENU>(SearchClose), instance, nullptr);
        if (!searchInput_ || !searchNext_ || !searchClose_) {
            for (auto* child : {&searchInput_, &searchNext_, &searchClose_})
                if (*child) DestroyWindow(std::exchange(*child, nullptr));
            return false;
        }
        setFont(height);
        styleChromeEdit(searchInput_, palette);
        styleChromeButton(searchNext_);
        styleChromeButton(searchClose_);
        SendMessageW(searchInput_, EM_SETLIMITTEXT, 2048, 0);
    }
    for (auto child : {searchInput_, searchNext_, searchClose_}) if (child) ShowWindow(child, show ? SW_SHOW : SW_HIDE);
    if (show) {
        SetFocus(searchInput_);
        SendMessageW(searchInput_, EM_SETSEL, 0, -1);
    }
    return true;
}

std::wstring SearchBar::query() const {
    std::wstring query(static_cast<size_t>(GetWindowTextLengthW(searchInput_)) + 1, L'\0');
    query.resize(GetWindowTextW(searchInput_, query.data(), static_cast<int>(query.size())));
    return query;
}

void Window::toggleSearch(bool show) {
    cancelDrag();
    if (!searchBar_.show(window_, show, scale(13), palette_)) return;
    if (!show) {
        resetSearch();
        SetFocus(window_);
    }
    layout();
    redraw();
}

void Window::search(bool reverse) {
    if (!searching() || !terminal()) return;
    auto query = searchBar_.query();
    KillTimer(window_, SearchTimer);
    auto result = terminal()->find(query, reverse);
    if (!result && !SetTimer(window_, SearchTimer, 10, nullptr))
        result = L"Press Enter to retry";
    showSearchResult(std::move(result));
}

void Window::resetSearch() {
    KillTimer(window_, SearchTimer);
    if (terminal()) terminal()->clearSearch();
    searchBar_.clear();
}

void Window::showSearchResult(std::optional<std::wstring> result) {
    if (result) {
        KillTimer(window_, SearchTimer);
        if (copying_ && terminal()) {
            const auto& rows = terminal()->frame().rows;
            for (size_t y = 0; y < rows.size(); ++y) {
                const auto& row = rows[y];
                const auto hit = std::ranges::find(row, true, &Cell::selected);
                if (hit == row.end()) continue;
                copyCell_ = {static_cast<LONG>(hit - row.begin()), static_cast<LONG>(y)};
                break;
            }
        }
    }
    searchBar_.showResult(std::move(result));
    redraw();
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
    styleWindowFrame(window_, palette_);
}

void Window::openConfig() {
    openSettings(window_, settingsConfig(window_).value_or(config_),
                 configWarning.empty() ? SettingsTarget::Default : SettingsTarget::File);
}

std::optional<Config> Window::settingsConfig(HWND owner) {
    if (!owner || reinterpret_cast<WNDPROC>(GetClassLongPtrW(owner, GCLP_WNDPROC)) != procedure)
        return std::nullopt;
    const auto* state = reinterpret_cast<Window*>(GetWindowLongPtrW(owner, GWLP_USERDATA));
    if (!state || state->destroyed_) return std::nullopt;
    auto config = state->config_;
    if (state->graphicsReady_ && !state->graphics_.fontFamily().empty())
        config.font = state->graphics_.fontFamily();
    return config;
}

void Window::showConfigStatus(const std::wstring& error) {
    configWarning = error;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND handle, LPARAM) -> BOOL {
        if (reinterpret_cast<WNDPROC>(GetClassLongPtrW(handle, GCLP_WNDPROC)) == procedure)
            SetWindowTextW(handle, configWarning.empty() ? L"Still Terminal" : L"Still Terminal — configuration needs attention");
        return TRUE;
    }, 0);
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
        HWND handle;
    };
    auto targets = threadWindows();
    std::erase_if(targets, [](Window* window) { return window->destroyed_; });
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
                      window->window_};
        update.layoutChanged |= static_cast<bool>(update.font) || previous.tabTitle != config.tabTitle;
        updates.push_back(std::move(update));
    }
    if (validateOnly) return true;
    const auto current = [](const Update& update) {
        return reinterpret_cast<Window*>(GetWindowLongPtrW(update.handle, GWLP_USERDATA)) == update.window &&
               !update.window->destroyed_;
    };
    // Release keys using the old encoder before committing the new settings.
    for (const auto& update : updates)
        if (update.keysChanged && current(update)) update.window->releaseKeys();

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
    setUpdatePreferences(config.automaticUpdateChecks, config.updateChannel);

    for (const auto& update : updates) {
        if (!current(update)) continue;
        try {
            auto& window = *update.window;
            if (window.popup_ && window.popup_->window) window.popup_->close(false);
            if (!current(update)) continue;
            if (update.colorsChanged) window.updateCaption();
            if (update.colorsChanged && window.searchBar_.input()) InvalidateRect(window.searchBar_.input(), nullptr, TRUE);
            if (update.layoutChanged) window.layout();
            window.redraw();
        } catch (...) {
            diagnoseException(DiagnosticOperation::WindowMessage);
            if (current(update)) {
                SetTimer(update.handle, StartupTimer, 100, nullptr);
                InvalidateRect(update.handle, nullptr, FALSE);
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
    cancelAnimationWake(window_);
    if (delay <= FrameScheduler::Clock::duration::zero()) return;
    // The modal-loop fallback stays armed independently of the foreground wake.
    if (activated_ && armWake(animationWake.get(), delay)) animationOwner = window_;
    const auto ms = static_cast<UINT>(std::chrono::ceil<std::chrono::milliseconds>(delay).count());
    if (!SetTimer(window_, FrameDeadlineTimer, ms, nullptr)) {
        scheduler_.setFallback(GetTickCount64() + ms);
        timerFallback = true;
    }
}

void Window::finishOutputFrame() {
    if (benchmarkStagesEnabled()) benchmarkEvent(L"workload-timer-fired");
    KillTimer(window_, FrameTimer);
    cancelFrameWake(window_);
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

LRESULT Window::handle(UINT message, WPARAM wparam, LPARAM lparam) {
    if (taskbar_.created(message)) {
        if (!destroyed_ && taskbar_.connect()) updateTaskbarProgress();
        return 0;
    }
    if (const auto input = inputMessage(message, wparam, lparam)) return *input;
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
        if (destroyed_ || closeReviewActive_ || lparam != configGeneration) return 0;
        if (wparam == ShowSettings) openConfig();
        else if (wparam == CheckUpdates && !updateCheckInProgress()) checkForUpdates(window_);
        else if (wparam == OpenUpdate) openUpdateRelease(window_);
        else if (wparam == ShowAbout) showNotice(window_, L"About Still Terminal", L"Version " STILL_VERSION);
        else if (wparam == ManageProfiles) openSettings(window_, settingsConfig(window_).value_or(config_), SettingsTarget::Profiles);
        else if (wparam == LaunchCodex || wparam == LaunchClaude) {
            const auto* name = wparam == LaunchCodex ? CodexProfileName : ClaudeProfileName;
            if (const auto profile = resolveLaunchProfile(config_, name)) newTab({}, std::nullopt, &*profile);
            else showNotice(window_, L"Still Terminal", (std::wstring(name) + L" is no longer available.").c_str());
        } else {
            WPARAM command = 0;
            for (const auto shell : BuiltinShells) {
                if (wparam != command++) continue;
                // Resolve the selected shell again so the session can recover if it disappeared.
                newTab({}, shell, nullptr, availableShellPath(shell, config_, true).value_or(std::wstring{}));
                return 0;
            }
            if (const auto index = wparam - std::size(BuiltinShells); index < config_.profiles.size())
                newTab({}, std::nullopt, &config_.profiles[index]);
        }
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
        if (destroyed_ || !peerWindow(requester) ||
            GetAncestor(GetForegroundWindow(), GA_ROOTOWNER) != requester) return 0;
        PopupMenu list(dpi_, palette_, PickerChosen);
        collectSessions(list, false);
        if (list.options.empty()) return 0;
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
        return 0;
    }
    case WM_COPYDATA: {
        const auto peer = reinterpret_cast<HWND>(wparam);
        const auto* data = reinterpret_cast<const COPYDATASTRUCT*>(lparam);
        if (!popup_ || !popup_->list || popup_->commandMessage != PickerChosen ||
            popup_->commandContext != static_cast<LPARAM>(ShortcutAction::Sessions) ||
            !data || data->dwData != SessionListVersion || !data->lpData || data->cbData % sizeof(SessionEntry) ||
            data->cbData > SessionLimit * sizeof(SessionEntry) || !peerWindow(peer) ||
            std::ranges::any_of(popup_->sessions, [peer](auto session) { return session.first == peer; })) return FALSE;
        const auto* entries = static_cast<const SessionEntry*>(data->lpData);
        for (size_t i = 0; i < data->cbData / sizeof(SessionEntry); ++i) {
            const auto& entry = entries[i];
            if (!entry.id || entry.label[std::size(entry.label) - 1]) continue;
            popup_->sessions.emplace_back(peer, entry.id);
            popup_->options.push_back({entry.label, popup_->sessions.size(), true,
                                       entry.attention ? L"Attention" : L"Other window", entry.lastFocused});
        }
        popup_->rankSessions();
        popup_->filterHistory();
        return TRUE;
    }
    case ActivateSession:
        if (GetForegroundWindow() == window_) activateSession(wparam);
        return 0;
    case PickerChosen: {
        if (!popup_ || popup_->commandMessage != PickerChosen || popup_->commandContext != lparam ||
            popup_->window || !focus()) return 0;
        auto menu = std::move(popup_);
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
                for (auto* owner : threadWindows())
                    if (owner->window_ == handle) owner->activateSession(id);
            }
        } else if (std::ranges::any_of(menu->items, [&](const auto& item) {
            return item.enabled && item.command == wparam;
        })) {
            const auto action = static_cast<ShortcutAction>(wparam);
            std::erase(recentCommands_, action);
            recentCommands_.insert(recentCommands_.begin(), action);
            execute(action);
        }
        return 0;
    }
    case TerminalMenuChosen:
        if (destroyed_ || !terminal() || terminal()->id() != static_cast<UINT_PTR>(lparam)) return 0;
        if (wparam >= static_cast<WPARAM>(TerminalMenuAction::DirectoryBase)) {
            const auto index = wparam - static_cast<WPARAM>(TerminalMenuAction::DirectoryBase);
            if (index < menuDirectories_.size()) newTab(menuDirectories_[index]);
            return 0;
        }
        switch (static_cast<TerminalMenuAction>(wparam)) {
        case TerminalMenuAction::DirectoryBase: break;
        case TerminalMenuAction::RecentDirectories: {
            menuDirectories_ = recentDirectories_;
            auto menu = std::make_unique<PopupMenu>(dpi_, config_, TerminalMenuChosen, lparam);
            for (size_t i = 0; i < menuDirectories_.size(); ++i)
                menu->append(menuDirectories_[i], static_cast<WPARAM>(TerminalMenuAction::DirectoryBase) + i);
            POINT anchor{};
            GetCursorPos(&anchor);
            if (menu->show(window_, anchor, L"Open Directory in New Tab")) popup_ = std::move(menu);
            break;
        }
        case TerminalMenuAction::OpenDirectory: {
            const auto path = terminal()->directory();
            if (directoryExists(path)) ShellExecuteW(window_, L"explore", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        }
        case TerminalMenuAction::CopyInput: {
            const auto text = terminal()->commandInput();
            if (!text.empty()) writeClipboard(window_, text);
            break;
        }
        case TerminalMenuAction::InsertInput: {
            auto text = terminal()->commandInput();
            if (text.empty() || !terminal()->atShellPrompt()) break;
            auto result = terminal()->paste(text, false);
            if (result == PasteResult::NeedsConfirmation) {
                const auto owner = window_;
                if (!reviewPaste(owner, text, config_, points_) || !ownsWindow(owner, this)) return 0;
                auto* target = focusedSession(static_cast<UINT_PTR>(lparam));
                if (!target || !target->atShellPrompt()) return 0;
                result = target->paste(text, true);
            }
            showPasteResult(result);
            break;
        }
        case TerminalMenuAction::Paste: paste(); break;
        case TerminalMenuAction::Copy: copy(); break;
        case TerminalMenuAction::SelectAll:
            resetSearch();
            terminal()->selectAll();
            redraw();
            break;
        case TerminalMenuAction::CopyCommand: copy(true); break;
        case TerminalMenuAction::SaveScreen: saveTerminalOutput(OutputRange::Viewport); break;
        case TerminalMenuAction::SaveSelection: saveTerminalOutput(OutputRange::Selection); break;
        case TerminalMenuAction::SaveHistory: saveTerminalOutput(OutputRange::History); break;
        case TerminalMenuAction::SaveSnapshot: saveTerminalSnapshot(); break;
        case TerminalMenuAction::OpenSnapshot: openTerminalSnapshot(); break;
        case TerminalMenuAction::ViewImage: openImage(menuImage_.lock()); break;
        case TerminalMenuAction::ClearScreen:
            resetSearch();
            terminal()->clearScreen();
            redraw();
            break;
        }
        return 0;
    case WM_GETOBJECT:
        if (static_cast<LONG>(lparam) == UiaRootObjectId && !destroyed_) {
            if (!accessibilityObserved_) {
                accessibilityObserved_ = true;
                updateAccessibility();
            }
            return accessibleWindowObject(accessibility_, wparam, lparam);
        }
        break;
    case AccessibilityScroll:
    case AccessibilityInvoke:
        if (destroyed_ || workspace_.tabs().empty()) return 0;
        if (message == AccessibilityInvoke && wparam == AccessibleItem::Tab) {
            for (size_t index = 0; index < workspace_.tabs().size(); ++index)
                if (workspace_.tabs()[index].id == static_cast<UINT_PTR>(lparam)) { selectTab(index); break; }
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
            SendMessageW(tabTip_, TTM_SETMAXTIPWIDTH, 0, MulDiv(420, GetDpiForWindow(window_), 96));
        }
        palette_ = ChromePalette(config_, highContrastEnabled());
        updateCaption();
        BOOL animations = TRUE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0);
        animateProgress_ = animations != FALSE;
        dpi_ = GetDpiForWindow(window_);
        graphicsReady_ = graphics_.initialize(window_, config_);
        applyStartupSize(initialLaunch_.windowGrid);
        cancelShutdownDeadline();
        ++windows;
        counted_ = true;
        auto launch = std::move(initialLaunch_);
        const auto* profile = launch.resolvedProfile ? &*launch.resolvedProfile : findLaunchProfile(config_, launch.profile);
        auto directory = launch.inheritedDirectory ? std::move(*launch.inheritedDirectory)
                                                   : StartingDirectory(std::move(launch.directory));
        newTab(std::move(directory), launch.shell, profile, std::move(launch.executable));
        SetTimer(window_, StartupTimer, 32, nullptr);
        return 0;
    }
    case WM_NCCALCSIZE: {
        if (IsZoomed(window_)) return 0;
        RECT& client = wparam ? reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam)->rgrc[0]
                              : *reinterpret_cast<RECT*>(lparam);
        InflateRect(&client, -1, -1);
        return 0;
    }
    case WM_NCPAINT:
        paintWindowFrame(window_, palette_);
        return 0;
    case WM_NCACTIVATE:
        return DefWindowProcW(window_, message, wparam, -1);
    case WM_NCHITTEST: {
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(window_, &point);
        if (const auto hit = frameHitTest(window_, point); hit != HTCLIENT) return hit;
        if (int caption = chrome_.captionAt(point); caption >= 0) return CaptionHit[caption];
        if (point.y >= header()) return HTCLIENT;
        if (chrome_.containsTabControl(point)) return HTCLIENT;
        return HTCAPTION;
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
        if (tabTip_) SendMessageW(tabTip_, TTM_SETMAXTIPWIDTH, 0, scale(420));
        if (searchBar_.input()) searchBar_.setFont(scale(13));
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
            cancelFrameWake(window_);
            scheduleFrameDeadline({});
            scheduler_.reset();
            for (auto& tab : workspace_.tabs()) visitLeaves(*tab.root, [](Pane& pane) { pane.terminal->setVisible(false); });
        } else {
            layout();
            redraw(sizingWindow_ ? Refresh::ChangedPanes : Refresh::All);
        }
        return 0;
    case WM_DISPLAYCHANGE:
        updateRefreshRate(true);
        redraw(Refresh::Visual);
        break;
    case WM_MOVE:
        updateRefreshRate(false);
        queueAccessibility();
        break;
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
        if (!destroyed_ && !IsIconic(window_)) {
            // A full repaint already covers pending output. Re-enable notifications
            // before capturing so writes racing the snapshot get their own frame.
            if (scheduler_.pending() && scheduler_.typingIdle(FrameScheduler::nowMs())) finishOutputFrame();
            flushDividerDrag();
            paint(dc);
        }
        return 0;
    }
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
            for (const auto& notice : notices) showDesktopNotification(window_, notice);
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
                    if (SetTimer(window_, FrameTimer, 10, nullptr)) {
                        if (scheduler_.arm(now, FrameScheduler::Clock::now(), activated_,
                                           updated->bulkOutput(), graphics_.software()))
                            scheduleFrameWake(window_, std::min<FrameScheduler::Clock::duration>(
                                FrameScheduler::QuietTime, scheduler_.interval() * 3 / 4));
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
            scheduleFrameWake(window_, target - now);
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
                if (auto result = terminal()->advanceSearch()) showSearchResult(std::move(result));
            }
            else resetSearch();
        } else if (wparam == FileTimer) {
            advanceFileTasks();
        } else if (wparam == ReapTimer) {
            reapSessions();
        }
        return 0;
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
    case WM_THEMECHANGED: {
        if (popup_ && popup_->window) popup_->close(false);
        palette_ = ChromePalette(config_, highContrastEnabled());
        updateCaption();
        BOOL animations = TRUE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0);
        animateProgress_ = animations != FALSE;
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
        if (!destroyed_ && popup_) popup_->close(false);
        closeWindowSessions();
        return 0;
    case WM_DESTROY:
        cancelFrameWake(window_);
        cancelAnimationWake(window_);
        clearDesktopNotification(window_);
        if (destroyed_) --closingWindows;
        if (counted_ && --windows == 0) {
            cancelShutdownDeadline();
            PostQuitMessage(0);
        } else if (counted_) {
            armShutdownDeadline();
        }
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
    if (reinterpret_cast<WNDPROC>(GetClassLongPtrW(window, GCLP_WNDPROC)) != procedure) return TRUE;
    auto* state = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!state) return TRUE;
    if (state->scheduler_.fallback() && state->scheduler_.fallback() <= GetTickCount64()) {
        state->scheduler_.setFallback(0);
        SendMessageW(window, WM_TIMER, FrameDeadlineTimer, 0);
    }
    if (state->clipboardTimerFallback()) SendMessageW(window, WM_TIMER, ClipboardTimer, 0);
    state = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!state) return TRUE;
    if (state->reapFallback_ || (state->destroyed_ && !state->reaper_.pending().empty()))
        SendMessageW(window, WM_TIMER, ReapTimer, 0);
    state = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (state && (state->reapFallback_ || state->scheduler_.fallback() || state->clipboardTimerFallback()))
        *reinterpret_cast<bool*>(fallback) = true;
    return TRUE;
}

BOOL CALLBACK Window::reportShutdownTimeouts(HWND window, LPARAM timedOut) {
    if (reinterpret_cast<WNDPROC>(GetClassLongPtrW(window, GCLP_WNDPROC)) != procedure) return TRUE;
    const auto* state = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!state || !state->destroyed_) return TRUE;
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

void Window::maintainWindows() {
    const auto thread = GetCurrentThreadId();
    timerFallback = false;
    EnumThreadWindows(thread, maintainTimers, reinterpret_cast<LPARAM>(&timerFallback));
    if (shutdownDeadline && !shutdownTimer() && closingWindows == windows && GetTickCount64() >= shutdownDeadline) {
        bool timedOut = false;
        EnumThreadWindows(thread, reportShutdownTimeouts, reinterpret_cast<LPARAM>(&timedOut));
        if (timedOut) TerminateProcess(GetCurrentProcess(), ERROR_TIMEOUT);
    }
}

BOOL CALLBACK Window::dispatchPendingSessionUpdates(HWND window, LPARAM) {
    if (reinterpret_cast<WNDPROC>(GetClassLongPtrW(window, GCLP_WNDPROC)) != procedure) return TRUE;
    auto* state = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!state || state->destroyed_) return TRUE;
    // Clipboard and download prompts can run a nested message loop. Save IDs before dispatch.
    std::array<UINT_PTR, SessionLimit> pending{};
    size_t count = 0;
    for (const auto& tab : state->workspace_.tabs()) {
        visitLeaves(*tab.root, [&](const Pane& pane) {
            if (pane.terminal->needsUpdateDispatch()) pending[count++] = pane.terminal->id();
        });
    }
    for (size_t index = 0; index < count && ownsWindow(window, state); ++index)
        SendMessageW(window, SessionUpdate, pending[index], 0);
    return TRUE;
}

void Window::dispatchPendingSessionUpdates() {
    EnumThreadWindows(GetCurrentThreadId(), dispatchPendingSessionUpdates, 0);
}

HWND createWindow(LaunchOptions options, Config config, bool rememberSize) {
    if (!Terminal::hasCapacity()) { MessageBeep(MB_ICONWARNING); return nullptr; }
    auto state = std::make_unique<Window>(std::move(options), std::move(config), rememberSize);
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
    const auto title = configWarning.empty() ? L"Still Terminal" : L"Still Terminal — configuration needs attention";
    return CreateWindowExW(WS_EX_APPWINDOW, ClassName, title, style,
                           x, y, width, height, nullptr, nullptr, instance, &state);
}

void openWindow(LaunchOptions options, Config config) {
    if (const HWND window = createWindow(std::move(options), std::move(config), true)) {
        ShowWindow(window, SW_SHOWNORMAL);
        UpdateWindow(window);
    }
}

#ifdef STILL_WINDOW_TESTS
#include "window_scenarios.inl"
#endif

Window::Window(LaunchOptions options, Config config, bool rememberSize) :
    config_(std::move(config)), bindings_(readBindings(config_.shortcuts)), points_(config_.points),
    rememberSize_(rememberSize && !options.windowGrid) {
    initialLaunch_ = std::move(options);
}

Window::~Window() = default;

bool registerWindowClass(HINSTANCE module) {
    instance = module;
    auto icon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_STILL));
    WNDCLASSEXW window{};
    window.cbSize = sizeof(window);
    window.style = CS_DBLCLKS;
    window.lpfnWndProc = Window::procedure;
    window.hInstance = instance;
    window.hIcon = window.hIconSm = icon;
    window.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window.lpszClassName = ClassName;
    return RegisterClassExW(&window) != 0;
}

int runWindowApplication(LaunchOptions options, Config config, const std::wstring& configError) {
    if (!configError.empty()) {
        Window::showConfigStatus(configError);
        refreshSettings(configError + L" Still started with default settings.");
    }
    startConfigMonitor(config);
    const bool automaticUpdateChecks = config.automaticUpdateChecks;
    const auto updateChannel = config.updateChannel;
    openWindow(std::move(options), std::move(config));
    if (!windows) {
        stopConfigMonitor();
        return 1;
    }
    startUpdateChecks(automaticUpdateChecks, updateChannel);
    const auto sessionUpdates = Terminal::updateFallbackEvent();
    frameWake.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                           TIMER_MODIFY_STATE | SYNCHRONIZE));
    animationWake.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                               TIMER_MODIFY_STATE | SYNCHRONIZE));
    HANDLE events[3]{};
    DWORD handles = 0;
    if (sessionUpdates) events[handles++] = sessionUpdates;
    if (frameWake) events[handles++] = frameWake.get();
    if (animationWake) events[handles++] = animationWake.get();
    constexpr unsigned messagesBetweenEventChecks = 32;
    MSG message{};
    int exitCode = 0;
    unsigned dispatched = 0;
    ULONGLONG nextMaintenance = 0;
    const auto maintenanceNeeded = [&] { return timerFallback || closingWindows || !sessionUpdates; };
    for (;;) {
        if (maintenanceNeeded()) {
            const auto now = GetTickCount64();
            if (now >= nextMaintenance) {
                nextMaintenance = now + 100;
                if (!sessionUpdates) Window::dispatchPendingSessionUpdates();
                Window::maintainWindows();
            }
        }
        // Check the event periodically even if the message queue stays busy.
        const bool checkEvent = dispatched == messagesBetweenEventChecks;
        if (checkEvent || !PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            dispatched = 0;
            DWORD timeout = checkEvent ? 0 : INFINITE;
            if (!checkEvent && maintenanceNeeded()) {
                const auto now = GetTickCount64();
                timeout = nextMaintenance > now ? static_cast<DWORD>(nextMaintenance - now) : 0;
            }
            const auto result = MsgWaitForMultipleObjectsEx(handles, events,
                                                           timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (result == WAIT_FAILED) {
                diagnose(DiagnosticOperation::WindowMessage, DiagnosticDomain::Win32, GetLastError());
                exitCode = 1;
                break;
            }
            if (sessionUpdates && result == WAIT_OBJECT_0) Window::dispatchPendingSessionUpdates();
            else if (result < WAIT_OBJECT_0 + handles) {
                if (events[result - WAIT_OBJECT_0] == animationWake.get()) dispatchAnimationWake();
                else dispatchFrameWake();
            }
            continue;
        }
        ++dispatched;
        if (message.message == WM_QUIT) {
            exitCode = static_cast<int>(message.wParam);
            break;
        }
        if (translateSettings(message)) continue;
        auto root = GetAncestor(message.hwnd, GA_ROOT);
        auto* state = root && reinterpret_cast<WNDPROC>(GetClassLongPtrW(root, GCLP_WNDPROC)) == Window::procedure
            ? reinterpret_cast<Window*>(GetWindowLongPtrW(root, GWLP_USERDATA)) : nullptr;
        if (state && state->pretranslate(message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    stopUpdateChecks();
    stopConfigMonitor();
    return exitCode;
}
}
