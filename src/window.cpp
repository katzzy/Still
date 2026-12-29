#include "window.h"
#include "kitty_image.h"
#include "diagnostics.h"
#include "win32_resource.h"
#include "resource.h"
#include "updates.h"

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
    static void delayShutdown(Terminal& terminal, DWORD delay) { terminal.shutdownDelay_ = delay; }
    static void failNextTerminalFinalNotification() { Terminal::failNextTerminalFinalNotification_ = true; }
    static bool outputNotificationDeferred(const Terminal& terminal) { return terminal.outputNotificationDeferred_; }
    static void setOutputTime(Terminal& terminal, std::chrono::steady_clock::time_point time) {
        terminal.lastOutputTime_ = time;
    }
    static bool resizeGrid(Terminal& terminal, uint16_t columns, uint16_t rows, uint32_t width, uint32_t height) {
        return terminal.resizeGrid({columns, rows, width, height});
    }
    static auto requestedSize(Terminal& terminal) {
        std::lock_guard lock(terminal.terminalMutex_);
        return terminal.desiredSize_;
    }
};
#endif

namespace still {
constexpr wchar_t ClassName[] = L"StillTerminal.Window";
constexpr UINT ShellChosen = WM_APP + 10;
constexpr UINT TerminalMenuChosen = WM_APP + 11;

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
    ViewImage,
};
constexpr WPARAM AddGitBash = static_cast<WPARAM>(-1);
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
static constexpr auto OutputQuietTime = std::chrono::milliseconds(2);
static constexpr ULONGLONG TypingIdleMs = 250;

static void scheduleFrameWake(HWND window, std::chrono::steady_clock::duration delay = OutputQuietTime) {
    if (!frameWake) return;
    using TimerTicks = std::chrono::duration<LONGLONG, std::ratio<1, 10000000>>;
    LARGE_INTEGER due{};
    due.QuadPart = -std::chrono::ceil<TimerTicks>(delay).count();
    if (SetWaitableTimer(frameWake.get(), &due, 0, nullptr, nullptr, FALSE)) frameOwner = window;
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
    };

    PopupMenu(UINT dpi, const Config& config, UINT commandMessage, LPARAM commandContext = 0) : dpi(dpi),
        commandMessage(commandMessage), commandContext(commandContext), palette(config, highContrastEnabled()),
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

    void append(std::wstring label, WPARAM command, bool isDefault = false, bool enabled = true) {
        if (isDefault) defaultIndex = static_cast<int>(items.size());
        items.push_back({std::move(label), command, enabled});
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
        if (draw.itemID == dividerIndex) {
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
        row.left += scale(14);
        row.right -= scale(10);
        SelectObject(dc, regular);
        SetTextColor(dc, item.enabled ? (selected ? highlightedText : text) : disabledText);
        SetBkMode(dc, TRANSPARENT);
        DrawTextW(dc, item.label.c_str(), static_cast<int>(item.label.size()), &row,
                  DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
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
    size_t dividerIndex = SIZE_MAX;
    std::vector<Item> items;
};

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
                                        static_cast<int>(items.size()));
    const bool scroll = visible < static_cast<int>(items.size());
    const int height = visible * row + 2 * inset;
    const int widthPx = std::min<int>(width(parent) + (scroll ? GetSystemMetricsForDpi(SM_CXVSCROLL, dpi) : 0),
                                      work.right - work.left);
    anchor.x = std::clamp<LONG>(anchor.x, work.left, work.right - widthPx);
    if (anchor.y + height > work.bottom) anchor.y -= height + aboveGap;
    anchor.y = std::clamp<LONG>(anchor.y, work.top, std::max(work.top, work.bottom - height));
    owner = parent;
    window = CreateWindowExW(WS_EX_TOOLWINDOW, name, title, WS_POPUP | WS_CLIPCHILDREN,
                             anchor.x, anchor.y, widthPx, height, parent, nullptr, instance, this);
    if (!window) return false;
    const DWORD style = WS_CHILD | WS_VISIBLE | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT |
                        (scroll ? WS_VSCROLL : 0);
    list = CreateWindowExW(0, L"LISTBOX", title, style, inset, inset, widthPx - 2 * inset,
                           height - 2 * inset, window, nullptr, instance, nullptr);
    if (!list || !SetWindowSubclass(list, listProcedure, 1, reinterpret_cast<DWORD_PTR>(this))) {
        DestroyWindow(window);
        return false;
    }
    if (scroll) styleChromeScroll(list, palette);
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
    if (message == WM_NCDESTROY) RemoveWindowSubclass(list, listProcedure, id);
    if (message == WM_KEYDOWN && wparam == VK_ESCAPE) {
        popup.close(true);
        return 0;
    }
    if (message == WM_KEYDOWN && (wparam == VK_UP || wparam == VK_DOWN || wparam == VK_HOME || wparam == VK_END)) {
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
    if (selected == LB_ERR) selected = std::max(0, popup.defaultIndex);
    if (static_cast<size_t>(selected) >= popup.items.size() || !popup.items[selected].enabled) return 0;
    const auto owner = popup.owner;
    const auto commandMessage = popup.commandMessage;
    const auto commandContext = popup.commandContext;
    const auto command = popup.items[selected].command;
    popup.close(true);
    PostMessageW(owner, commandMessage, command, commandContext);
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
HRESULT stageTerminalDownload(const std::wstring& target, std::span<const uint8_t> bytes,
                              std::unique_ptr<StagedFile>& staged) {
    const auto separator = target.find_last_of(L"\\/");
    if (separator == target.npos) return E_INVALIDARG;
    GUID id{};
    if (const auto result = CoCreateGuid(&id); FAILED(result)) return result;
    wchar_t suffix[40]{};
    if (!StringFromGUID2(id, suffix, std::size(suffix))) return E_UNEXPECTED;
    const auto path = target.substr(0, separator + 1) + L".still-download-" + suffix + L".tmp";
    staged = std::make_unique<StagedFile>(path);
    return staged->write(std::as_bytes(bytes));
}

HRESULT moveTerminalDownload(StagedFile& staged, const std::wstring& target, DWORD flags = 0) {
    if (!MoveFileExW(staged.path().c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH | flags))
        return HRESULT_FROM_WIN32(GetLastError());
    staged.committed();
    return S_OK;
}

bool downloadTargetExists(HRESULT result) {
    return result == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS) || result == HRESULT_FROM_WIN32(ERROR_FILE_EXISTS);
}

HRESULT commitTerminalDownload(const std::wstring& target, std::span<const uint8_t> bytes,
                               const std::function<bool()>& confirmOverwrite) {
    std::unique_ptr<StagedFile> staged;
    if (const auto result = stageTerminalDownload(target, bytes, staged); FAILED(result)) return result;
    const auto result = moveTerminalDownload(*staged, target);
    if (!downloadTargetExists(result)) return result;
    if (!confirmOverwrite()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
    return moveTerminalDownload(*staged, target, MOVEFILE_REPLACE_EXISTING);
}

template<class Result, class Work>
HRESULT startWindowFileJob(HWND window, UINT_PTR timer, std::future<Result>& result, Work work) {
    if (result.valid()) return HRESULT_FROM_WIN32(ERROR_BUSY);
    try {
        std::packaged_task<Result()> task(std::move(work));
        auto pending = task.get_future();
        // Bound each kind of file operation, including stalled calls on network shares.
        static std::counting_semaphore<2> slots(2);
        if (!slots.try_acquire()) return HRESULT_FROM_WIN32(ERROR_BUSY);
        auto release = [](auto* semaphore) { semaphore->release(); };
        std::unique_ptr<decltype(slots), decltype(release)> slot(&slots, release);
        if (!SetTimer(window, timer, 15, nullptr)) return HRESULT_FROM_WIN32(GetLastError());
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
    return startWindowFileJob(window, timer, result, [path = std::move(path), cancelled = std::move(cancelled)]() -> ViewerImage {
        const auto bytes = readKittyImage(narrow(path), 0, 0, false, *cancelled);
        if (*cancelled) return {};
        auto image = decodeRaster(bytes, 64 * 1024 * 1024);
        if (*cancelled || image.bgra.empty()) return {};
        return std::make_shared<RasterImage>(std::move(image));
    });
}

void saveTerminalDownload(HWND owner, const Terminal::Download& download) {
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
        return commitTerminalDownload(path, download.bytes, [&] {
            const auto message = L"Replace the existing file?\n\n" + path;
            return MessageBoxW(owner, message.c_str(), L"Save terminal download",
                               MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) == IDYES;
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
        auto bytes = terminal()->exportOutput(range, formats[index - 1]);
        if (bytes.empty()) return HRESULT_FROM_WIN32(ERROR_NO_DATA);
        if (formats[index - 1] == GHOSTTY_FORMATTER_FORMAT_HTML)
            bytes = "<!doctype html><meta charset=\"utf-8\"><title>Terminal output</title>" + bytes;
        return commitTerminalDownload(path,
            {reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()}, [&] {
                const auto message = L"Replace the existing file?\n\n" + path;
                return MessageBoxW(window_, message.c_str(), L"Save terminal output",
                                   MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) == IDYES;
            });
    };
    const auto result = save();
    if (FAILED(result) && result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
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
        if (snapshotWrite_.valid()) return HRESULT_FROM_WIN32(ERROR_BUSY);
        return startSnapshotWrite(std::move(path), focus()->terminal);
    };
    const auto result = save();
    if (result == HRESULT_FROM_WIN32(ERROR_BUSY))
        showNotice(window_, L"Still Terminal", L"Another snapshot is still saving. Try again when it finishes.");
    else if (FAILED(result) && result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
        showNotice(window_, L"Still Terminal", L"Could not save the terminal snapshot.");
}

Window::SnapshotWrite Window::writeSnapshotFile(std::wstring path, std::span<const uint8_t> bytes) {
    std::unique_ptr<StagedFile> staged;
    const auto status = stageTerminalDownload(path, bytes, staged);
    if (FAILED(status)) return {status, {}, {}};
    const auto moved = moveTerminalDownload(*staged, path);
    if (downloadTargetExists(moved)) return {moved, std::move(path), std::move(staged)};
    return {moved, {}, {}};
}

HRESULT Window::startSnapshotWrite(std::wstring path, std::shared_ptr<Terminal> session) {
    return startWindowFileJob(window_, SnapshotTimer, snapshotWrite_,
        [path = std::move(path), session = std::move(session)]() mutable -> SnapshotWrite {
            auto snapshot = session->encodeSnapshot();
            session.reset();
            if (!snapshot) return {HRESULT_FROM_WIN32(ERROR_NO_DATA), {}, {}};
            return writeSnapshotFile(std::move(path), snapshot->bytes);
        });
}

HRESULT Window::startSnapshotReplace(std::wstring path, std::unique_ptr<StagedFile> staged) {
    return startWindowFileJob(window_, SnapshotTimer, snapshotWrite_,
        [path = std::move(path), staged = std::move(staged)]() -> SnapshotWrite {
            return {moveTerminalDownload(*staged, path, MOVEFILE_REPLACE_EXISTING), {}, {}};
        });
}

HRESULT Window::finishSnapshotWrite() {
    const auto owner = window_;
    try {
        auto result = snapshotWrite_.get();
        if (!result.staged) return result.status;
        const auto message = L"Replace the existing file?\n\n" + result.target;
        if (MessageBoxW(owner, message.c_str(), L"Save terminal snapshot",
                        MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) != IDYES ||
            !ownsWindow(owner, this) || destroyed_)
            return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        return startSnapshotReplace(std::move(result.target), std::move(result.staged));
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
    return startWindowFileJob(window_, SnapshotTimer, snapshotRead_,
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
        auto file = snapshotRead_.get();
        if (FAILED(file.status)) return file.status;
        // Other tabs or windows may have filled the process session limit during the read.
        if (!Terminal::hasCapacity()) return HRESULT_FROM_WIN32(ERROR_TOO_MANY_SESS);
        auto root = pane(config_.directory, config_.shell);
        auto* leaf = root.get();
        auto& session = *leaf->terminal;
        if (!session.openSnapshot(std::move(file.restore), std::move(file.name)))
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        sessions_.tabs_.reserve(sessions_.tabs_.size() + 1);
        beginSessionSwitch();
        sessions_.tabs_.push_back({std::move(root), leaf, session.id()});
        sessions_.active_ = sessions_.tabs_.size() - 1;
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

void Window::advanceTerminalSnapshots() {
    if (destroyed_) {
        snapshotRead_ = {};
        snapshotWrite_ = {};
        KillTimer(window_, SnapshotTimer);
        return;
    }
    HRESULT opened = S_OK;
    if (snapshotRead_.valid() && snapshotRead_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        opened = finishSnapshotRead();

    std::vector<Terminal*> loading;
    for (auto& tab : sessions_.tabs_)
        visitLeaves(*tab.root, [&](Pane& pane) {
            if (pane.terminal->snapshotLoading()) {
                tab.labelDirty = true;
                loading.push_back(pane.terminal.get());
            }
        });
    const bool changed = !loading.empty();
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
    if (loading.empty() && !snapshotRead_.valid() && !snapshotWrite_.valid()) KillTimer(window_, SnapshotTimer);
    if (completed) layout();
    if (changed) redraw();
    if (FAILED(opened)) {
        const auto* message = opened == E_OUTOFMEMORY
            ? L"Could not open the terminal snapshot. Close other snapshot tabs to free memory, then try again."
            : L"Could not open the terminal snapshot. Check its size and Still version.";
        showNotice(window_, L"Still Terminal", message);
        return;
    }
    if (!destroyed_ && snapshotWrite_.valid() &&
        snapshotWrite_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const auto owner = window_;
        const auto written = finishSnapshotWrite();
        if (FAILED(written) && written != HRESULT_FROM_WIN32(ERROR_CANCELLED) && ownsWindow(owner, this) && !destroyed_)
            showNotice(owner, L"Still Terminal", L"Could not save the terminal snapshot.");
        if (ownsWindow(owner, this) && !snapshotWrite_.valid() && std::exchange(closeAfterSnapshotWrite_, false))
            closeWindowSessions();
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
    popup->append(L"Settings…", ShowSettings);
    if (!configWarning.empty()) popup->append(L"Config.ini needs attention", ShowSettings - 1, false, false);
    if (const auto version = availableUpdate(); !version.empty())
        popup->append(L"Update available · " + std::wstring(version), OpenUpdate);
    if (updateCheckInProgress()) popup->append(L"Checking for updates…", CheckUpdates, false, false);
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
    auto defaultShell = config_.shell;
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
    if (!hasBash) popup.append(L"Add Git Bash…", AddGitBash);
}

void Window::openTerminalMenu(POINT screenPoint) {
    if (destroyed_ || sessions_.tabs_.empty()) return;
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
        pane = paneAt(*sessions_.tabs_[sessions_.active_].root, point);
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
    popup->append(L"Copy This Command's Output", static_cast<WPARAM>(TerminalMenuAction::CopyCommand),
                  false, pane->terminal->trackCommandOutput(cell));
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

void Window::setSearchFont() {
    LOGFONTW description{};
    description.lfHeight = -scale(13);
    description.lfWeight = FW_NORMAL;
    wcscpy_s(description.lfFaceName, L"Segoe UI");
    const auto font = CreateFontIndirectW(&description);
    if (!font) return;
    for (auto child : {searchInput_, searchNext_, searchClose_})
        SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    if (searchFont_) DeleteObject(searchFont_);
    searchFont_ = font;
}

void Window::toggleSearch(bool show) {
    cancelDrag();
    if (show && !searchInput_) {
        searchInput_ = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL,
            0, 0, 0, 0, window_, reinterpret_cast<HMENU>(SearchInput), instance, nullptr);
        searchNext_ = CreateWindowExW(0, L"BUTTON", L"Find", WS_CHILD | BS_OWNERDRAW,
            0, 0, 0, 0, window_, reinterpret_cast<HMENU>(SearchNext), instance, nullptr);
        searchClose_ = CreateWindowExW(0, L"BUTTON", L"Close", WS_CHILD | BS_OWNERDRAW,
            0, 0, 0, 0, window_, reinterpret_cast<HMENU>(SearchClose), instance, nullptr);
        if (!searchInput_ || !searchNext_ || !searchClose_) {
            for (auto* child : {&searchInput_, &searchNext_, &searchClose_})
                if (*child) DestroyWindow(std::exchange(*child, nullptr));
            return;
        }
        setSearchFont();
        styleChromeButton(searchNext_);
        styleChromeButton(searchClose_);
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
        result = L"Press Enter to retry";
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

void Window::updateCaption() {
    const auto color = palette_.window;
    const bool dark = 299 * (color >> 16) + 587 * ((color >> 8) & 255) + 114 * (color & 255) < 128000;
    setDialogCaptionColors(window_, !palette_.highContrast && dark, DWMWA_COLOR_DEFAULT, DWMWA_COLOR_DEFAULT);
}

void Window::openConfig() {
    openSettings(window_, settingsConfig(window_).value_or(config_));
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
    struct Enumeration {
        std::vector<Window*> windows;
        std::exception_ptr failed;
    } enumeration;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND handle, LPARAM context) -> BOOL {
        auto& result = *reinterpret_cast<Enumeration*>(context);
        try {
            if (reinterpret_cast<WNDPROC>(GetClassLongPtrW(handle, GCLP_WNDPROC)) == procedure)
                if (auto* window = reinterpret_cast<Window*>(GetWindowLongPtrW(handle, GWLP_USERDATA));
                    window && !window->destroyed_) result.windows.push_back(window);
            return TRUE;
        } catch (...) {
            result.failed = std::current_exception();
            return FALSE;
        }
    }, reinterpret_cast<LPARAM>(&enumeration));
    if (enumeration.failed) std::rethrow_exception(enumeration.failed);
    auto nextActive = active ? std::optional(config) : std::nullopt;
    std::vector<Update> updates;
    updates.reserve(enumeration.windows.size());
    const auto bindings = parsedBindings ? std::vector<ShortcutBinding>{} : readBindings(config.shortcuts);
    const auto& candidateBindings = parsedBindings ? *parsedBindings : bindings;
    for (auto* window : enumeration.windows) {
        const auto& previous = window->config_;
        const auto points = std::clamp(config.points + window->zoomOffset_,
                                       static_cast<float>(MinFontPoints), static_cast<float>(MaxFontPoints));
        std::unique_ptr<Graphics> font;
        const bool fontChanged = config.font != previous.font;
        if (fontChanged || config.fontLigatures != previous.fontLigatures || points != window->points_) {
            font = std::make_unique<Graphics>();
            auto fontConfig = config;
            fontConfig.points = points;
            if (!font->prepareFont(fontConfig, GetDpiForWindow(window->window_), !fontChanged)) return false;
        }
        if (validateOnly) continue;
        Update update{window, config, candidateBindings, std::move(font), points,
                      static_cast<const ThemeColors&>(previous) != static_cast<const ThemeColors&>(config),
                      previous.padding != config.padding,
                      previous.shortcutStyle != config.shortcutStyle || previous.shortcuts != config.shortcuts,
                      window->window_};
        update.layoutChanged |= static_cast<bool>(update.font);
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
        for (const auto& tab : window.sessions_.tabs_)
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
            if (update.colorsChanged && window.searchInput_) InvalidateRect(window.searchInput_, nullptr, TRUE);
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

void Window::finishOutputFrame() {
    if (benchmarkStagesEnabled()) benchmarkEvent(L"workload-timer-fired");
    KillTimer(window_, FrameTimer);
    cancelFrameWake(window_);
    framePending_ = false;
    if (!sessions_.tabs_.empty()) {
        visitLeaves(*sessions_.tabs_[sessions_.active_].root, [](Pane& pane) {
            pane.terminal->deferOutputNotification(false);
        });
    }
}

LRESULT Window::handle(UINT message, WPARAM wparam, LPARAM lparam) {
    if (taskbarButtonCreated_ && message == taskbarButtonCreated_) {
        if (destroyed_) return 0;
        taskbar_.Reset();
        taskbarProgress_.reset();
        if (SUCCEEDED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(taskbar_.GetAddressOf()))) && SUCCEEDED(taskbar_->HrInit())) {
            updateTaskbarProgress();
        } else {
            taskbar_.Reset();
        }
        return 0;
    }
    if (const auto input = inputMessage(message, wparam, lparam)) return *input;
    switch (message) {
    case ShellChosen: {
        if (destroyed_ || closeReviewActive_ || lparam != configGeneration) return 0;
        if (wparam == ShowSettings) openConfig();
        else if (wparam == CheckUpdates && !updateCheckInProgress()) checkForUpdates(window_);
        else if (wparam == OpenUpdate) openUpdateRelease(window_);
        else if (wparam == ShowAbout) showNotice(window_, L"About Still Terminal", L"Version " STILL_VERSION);
        else if (wparam == AddGitBash) {
            if (locateBash()) newTab({}, Shell::Bash);
        } else if (wparam == LaunchCodex || wparam == LaunchClaude) {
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
    case TerminalMenuChosen:
        if (destroyed_ || !terminal() || terminal()->id() != static_cast<UINT_PTR>(lparam)) return 0;
        switch (static_cast<TerminalMenuAction>(wparam)) {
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
        if (destroyed_ || sessions_.tabs_.empty()) return 0;
        if (message == AccessibilityInvoke && wparam == AccessibleItem::Tab) {
            for (size_t index = 0; index < sessions_.tabs_.size(); ++index)
                if (sessions_.tabs_[index].id == static_cast<UINT_PTR>(lparam)) { selectTab(index); break; }
        } else {
            Pane* selected = nullptr;
            visitLeaves(*sessions_.tabs_[sessions_.active_].root, [&](Pane& pane) {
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
        taskbarButtonCreated_ = RegisterWindowMessageW(L"TaskbarButtonCreated");
        palette_ = ChromePalette(config_, highContrastEnabled());
        updateCaption();
        BOOL animations = TRUE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0);
        animateProgress_ = animations != FALSE;
        dpi_ = GetDpiForWindow(window_);
        graphicsReady_ = graphics_.initialize(window_, config_);
        applyStartupSize(sessions_.initialLaunch_.windowGrid);
        cancelShutdownDeadline();
        ++windows;
        counted_ = true;
        auto launch = std::move(sessions_.initialLaunch_);
        const auto* profile = launch.resolvedProfile ? &*launch.resolvedProfile : findLaunchProfile(config_, launch.profile);
        newTab(std::move(launch.directory), launch.shell, profile,
               std::move(launch.executable));
        SetTimer(window_, StartupTimer, 32, nullptr);
        return 0;
    }
    case WM_NCCALCSIZE: {
        if (IsZoomed(window_)) return 0;
        RECT& client = wparam ? reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam)->rgrc[0]
                              : *reinterpret_cast<RECT*>(lparam);
        const LONG top = client.top;
        DefWindowProcW(window_, message, wparam, lparam);
        client.top = top;
        return 0;
    }
    case WM_NCHITTEST: {
        const bool maximized = IsZoomed(window_);
        if (!maximized) {
            auto native = DefWindowProcW(window_, message, wparam, lparam);
            if (native >= HTLEFT && native <= HTBOTTOMRIGHT) return native;
        }
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(window_, &point);
        if (!maximized && point.y < scale(4)) return HTTOP;
        if (int caption = chrome_.captionAt(point); caption >= 0) return CaptionHit[caption];
        if (point.y >= header()) return HTCLIENT;
        if (chrome_.containsTabControl(point)) return HTCLIENT;
        return HTCAPTION;
    }
    case WM_NCMOUSEMOVE: {
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(window_, &point);
        int caption = chrome_.captionAt(point);
        if (caption != input_.captionHot_) { input_.captionHot_ = caption; redraw(Refresh::Visual); }
        if (caption >= 0) {
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE | TME_NONCLIENT, window_, 0};
            TrackMouseEvent(&tracking);
        }
        break;
    }
    case WM_NCMOUSELEAVE:
        if (std::exchange(input_.captionHot_, -1) >= 0) redraw(Refresh::Visual);
        break;
    case WM_NCLBUTTONDBLCLK:
        if (wparam == HTCAPTION) {
            ShowWindow(window_, IsZoomed(window_) ? SW_RESTORE : SW_MAXIMIZE);
            return 0;
        }
        break;
    case WM_NCLBUTTONDOWN:
        for (int i = 0; i < 3; ++i) if (wparam == static_cast<WPARAM>(CaptionHit[i])) {
            input_.captionPressed_ = input_.captionHot_ = i;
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
        dpi_ = HIWORD(wparam);
        if (searchInput_) setSearchFont();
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
            if (input_.scrollbarPane_) cancelDrag();
            layout();
            queueAccessibility();
            KillTimer(window_, FrameTimer);
            cancelFrameWake(window_);
            framePending_ = false;
            lastOutputUpdate_ = 0;
            for (auto& tab : sessions_.tabs_) visitLeaves(*tab.root, [](Pane& pane) { pane.terminal->setVisible(false); });
        } else {
            layout();
            redraw(sizingWindow_ ? Refresh::ChangedPanes : Refresh::All);
        }
        return 0;
    case WM_MOVE: queueAccessibility(); break;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT paintInfo{};
        auto dc = BeginPaint(window_, &paintInfo);
        struct PaintScope {
            HWND window;
            PAINTSTRUCT& info;
            ~PaintScope() { EndPaint(window, &info); }
        } scope{window_, paintInfo};
        if (!IsIconic(window_)) {
            // A full repaint already covers pending output. Re-enable notifications
            // before capturing so writes racing the snapshot get their own frame.
            if (framePending_ && GetTickCount64() - lastInteractiveFrame_ >= TypingIdleMs) finishOutputFrame();
            flushDividerDrag();
            paint(dc);
        }
        return 0;
    }
    case SessionUpdate: {
        for (size_t i = 0; i < sessions_.tabs_.size(); ++i) {
            auto* source = findSessionPane(*sessions_.tabs_[i].root, wparam);
            if (!source) continue;
            auto* updated = source->terminal.get();
            const bool foreground = terminal() == updated && GetForegroundWindow() == window_;
            updated->acknowledge();
            source->needsSnapshot = true;
            const bool interactiveOutput = updated->takeInteractiveOutput();
            auto notices = updated->takeDesktopNotifications();
            const bool bell = updated->takeBell();
            if (!foreground && (bell || !notices.empty()) && !source->notificationPending) {
                source->notificationPending = true;
                headerDirty_ = true;
                redraw(Refresh::ChangedPanes);
            }
            for (const auto& notice : notices) showDesktopNotification(window_, notice);
            updateTabProgress(i);
            const bool statusChanged = updated->takeProgramStatusChange();
            const bool titleChanged = updated->takeTitleChange();
            if (statusChanged || titleChanged || updated->finished()) {
                sessions_.tabs_[i].labelDirty = true;
                headerDirty_ = true;
                RECT client{};
                if (sessions_.tabs_.size() == 1 && !IsIconic(window_) &&
                    GetClientRect(window_, &client) && !IsRectEmpty(&client)) {
                    layoutChrome(client.right);
                    client.bottom = header();
                    InvalidateRect(window_, &client, FALSE);
                } else if (i < chrome_.tabs.size()) {
                    InvalidateRect(window_, &chrome_.tabs[i].hit, FALSE);
                }
                queueAccessibility();
            }
            if (const auto request = updated->takeWindowResizeRequest(); request && foreground && GetFocus() == window_)
                applyTerminalResize(*request);
            if (i == sessions_.active_ && !IsIconic(window_)) {
                constexpr ULONGLONG outputIdleMs = 32;
                constexpr ULONGLONG burstIdleMs = 100;
                constexpr ULONGLONG interactiveFrameIntervalMs = 32;
                const auto now = GetTickCount64();
                const auto outputGap = now - lastOutputUpdate_;
                // Keep coalescing across the short pauses between groups of output in a burst.
                if (!lastOutputUpdate_ || outputGap >= burstIdleMs) coalesceOutput_ = false;
                else if (outputGap < outputIdleMs) coalesceOutput_ = true;
                lastOutputUpdate_ = now;
                if (interactiveOutput && coalesceOutput_ && foreground && GetFocus() == window_ &&
                    now - lastInteractiveFrame_ >= interactiveFrameIntervalMs) {
                    lastInteractiveFrame_ = now;
                    // The first batch may be unrelated output. Keep any pending
                    // frame so the actual echo still has its original deadline.
                    redraw(Refresh::ChangedPanes);
                } else if (!framePending_) {
                    if (!coalesceOutput_) {
                        redraw(Refresh::ChangedPanes);
                    } else if (SetTimer(window_, FrameTimer, 10, nullptr)) {
                        framePending_ = true;
                        // Keep small WARP updates batched to avoid saturating the CPU.
                        // A busy pane cannot extend this deadline or the fallback timer.
                        const bool bulk = updated->bulkOutput();
                        if (activated_ && now - lastInteractiveFrame_ >= TypingIdleMs && (bulk || !graphics_.software())) {
                            const auto budget = bulk ? 16 : 7;
                            frameWakeLimit_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(budget);
                            scheduleFrameWake(window_);
                        }
                        if (updated->benchmarkStress() && benchmarkStagesEnabled()) benchmarkEvent(L"workload-timer-armed");
                    } else {
                        redraw(Refresh::ChangedPanes);
                    }
                }
                // A pending frame already covers more output from this pane.
                if (framePending_) updated->deferOutputNotification(true);
            }
            const auto owner = window_;
            handleClipboardRequests(*updated, foreground);
            if (ownsWindow(owner, this) && GetForegroundWindow() == owner) {
                if (auto* current = terminal(); current && current->id() == wparam)
                    if (auto download = current->takeDownload()) saveTerminalDownload(owner, *download);
            }
            break;
        }
        return 0;
    }
    case FrameProbe: {
        if (!framePending_) return 0;
        std::chrono::steady_clock::time_point last{};
        if (!sessions_.tabs_.empty()) {
            visitLeaves(*sessions_.tabs_[sessions_.active_].root, [&](Pane& pane) {
                last = std::max(last, pane.terminal->lastOutputTime());
            });
        }
        const auto now = std::chrono::steady_clock::now();
        const auto target = std::min(last + OutputQuietTime, frameWakeLimit_);
        if (now < target) {
            scheduleFrameWake(window_, target - now);
            return 0;
        }
        finishOutputFrame();
        redraw(Refresh::ChangedPanes);
        return 0;
    }
    case WM_TIMER:
        if (wparam == DesktopNotificationTimer) {
            clearDesktopNotification(window_);
        } else if (wparam == ScrollPageTimer) {
            repeatScrollbarPage();
        } else if (wparam == AccessibilityTimer) {
            updateAccessibility();
        } else if (wparam == ClipboardTimer) {
            completePaste();
        } else if (wparam == FrameDeadlineTimer) {
            KillTimer(window_, wparam);
            if (!IsIconic(window_)) redraw(Refresh::ChangedPanes);
        } else if (wparam == FrameTimer) {
            if (!framePending_) return 0;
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
        } else if (wparam == SnapshotTimer) {
            advanceTerminalSnapshots();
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
        if (searchInput_) RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
        break;
    }
    case WM_CTLCOLOREDIT:
        if (searchInput_ && reinterpret_cast<HWND>(lparam) == searchInput_) {
            const auto dc = reinterpret_cast<HDC>(wparam);
            const auto& palette = palette_;
            SetTextColor(dc, winColor(palette.ink));
            const auto background = winColor(palette.field);
            SetBkColor(dc, background);
            SetDCBrushColor(dc, background);
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
        break;
    case WM_DRAWITEM: {
        const auto& button = *reinterpret_cast<const DRAWITEMSTRUCT*>(lparam);
        if (button.hwndItem != searchNext_ && button.hwndItem != searchClose_) break;
        drawDialogButton(button, palette_, button.hwndItem == searchNext_);
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(wparam) == SearchInput) {
            if (HIWORD(wparam) == EN_CHANGE) resetSearch();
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
    if (state->frameFallbackAt_ && state->frameFallbackAt_ <= GetTickCount64()) {
        state->frameFallbackAt_ = 0;
        SendMessageW(window, WM_TIMER, FrameDeadlineTimer, 0);
    }
    if (state->clipboardTimerFallback()) SendMessageW(window, WM_TIMER, ClipboardTimer, 0);
    state = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!state) return TRUE;
    if (state->sessions_.reapFallback_ || (state->destroyed_ && !state->sessions_.retired_.empty()))
        SendMessageW(window, WM_TIMER, ReapTimer, 0);
    state = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (state && (state->sessions_.reapFallback_ || state->frameFallbackAt_ || state->clipboardTimerFallback()))
        *reinterpret_cast<bool*>(fallback) = true;
    return TRUE;
}

BOOL CALLBACK Window::reportShutdownTimeouts(HWND window, LPARAM timedOut) {
    if (reinterpret_cast<WNDPROC>(GetClassLongPtrW(window, GCLP_WNDPROC)) != procedure) return TRUE;
    const auto* state = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!state || !state->destroyed_) return TRUE;
    for (const auto& session : state->sessions_.retired_) {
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
    for (const auto& tab : state->sessions_.tabs_) {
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
    sessions_.initialLaunch_ = std::move(options);
    sessions_.tabs_.reserve(SessionLimit);
    sessions_.retired_.reserve(SessionLimit);
}

Window::~Window() {
    if (searchFont_) DeleteObject(searchFont_);
}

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
    HANDLE events[2]{};
    DWORD handles = 0;
    if (sessionUpdates) events[handles++] = sessionUpdates;
    if (frameWake) events[handles++] = frameWake.get();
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
            else if (result < WAIT_OBJECT_0 + handles) dispatchFrameWake();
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
