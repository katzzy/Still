#pragma once

#include "clipboard.h"

#include "graphics.h"
#include "accessibility.h"
#include "window_layout.h"
#include "win32_resource.h"

#include <bitset>
#include <chrono>
#include <future>
#include <memory>
#include <shobjidl.h>
#include <wrl/client.h>

namespace still {
inline constexpr UINT_PTR FrameTimer = 1, BlinkTimer = 2, ReapTimer = 3, StartupTimer = 4;
inline constexpr UINT_PTR SearchTimer = 5, TextBlinkTimer = 6, FrameDeadlineTimer = 7;
inline constexpr UINT_PTR ClipboardTimer = 8, AccessibilityTimer = 9;
inline constexpr UINT_PTR ScrollPageTimer = 10;
inline constexpr UINT_PTR SnapshotTimer = 11;
inline constexpr UINT_PTR DesktopNotificationTimer = 12;
inline constexpr INT_PTR SearchInput = 101, SearchNext = 102, SearchClose = 103;
extern HINSTANCE instance;
extern int windows, closingWindows;
extern bool timerFallback;
void armShutdownDeadline();

struct Pane {
    std::shared_ptr<Terminal> terminal;
    std::unique_ptr<Pane> first, second;
    RECT area{}, divider{};
    bool stacked = false;
    double ratio = 0.5;
    bool notificationPending = false;
};

struct Tab {
    std::unique_ptr<Pane> root;
    Pane* focus = nullptr;
    UINT_PTR id = 0;
    TerminalProgress progress;
    mutable std::wstring label;
};

struct ScrollbarLayout {
    RECT track{}, thumb{};
};

inline Pane* findSessionPane(Pane& pane, UINT_PTR id) {
    if (pane.terminal) return pane.terminal->id() == id ? &pane : nullptr;
    if (auto* first = findSessionPane(*pane.first, id)) return first;
    return findSessionPane(*pane.second, id);
}

inline Terminal* findSession(Pane& pane, UINT_PTR id) {
    const auto* found = findSessionPane(pane, id);
    return found ? found->terminal.get() : nullptr;
}

inline bool hasPendingNotification(const Pane& pane) {
    if (pane.terminal) return pane.notificationPending;
    return hasPendingNotification(*pane.first) || hasPendingNotification(*pane.second);
}

template <typename Visit>
void visitLeaves(Pane& pane, const Visit& visit) {
    if (pane.terminal) visit(pane);
    else {
        visitLeaves(*pane.first, visit);
        visitLeaves(*pane.second, visit);
    }
}

struct WindowSessions {
    LaunchOptions initialLaunch_;
    std::vector<Tab> tabs_;
    std::vector<std::shared_ptr<Terminal>> retired_;
    size_t active_ = 0;
    bool reapFallback_ = false, shutdownWarning_ = false;

    Pane* focus() { return tabs_.empty() ? nullptr : tabs_[active_].focus; }
};

struct WindowInputState {
    size_t tabDrag_ = SIZE_MAX;
    POINT dragStart_{}, hover_{-1, -1};
    Pane* dividerDrag_ = nullptr;
    Pane* scrollbarPane_ = nullptr;
    double scrollbarGrab_ = 0;
    int scrollbarPage_ = 0;
    Pane* pointerPane_ = nullptr;
    std::wstring pressedLink_;
    std::shared_ptr<const RasterImage> pressedImage_;
    GhosttyMouseButton pointerButton_ = GHOSTTY_MOUSE_BUTTON_UNKNOWN;
    bool selectionDrag_ = false, selectionStarted_ = false, draggingTab_ = false;
    bool rectangleSelection_ = false;
    UINT_PTR doubleClickSession_ = 0;
    DWORD doubleClickTime_ = 0;
    POINT doubleClickPoint_{};
    std::bitset<256> shortcutKeys_;
    bool imeComposing_ = false;
    UINT_PTR imeSession_ = 0;
    wchar_t highSurrogate_ = 0;
    unsigned surrogateScan_ = 0, surrogateRepeat_ = 1;
    int wheelDelta_ = 0, zoomWheelDelta_ = 0;
    UINT_PTR wheelTarget_ = 0;
    bool wheelHorizontal_ = false;
    GhosttyMods wheelMods_ = 0;
    std::bitset<8> pointerButtons_;
    int captionHot_ = -1, captionPressed_ = -1;
    GhosttyKey textPhysical_ = GHOSTTY_KEY_UNIDENTIFIED;
    GhosttyKeyAction textAction_ = GHOSTTY_KEY_ACTION_PRESS;
    GhosttyMods textMods_ = 0;
    uint32_t textBase_ = 0;
    GhosttyKeyEventWin32 textWin32_{};
    struct PressedKey {
        GhosttyKey key = GHOSTTY_KEY_UNIDENTIFIED;
        GhosttyMods mods = 0;
        uint32_t codepoint = 0;
        GhosttyKeyEventWin32 win32{};
    };
    std::array<PressedKey, 768> pressedKeys_{};
    std::optional<size_t> pendingTextKey_;
};

enum class ShortcutAction {
    NextTab, PreviousTab, NextPane, PreviousPane, NewTab, NewWindow, Close, SplitRight, SplitDown,
    Search, Copy, Paste, OpenConfig, ShellMenu, ZoomIn, ZoomOut, ResetZoom, ScrollUp, ScrollDown, CopyDiagnostics,
    PreviousPrompt, NextPrompt, ScrollTop, ScrollBottom,
};

struct ShortcutBinding {
    ShortcutAction action;
    WPARAM key = 0;
    GhosttyMods mods = 0;
};

struct PopupMenu;
std::optional<ShortcutBinding> readBinding(const std::wstring& name, const std::wstring& configured);
std::vector<ShortcutBinding> readBindings(const Settings& settings, std::wstring* error = nullptr);
std::wstring_view shortcutName(size_t index);
std::wstring shortcutChord(WPARAM key, GhosttyMods mods);
std::optional<ShortcutAction> shortcutFor(ShortcutStyle style, WPARAM key, GhosttyMods mods);
std::optional<ShortcutAction> shortcutFor(ShortcutStyle style, const std::vector<ShortcutBinding>& bindings,
                                         WPARAM key, GhosttyMods mods);
GhosttyMods modifiers();
GhosttyKey physicalKey(WPARAM key, LPARAM extra);
size_t keySlot(WPARAM vk, LPARAM flags);
Pane* paneAt(Pane& pane, POINT point);
uint32_t blend(uint32_t base, uint32_t ink, unsigned amount);
COLORREF winColor(uint32_t color);
bool highContrastEnabled();
struct ChromePalette {
    ChromePalette() = default;
    ChromePalette(const ThemeColors& theme, bool highContrast);

    uint32_t window{}, panel{}, field{}, hover{}, selected{}, pressed{};
    uint32_t ink{}, muted{}, disabled{}, selectedInk{}, edge{}, focus{};
    bool highContrast = false;
};

class DialogChrome {
public:
    void attach(HWND dialog, const ThemeColors& theme, bool highContrast);
    void update(const ThemeColors& theme, bool highContrast);
    int height() const;
private:
    void arrange();
    void paint(HWND control, HDC dc);
    static LRESULT CALLBACK dispatch(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                                     UINT_PTR id, DWORD_PTR data);
    static LRESULT CALLBACK controlProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                                        UINT_PTR id, DWORD_PTR data);
    HWND dialog_{}, caption_{}, maximize_{}, close_{};
    ChromePalette palette_;
    bool active_ = false, maximized_ = false;
};

void styleChromeButton(HWND button);
void styleChromeLabel(HWND label);
void styleChromeScroll(HWND control, const ChromePalette& palette, bool frame = false);
void setDialogIcon(HWND dialog);
void setDialogCaptionColors(HWND dialog, bool dark, COLORREF paper, COLORREF ink);
void drawDialogButton(const DRAWITEMSTRUCT& button, const ChromePalette& palette, bool primary);
bool chromeButtonHovered(HWND button);
void drawChromeButton(const DRAWITEMSTRUCT& button, COLORREF surface, COLORREF fill, COLORREF edge, COLORREF ink);
using ViewerImage = std::shared_ptr<const RasterImage>;
HRESULT startImageViewerRead(HWND window, UINT_PTR timer, std::future<ViewerImage>& result, std::wstring path,
                             std::shared_ptr<std::atomic_bool> cancelled);
void showImageViewer(HWND owner, const Config& config, bool highContrast, ViewerImage image, std::wstring path);
const wchar_t* recoveryLabel(RecoveryAction action);
bool reviewPaste(HWND owner, std::wstring& text, const Config& config, float points);
bool showNotice(HWND owner, const wchar_t* heading, const wchar_t* message, const wchar_t* action = nullptr);
std::wstring chooseFolder(HWND owner);
HWND openSettings(HWND owner, const Config& config);
bool translateSettings(MSG& message);
void refreshSettings(const std::wstring& status);
Config readStartupConfig(std::wstring& error);
void startConfigMonitor(const Config& config);
void stopConfigMonitor();
void requestConfigReload();
void openConfigFile(HWND owner);
bool openInNotepad(HWND owner, const std::wstring& file);
const Config* activeConfig();
HWND createWindow(LaunchOptions options, Config config, bool rememberSize = false);
void openWindow(LaunchOptions options, Config config);
bool registerWindowClass(HINSTANCE module);
int runWindowApplication(LaunchOptions options, Config config, const std::wstring& configError);
#ifdef STILL_WINDOW_TESTS
int runWindowTests(bool simulateTimeout, bool graphicsOnly, bool configReload);
#endif

class Window {
public:
    Window(LaunchOptions options, Config config, bool rememberSize);
    ~Window();
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    static void maintainWindows();
    static void dispatchPendingSessionUpdates();
    static bool applyConfig(const Config& config, Config* active = nullptr,
                            const std::vector<ShortcutBinding>* bindings = nullptr);
    static std::wstring configSaveError(const Config& config);
    static std::optional<Config> settingsConfig(HWND owner);
    static void showConfigStatus(const std::wstring& error);
    static void redrawUpdateStatus();
    bool pretranslate(const MSG& message);

private:
    static bool updateConfig(const Config& config, Config* active,
                             const std::vector<ShortcutBinding>* parsedBindings, bool validateOnly);
#ifdef STILL_WINDOW_TESTS
    friend int runWindowTests(bool, bool, bool);
#endif
    static BOOL CALLBACK maintainTimers(HWND window, LPARAM fallback);
    static BOOL CALLBACK dispatchPendingSessionUpdates(HWND window, LPARAM);
    static BOOL CALLBACK reportShutdownTimeouts(HWND window, LPARAM timedOut);
    int scale(int dip) const { return MulDiv(dip, dpi_, 96); }
    int padding() const { return scale(config_.padding); }
    int header() const { return scale(34); }
    int scrollbarWidth() const { return scale(12); }
    int horizontalTextPadding() const { return padding() + std::max(0, padding() - scrollbarWidth()); }
    void applyStartupSize(std::optional<WindowGrid> grid);
    void saveWindowSize() const;
    Pane* focus() { return sessions_.focus(); }
    Terminal* terminal() { auto* pane = focus(); return pane ? pane->terminal.get() : nullptr; }
    std::shared_ptr<Terminal> newTerminal(std::wstring directory, Shell shell, const LaunchProfile* profile = nullptr,
                                      std::optional<std::wstring> executable = std::nullopt);
    std::unique_ptr<Pane> pane(std::wstring directory, Shell shell, const LaunchProfile* profile = nullptr,
                                      std::optional<std::wstring> executable = std::nullopt);
    void beginSessionSwitch();
    void finishSessionSwitch();
    void newTab(std::wstring directory = {}, std::optional<Shell> shell = std::nullopt,
                const LaunchProfile* profile = nullptr, std::optional<std::wstring> executable = std::nullopt);
    void openShellMenu();
    void populateShellMenu(PopupMenu& popup, bool hasBash, bool hasPowerShell7,
                           bool hasCodex = false, bool hasClaude = false, bool hasPowerShell7Alias = false) const;
    void selectTab(size_t index);
    void closeTab(size_t index);
    bool needsCloseConfirmation(Pane& root);
    bool reviewClose(const wchar_t* heading);
    void split(bool stacked);
    void closePane();
    void retire(std::unique_ptr<Pane> pane);
    void cyclePane(int direction);
    void focusPane(Pane* pane);
    void layout();
    void layoutChrome(int width);
    void layoutPane(Pane& pane, RECT area);
    RECT paneContent(const Pane& pane) const;
    ScrollbarLayout scrollbarLayout(const Pane& pane) const;
    bool startScrollbar(Pane& pane, POINT point, GhosttyMouseButton button);
    void repeatScrollbarPage();
    void updateTabProgress(size_t index);
    void updateTaskbarProgress();
    void redraw();
    void finishOutputFrame();
    void queueAccessibility();
    void updateAccessibility();
    void resetCursorBlink();
    void updateAfterKeyboardInput(const Terminal& terminal, PasteResult result);
    void paint(HDC dc);
    void graphicsFailure();
    void scheduleFrameDeadline(UINT delay);
    struct BenchmarkPaint {
        LONGLONG snapshotStart = 0;
        LONGLONG drawStart = 0;
        LONGLONG drawEnd = 0;
        LONGLONG presentStart = 0;
        LONGLONG presentEnd = 0;
    };
    void recordBenchmarkFrame(const Pane* backgroundPane, const Frame* backgroundFrame, const BenchmarkPaint& timing);
    void reapSessions();
    void closeWindowSessions();
    std::optional<LRESULT> inputMessage(UINT message, WPARAM wparam, LPARAM& lparam);
    void paintPane(Pane& pane, const Pane* backgroundPane, const Frame* backgroundFrame);
    void paintHeader(int width, uint32_t background, uint32_t foreground);
    void paintScrollbar(const Pane& pane, const Frame& frame);
    void paintTabProgress(RECT tab, TerminalProgress progress, uint32_t background, uint32_t foreground,
                          ULONGLONG now);
    RECT recoveryButtonRect(const Pane& pane) const;
    void click(POINT point, GhosttyMouseButton button, bool doubleClick);
    void move(POINT point);
    void release(POINT point, GhosttyMouseButton button);
    void releaseAppButton(POINT point, GhosttyMouseButton button);
    POINT contentPoint(const Pane& pane, POINT point) const;
    std::wstring linkAt(Pane& pane, POINT point) const;
    ViewerImage imageAt(const Pane& pane, POINT point) const;
    void openTerminalLink(const std::wstring& target, Terminal& terminal);
    void openImage(ViewerImage image, std::wstring path = {});
    std::optional<POINT> linkHoverCell(const Pane& pane) const;
    bool pastDragThreshold(POINT point) const;
    void cancelDrag();
    void wheel(POINT point, int delta, bool horizontal = false);
    void updateIme();
    void insertText(std::wstring_view text, unsigned repeat = 1);
    void sendKey(size_t slot, GhosttyKey key, GhosttyMods mods, GhosttyKeyAction action,
                 uint32_t codepoint, std::string_view text, unsigned repeat, GhosttyKeyEventWin32 win32);
    void releaseKeys();
    void copy(bool commandOutput = false);
    void saveTerminalOutput(OutputRange range);
    void saveTerminalSnapshot();
    void openTerminalSnapshot();
    HRESULT startSnapshotRead(std::wstring path);
    HRESULT finishSnapshotRead();
    struct SnapshotWrite;
    HRESULT startSnapshotWrite(std::wstring path, std::shared_ptr<Terminal> session);
    static SnapshotWrite writeSnapshotFile(std::wstring path, std::span<const uint8_t> bytes);
    HRESULT startSnapshotReplace(std::wstring path, std::unique_ptr<StagedFile> staged);
    HRESULT finishSnapshotWrite();
    void advanceTerminalSnapshots();
    void applyTerminalResize(const GhosttyTerminalResizeWindowGrid& request);
    std::wstring tabLabel(const Tab& tab) const;
    void paste();
    void openTerminalMenu(POINT screenPoint);
    void completePaste();
    void cancelPaste();
    struct PendingClipboardRead {
        std::shared_ptr<ClipboardReadRequest> request;
        std::optional<ClipboardPolicy> policy;
        UINT_PTR session;
        ULONGLONG deadline;
        bool timerFallback;
        DWORD sequence = 0;
    };
    PendingClipboardRead takeClipboardRead();
    static bool ownsWindow(HWND owner, const Window* expected);
    Terminal* focusedSession(UINT_PTR id);
    bool clipboardTimerFallback() const { return clipboardRead_ && clipboardRead_->timerFallback; }
    void startClipboardRead(Terminal& requester, std::optional<ClipboardPolicy> policy = std::nullopt);
    void replyClipboardRead(UINT_PTR session, std::wstring_view text = {});
    void handleClipboardRequests(Terminal& requester, bool foreground);
    bool reviewClipboard(std::wstring_view text, bool reading);
    void showPasteResult(PasteResult result);
    bool locateBash();
    void retry(std::wstring directory = {});
    void recover();
    void readAccessibility(AccessibilitySnapshot& snapshot);
    void toggleSearch(bool show);
    void setSearchFont();
    void search(bool reverse);
    void resetSearch();
    void showSearchResult(std::optional<std::wstring> result);
    bool searching() const { return searchInput_ && IsWindowVisible(searchInput_); }
    bool shortcut(WPARAM key, GhosttyMods mods, HWND source = nullptr, bool repeat = false);
    void openConfig();
    void zoomFont(int delta);
    LRESULT handle(UINT message, WPARAM wparam, LPARAM lparam);

    HWND window_{}, searchInput_{}, searchNext_{}, searchClose_{};
    HFONT searchFont_{};
    RECT searchField_{}, searchResult_{};
    Config config_;
    std::vector<ShortcutBinding> bindings_;
    Graphics graphics_;
    float points_;
    bool rememberSize_;
    float zoomOffset_ = 0;
    WindowSessions sessions_;
    struct SnapshotFile {
        HRESULT status;
        std::wstring name;
        Terminal::PreparedSnapshot restore;
    };
    std::future<SnapshotFile> snapshotRead_;
    struct SnapshotWrite {
        HRESULT status;
        std::wstring target;
        std::unique_ptr<StagedFile> staged;
    };
    std::future<SnapshotWrite> snapshotWrite_;
    bool closeAfterSnapshotWrite_ = false;
    size_t nextSnapshotRestore_ = 0;
    WindowInputState input_;
    HeaderLayout chrome_;
    AccessibleWindow accessibility_ = std::make_shared<AccessibleState>();
    Microsoft::WRL::ComPtr<ITaskbarList3> taskbar_;
    std::optional<TerminalProgress> taskbarProgress_;
    UINT taskbarButtonCreated_ = 0;
    bool blink_ = true, framePending_ = false, activated_ = false, graphicsReady_ = false;
    bool coalesceOutput_ = false;
    ULONGLONG lastOutputUpdate_ = 0;
    ULONGLONG lastInteractiveFrame_ = 0;
    std::chrono::steady_clock::time_point frameWakeLimit_{};
    bool textBlink_ = true, hasBlinkingText_ = false;
    bool highContrast_ = false, animateProgress_ = true;
    bool destroyed_ = false, counted_ = false, sizingWindow_ = false;
    ULONGLONG frameFallbackAt_ = 0, graphicsRetryAt_ = 0;
    std::optional<PendingClipboardRead> clipboardRead_;
    bool clipboardReviewActive_ = false;
    bool closeReviewActive_ = false;
    bool accessibilityObserved_ = false, accessibilityPending_ = false;
    UINT dpi_ = 96;
    int graphicsFailures_ = 0;
    UINT frameDelay_ = 0;
    std::unique_ptr<PopupMenu> popup_;
    std::weak_ptr<const RasterImage> menuImage_;
    std::wstring searchStatus_;
    int benchmarkFrame_ = -1;
};
}
