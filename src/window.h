#pragma once

#include "clipboard.h"
#include "workspace.h"
#include "frame_scheduler.h"

#include "graphics.h"
#include "accessibility.h"
#include "window_layout.h"
#include "window_chrome.h"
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

struct ScrollbarLayout {
    RECT track{}, thumb{};
};

struct WindowInputController {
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
    wchar_t highSurrogate_ = 0;
    unsigned surrogateScan_ = 0, surrogateRepeat_ = 1;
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
    std::optional<size_t> pendingTextKey_;

    void endDrag();
    int zoomSteps(int delta);
    int wheelSteps(UINT_PTR target, bool horizontal, GhosttyMods mod, int delta);
    UINT_PTR wheelTarget() const { return wheelTarget_; }
    int wheelRemainder() const { return wheelDelta_; }

    void pressKey(size_t slot, PressedKey key) { pressedKeys_[slot] = key; }
    GhosttyKey pressedKey(size_t slot) const { return pressedKeys_[slot].key; }
    PressedKey releaseKey(size_t slot) {
        if (pendingTextKey_ == slot) pendingTextKey_.reset();
        return std::exchange(pressedKeys_[slot], {});
    }
    void releaseKeys(Terminal* current);
    bool composing() const { return imeComposing_; }
    UINT_PTR imeSession() const { return imeSession_; }
    void beginIme(UINT_PTR session) {
        imeComposing_ = true;
        imeSession_ = session;
        pendingTextKey_.reset();
        highSurrogate_ = 0;
    }
    void endIme() {
        imeComposing_ = false;
        imeSession_ = 0;
    }
    bool cancelText() {
        pendingTextKey_.reset();
        highSurrogate_ = 0;
        imeSession_ = 0;
        return std::exchange(imeComposing_, false);
    }

private:
    std::array<PressedKey, 768> pressedKeys_{};
    bool imeComposing_ = false;
    UINT_PTR imeSession_ = 0;
    int wheelDelta_ = 0, zoomWheelDelta_ = 0;
    UINT_PTR wheelTarget_ = 0;
    bool wheelHorizontal_ = false;
    GhosttyMods wheelMods_ = 0;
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
using ViewerImage = std::shared_ptr<const RasterImage>;
HRESULT startImageViewerRead(HWND window, UINT_PTR timer, std::future<ViewerImage>& result, std::wstring path,
                             std::shared_ptr<std::atomic_bool> cancelled);
void showImageViewer(HWND owner, const Config& config, bool highContrast, ViewerImage image, std::wstring path);
const wchar_t* recoveryLabel(RecoveryAction action);
bool reviewPaste(HWND owner, std::wstring& text, const Config& config, float points);
INT_PTR reviewSettingsConflict(HWND owner, const wchar_t* description);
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

class WindowClipboardController {
public:
    struct PendingClipboardRead {
        std::shared_ptr<ClipboardReadRequest> request;
        std::optional<ClipboardPolicy> policy;
        UINT_PTR session;
        ULONGLONG deadline;
        bool timerFallback;
        DWORD sequence = 0;
    };
    bool timerFallback() const { return read_ && read_->timerFallback; }
    bool canStart(std::optional<ClipboardPolicy> policy) const {
        return !read_ && (!reviewing_ || policy == ClipboardPolicy::Allow);
    }
    bool shouldCancel(bool closing) const {
        return read_ && (closing || read_->policy != ClipboardPolicy::Allow);
    }
    bool reviewing() const { return reviewing_; }
    void setReviewing(bool active) { reviewing_ = active; }
    const PendingClipboardRead* pending() const { return read_ ? &*read_ : nullptr; }
    void start(PendingClipboardRead read) { read_.emplace(std::move(read)); }
    void attach(std::shared_ptr<ClipboardReadRequest> request) { read_->request = std::move(request); }
    PendingClipboardRead take() {
        auto pending = std::move(*read_);
        read_.reset();
        return pending;
    }

private:
    std::optional<PendingClipboardRead> read_;
    bool reviewing_ = false;
};

class WindowSnapshotTasks {
public:
    struct SnapshotFile {
        HRESULT status;
        std::wstring name;
        Terminal::PreparedSnapshot restore;
    };
    struct SnapshotWrite {
        HRESULT status;
        std::wstring target;
        std::unique_ptr<StagedFile> staged;
    };

    template<class Work> HRESULT startRead(HWND window, Work work);
    template<class Work> HRESULT startWrite(HWND window, Work work);
    SnapshotFile takeRead() { return snapshotRead_.get(); }
    SnapshotWrite takeWrite() { return snapshotWrite_.get(); }
    bool writing() const { return snapshotWrite_.valid(); }
    bool idle() const { return !snapshotRead_.valid() && !writing(); }
    bool readReady() const { return ready(snapshotRead_); }
    bool writeReady() const { return ready(snapshotWrite_); }
    bool deferClose() {
        if (!writing()) return false;
        return closeAfterSnapshotWrite_ = true;
    }
    bool takeClose() { return !writing() && std::exchange(closeAfterSnapshotWrite_, false); }
    void cancel() { snapshotRead_ = {}; snapshotWrite_ = {}; }
    bool advance(std::vector<Terminal*>& loading);

#ifdef STILL_WINDOW_TESTS
    auto& readForTest() { return snapshotRead_; }
    auto& writeForTest() { return snapshotWrite_; }
    bool closeDeferred() const { return closeAfterSnapshotWrite_; }
#endif

private:
    template<class T>
    static bool ready(const std::future<T>& job) {
        return job.valid() && job.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }
    std::future<SnapshotFile> snapshotRead_;
    std::future<SnapshotWrite> snapshotWrite_;
    bool closeAfterSnapshotWrite_ = false;
    size_t nextSnapshotRestore_ = 0;
};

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
    int header() const { return scale(ChromeMetrics::captionHeight); }
    int scrollbarWidth() const { return scale(12); }
    int horizontalTextPadding() const { return padding() + std::max(0, padding() - scrollbarWidth()); }
    void applyStartupSize(std::optional<WindowGrid> grid);
    void saveWindowSize() const;
    Pane* focus() { return workspace_.focus(); }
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
    // DXGI still needs a complete composite. Only the work before composition is selective.
    enum class Refresh { Visual, ChangedPanes, All };
    void redraw(Refresh refresh = Refresh::All);
    void redrawPane(Pane& pane);
    const Frame& paneFrame(Pane& pane);
    void flushDividerDrag();
    bool dividerPending_ = false;
#ifdef STILL_WINDOW_TESTS
    struct UiCounters {
        size_t redraws = 0, snapshots = 0, dividerLayouts = 0;
    } uiCounters_;
#endif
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
    bool headerDirty_ = true, headerUpdate_ = false;
    void compositeHeader(int width);
    void paintHeader(int width);
    void paintScrollbar(const Pane& pane, const Frame& frame);
    void paintTabProgress(RECT tab, TerminalProgress progress, ULONGLONG now);
    RECT recoveryButtonRect(const Pane& pane) const;
    void click(POINT point, GhosttyMouseButton button, bool doubleClick);
    void move(POINT point);
    void updateHover(POINT previous, POINT point);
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
    using SnapshotWrite = WindowSnapshotTasks::SnapshotWrite;
    using SnapshotFile = WindowSnapshotTasks::SnapshotFile;
    HRESULT startSnapshotWrite(std::wstring path, std::shared_ptr<Terminal> session);
    static SnapshotWrite writeSnapshotFile(std::wstring path, std::span<const uint8_t> bytes);
    HRESULT startSnapshotReplace(std::wstring path, std::unique_ptr<StagedFile> staged);
    HRESULT finishSnapshotWrite();
    void advanceTerminalSnapshots();
    void applyTerminalResize(const GhosttyTerminalResizeWindowGrid& request);
    const std::wstring& tabLabel(const Tab& tab) const;
    void paste();
    void openTerminalMenu(POINT screenPoint);
    void completePaste();
    void cancelPaste();
    using PendingClipboardRead = WindowClipboardController::PendingClipboardRead;
    PendingClipboardRead takeClipboardRead();
    static bool ownsWindow(HWND owner, const Window* expected);
    Terminal* focusedSession(UINT_PTR id);
    bool clipboardTimerFallback() const { return clipboard_.timerFallback(); }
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
    void updateCaption();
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
    LaunchOptions initialLaunch_;
    Workspace workspace_;
    SessionReaper reaper_;
    bool reapFallback_ = false;
    WindowSnapshotTasks snapshots_;
    WindowInputController input_;
    HeaderLayout chrome_;
    AccessibleWindow accessibility_ = std::make_shared<AccessibleState>();
    Microsoft::WRL::ComPtr<ITaskbarList3> taskbar_;
    std::optional<TerminalProgress> taskbarProgress_;
    UINT taskbarButtonCreated_ = 0;
    bool blink_ = true, activated_ = false, graphicsReady_ = false;
    FrameScheduler scheduler_;
    bool textBlink_ = true, hasBlinkingText_ = false;
    ChromePalette palette_;
    bool animateProgress_ = true;
    bool destroyed_ = false, counted_ = false, sizingWindow_ = false;
    ULONGLONG graphicsRetryAt_ = 0;
    WindowClipboardController clipboard_;
    bool closeReviewActive_ = false;
    bool accessibilityObserved_ = false, accessibilityPending_ = false;
    UINT dpi_ = 96;
    int graphicsFailures_ = 0;
    std::unique_ptr<PopupMenu> popup_;
    std::weak_ptr<const RasterImage> menuImage_;
    std::wstring searchStatus_;
    int benchmarkFrame_ = -1;
};
}
