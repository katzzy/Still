#pragma once

#include "terminal.h"
#include "clipboard.h"
#include "window_controllers.h"
#include "window_lifecycle.h"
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
inline constexpr UINT_PTR FileTimer = 11;
inline constexpr UINT_PTR DesktopNotificationTimer = 12, TabHintTimer = 13, LeaderTimer = 14;
inline constexpr UINT_PTR PaneFocusTimer = 15, SuccessTimer = 16;
inline constexpr INT_PTR SearchInput = 101, SearchNext = 102, SearchClose = 103;
inline const HINSTANCE instance = GetModuleHandleW(nullptr);
inline constexpr UINT FrameProbe = WM_APP + 12;
struct WindowWakeTimers {
    Win32Handle frameWake, animationWake;
    HWND frameOwner{}, animationOwner{};
    void scheduleFrameWake(HWND window, FrameScheduler::Clock::duration delay = FrameScheduler::QuietTime);
    void scheduleAnimationWake(HWND window, FrameScheduler::Clock::duration delay);
    void cancelFrameWake(HWND window);
    void cancelAnimationWake(HWND window);
    void dispatchFrameWake();
    void dispatchAnimationWake();
};

class ShutdownCoordinator {
public:
    ShutdownCoordinator();
    ~ShutdownCoordinator();
    ShutdownCoordinator(const ShutdownCoordinator&) = delete;
    ShutdownCoordinator& operator=(const ShutdownCoordinator&) = delete;

    void arm();
    void cancel();
    bool expired() const;

private:
    static void CALLBACK onTimer(PTP_CALLBACK_INSTANCE, void* context, PTP_TIMER current);
    SRWLOCK lock_ = SRWLOCK_INIT;
    ULONGLONG deadline_ = 0;
    PTP_TIMER timer_ = nullptr;
};

class Window;
struct WindowId {
    HWND handle;
    uint64_t generation;
};

class ConfigMonitor {
public:
    virtual ~ConfigMonitor() = default;
    virtual const Config& current() const = 0;
    virtual bool requestReload() = 0;
    virtual void dispatch(bool stopped) = 0;
#ifdef STILL_WINDOW_TESTS
    virtual bool testSupersededReload() = 0;
#endif
};

class AsyncDispatcher {
public:
    AsyncDispatcher();
    ~AsyncDispatcher();
    AsyncDispatcher(const AsyncDispatcher&) = delete;
    AsyncDispatcher& operator=(const AsyncDispatcher&) = delete;

    bool ready() const { return window_ != nullptr; }
    // Subscribe before starting the worker. Join it before detaching on the UI thread.
    void subscribe(ConfigMonitor* monitor) {
        ++generation_;
        monitor_ = monitor;
    }
    bool postConfig(bool stopped) const;
#ifdef STILL_WINDOW_TESTS
    HWND testHandle() const { return window_; }
#endif

private:
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    HWND window_{};
    ConfigMonitor* monitor_{};
    UINT_PTR generation_{};
};

struct ConfigStatus {
    LPARAM generation = 0;
    bool warning = false;
};

class UpdateService {
public:
    virtual ~UpdateService() = default;
    virtual void setPreferences(bool automatic, UpdateChannel channel) = 0;
    virtual void check(HWND owner) = 0;
    virtual bool inProgress() const = 0;
    virtual std::wstring_view available() const = 0;
    virtual void openRelease(HWND owner) = 0;
};

class WindowManager {
public:
    static Window* lookup(HWND handle);
    static Window* resolve(WindowId id);
    static std::vector<Window*> snapshot();

    uint64_t nextGeneration() { return ++generation_; }
    void opened();
    void retiring();
    void destroyed(bool retiring);
    bool empty() const { return count_ == 0; }
    int closingCount() const { return closing_; }
    bool shutdownExpired() const { return closing_ == count_ && shutdown_.expired(); }

    std::wstring_view availableUpdate() const {
        return updates ? updates->available() : std::wstring_view{};
    }

    std::unique_ptr<UpdateService> updates;
    bool (*deliverToast)(std::wstring_view, std::wstring_view) noexcept = nullptr;
    ConfigStatus configStatus;
    UINT_PTR menuSequence = 0;
    AsyncDispatcher dispatcher;
    SessionManager sessions;
    RenderDevicePool devices;
    std::unique_ptr<ConfigMonitor> monitor;
    WindowWakeTimers timers;
    bool timerFallback = false;

private:
    uint64_t generation_ = 0;
    int count_ = 0;
    int closing_ = 0;
    ShutdownCoordinator shutdown_;
};

class Application {
public:
    int run(LaunchOptions options, Config config, const std::wstring& configError);

private:
    WindowManager manager_;
};

struct ScrollbarLayout {
    RECT track{}, thumb{};
};

struct PopupMenu;
std::shared_ptr<PopupMenu> openEditMenu(HWND edit, POINT anchor, const ChromePalette& palette);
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
enum class SettingsTarget { Default, Profiles, File };
inline constexpr UINT SettingsPageCommand = WM_APP + 3;
HWND openSettings(HWND owner, const Config& config, SettingsTarget target = SettingsTarget::Default);
bool translateSettings(MSG& message);
void refreshSettings(const std::wstring& status);
Config readStartupConfig(std::wstring& error);
std::unique_ptr<ConfigMonitor> startConfigMonitor(const Config& config, AsyncDispatcher& dispatcher, ConfigStatus& status);
bool requestConfigReload(HWND owner);
void openConfigFile(HWND owner);
bool openInNotepad(HWND owner, const std::wstring& file);
const Config* activeConfig(HWND owner);
enum class WindowStart { Launch, ReceiveTab };
HWND createWindow(WindowManager& manager, LaunchOptions options, Config config, bool rememberSize = false,
                  WindowStart start = WindowStart::Launch);
void openWindow(WindowManager& manager, LaunchOptions options, Config config);
bool registerWindowClass(HINSTANCE module);
int runHistoryPicker();
#ifdef STILL_WINDOW_TESTS
int runWindowTests(bool simulateTimeout, bool graphicsOnly, bool configReload);
#endif

struct CommandArgs {
    HWND source = nullptr;
    POINT point{-1, -1};
    WindowId destination{};
    size_t index = SIZE_MAX;
    bool output = false;
    bool palette = false;
};
struct CommandState {
    std::wstring_view reason{};
    bool checked = false;
    WindowId destination{};
    bool enabled() const { return reason.empty(); }
};

struct MenuState {
    std::unique_ptr<PopupMenu> popup;
    std::weak_ptr<const RasterImage> image;
    std::vector<std::wstring> directories;
    std::vector<ShortcutAction> recent;

    void remember(ShortcutAction action) {
        std::erase(recent, action);
        recent.insert(recent.begin(), action);
    }
};

class MenuController;

// Snapshot the window identity before opening a modal review. Only borrow state
// again after resolving the same generation on the UI thread.
class WindowClipboardController {
public:
    WindowClipboardController(WindowId owner, ClipboardState& state, Workspace& workspace,
                              const WindowLifecycle& lifecycle, const Config& config, float points, bool& fallback) :
        owner_(owner), clipboard_(state), workspace_(workspace), lifecycle_(lifecycle),
        config_(config), points_(points), fallback_(fallback) {}

    bool reviewClipboard(std::wstring_view text, bool reading);
    void paste();
    void completePaste();
    void cancelPaste();
    bool insertInput(Terminal& requester);
    void handleClipboardRequests(Terminal& requester, bool foreground);

private:
    using PendingClipboardRead = ClipboardState::PendingClipboardRead;
    bool alive() const { return WindowManager::resolve(owner_) && !lifecycle_.retiring(); }
    Terminal* terminal() {
        auto* pane = workspace_.focus();
        return pane ? pane->terminal.get() : nullptr;
    }
    Terminal* focusedSession(UINT_PTR id);
    PendingClipboardRead takeClipboardRead();
    void startClipboardRead(Terminal& requester, std::optional<ClipboardPolicy> policy = std::nullopt);
    void replyClipboardRead(UINT_PTR session, std::wstring_view text = {});
    void showPasteResult(PasteResult result);

    WindowId owner_;
    ClipboardState& clipboard_;
    Workspace& workspace_;
    const WindowLifecycle& lifecycle_;
    const Config& config_;
    float points_;
    bool& fallback_;
};

class Window {
public:
    Window(WindowManager& manager, LaunchOptions options, Config config, bool rememberSize, WindowStart start);
    ~Window();
    WindowId id() const { return {window_, generation_}; }
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    static void checkForUpdates(HWND owner);
    static ConfigMonitor* configMonitor(HWND owner);
    static void maintainWindows(WindowManager& manager);
    static void dispatchPendingSessionUpdates();
    static bool applyConfig(const Config& config, Config* active = nullptr,
                            const std::vector<ShortcutBinding>* bindings = nullptr);
    static std::wstring configSaveError(const Config& config);
    static std::optional<Config> settingsConfig(HWND owner);
    static void showConfigStatus(ConfigStatus& status, const std::wstring& error);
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
    int scale(int dip) const { return pixels(dip, dpi_); }
    int padding() const { return scale(config_.padding); }
    int header() const { return scale(ChromeMetrics::captionHeight); }
    int scrollbarWidth() const { return scale(12); }
    int horizontalTextPadding() const { return padding() + std::max(0, padding() - scrollbarWidth()); }
    void applyStartupSize(std::optional<WindowGrid> grid);
    void saveWindowSize() const;
    Pane* focus() { return workspace_.focus(); }
    Terminal* terminal() { auto* pane = focus(); return pane ? pane->terminal.get() : nullptr; }
    std::shared_ptr<Terminal> newTerminal(StartingDirectory directory, Shell shell, const LaunchProfile* profile = nullptr,
                                      std::optional<std::wstring> executable = std::nullopt);
    std::unique_ptr<Pane> pane(StartingDirectory directory, Shell shell, const LaunchProfile* profile = nullptr,
                                      std::optional<std::wstring> executable = std::nullopt);
    void beginSessionSwitch();
    void finishSessionSwitch();
    void newTab(StartingDirectory directory = {}, std::optional<Shell> shell = std::nullopt,
                const LaunchProfile* profile = nullptr, std::optional<std::wstring> executable = std::nullopt);
    void openShellMenu();
    void selectTab(size_t index);
    void closeTab(size_t index);
    Window* nextDestination();
    bool transferTab(Window& destination);
    bool canMoveTab();
    void moveTabToWindow(WindowId destination);
    bool needsCloseConfirmation(Pane& root);
    bool reviewClose(const wchar_t* heading);
    bool canSplit(bool stacked);
    void split(bool stacked);
    void closePane();
    void retire(std::unique_ptr<Pane> pane);
    CommandState commandState(ShortcutAction action, const CommandArgs& args);
    bool execute(ShortcutAction action, CommandArgs args);
    bool execute(ShortcutAction action) { return execute(action, {}); }
    bool executeMenu(ShortcutAction action, const CommandArgs& args);
    MenuController menus();
    void openPicker(ShortcutAction mode);
    void activateSession(UINT_PTR id);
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
    void scheduleFrameDeadline(FrameScheduler::Clock::duration delay);
    struct BenchmarkPaint {
        LONGLONG snapshotStart = 0;
        LONGLONG drawStart = 0;
        LONGLONG drawEnd = 0;
        LONGLONG presentStart = 0;
        LONGLONG presentEnd = 0;
    };
    void recordBenchmarkFrame(const Pane* backgroundPane, const Frame* backgroundFrame, const BenchmarkPaint& timing);
    void reapSessions();
    void closeWindowSessions(bool waitForSave = true);
    std::optional<LRESULT> inputMessage(UINT message, WPARAM wparam, LPARAM& lparam);
    void paintDivider(const Pane& pane);
    void paintPane(Pane& pane, const Pane* backgroundPane, const Frame* backgroundFrame);
    enum class HeaderFocus { None, Tabs, NewTab, Profiles };
    HeaderFocus headerFocus_ = HeaderFocus::None;
    bool tabHints_ = false, leader_ = false;
    void cycleFocus(bool reverse);
    void headerKey(WPARAM key, GhosttyMods mods);
    void leaderKey(WPARAM key, GhosttyMods mods);
    bool headerDirty_ = true, headerUpdate_ = false;
    void compositeHeader(int width);
    void paintHeader(int width);
    void paintScrollbar(const Pane& pane, const Frame& frame);
    void paintTabProgress(RECT tab, TerminalProgress progress, const ChromePalette& palette);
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
    static constexpr std::wstring_view hintKeys = L"ASDFGHJKLQWERTYUIOPZXCVBNM";
    std::vector<Terminal::Hint> hints_;
    void hintKey(WPARAM key, GhosttyMods mods);
    bool copying_ = false;
    POINT copyCell_{};
    CopyShape copyShape_ = CopyShape::None;
    void leaveCopyMode();
    void copyKey(WPARAM key, GhosttyMods mods);
    void copy(bool commandOutput = false);
    void saveTerminalOutput(OutputRange range);
    void saveTerminalSnapshot();
    void openTerminalSnapshot();
    HRESULT startSnapshotRead(std::wstring path);
    HRESULT finishSnapshotRead();
    using Save = WindowFileTasks::Save;
    void saveTerminalDownload(Terminal::Download download);
    using SnapshotFile = WindowFileTasks::SnapshotFile;
    HRESULT startSnapshotWrite(std::wstring path, std::shared_ptr<Terminal> session);
    HRESULT finishWrite();
    void advanceFileTasks();
    void advanceSave();
    void applyTerminalResize(const GhosttyTerminalResizeWindowGrid& request);
    WindowClipboardController clipboard() {
        return {id(), clipboard_, workspace_, lifecycle_, config_, points_, manager_.timerFallback};
    }
    void openTerminalMenu(POINT screenPoint);
    static bool ownsWindow(HWND owner, const Window* expected);
    bool clipboardTimerFallback() const { return clipboard_.timerFallback(); }
    bool locateBash();
    void retry(std::wstring directory = {});
    void recover();
    void readAccessibility(AccessibilitySnapshot& snapshot);
    void toggleSearch(bool show);
    void search(bool reverse);
    void resetSearch();
    void showSearchResult(std::optional<std::wstring> result);
    bool searching() const { return searchBar_.visible(); }
    bool shortcut(WPARAM key, GhosttyMods mods, HWND source = nullptr, bool repeat = false);
    void updateCaption();
    void openConfig();
    void zoomFont(int delta);
    std::optional<LRESULT> menuMessage(UINT message, WPARAM wparam, LPARAM lparam);
    std::optional<LRESULT> chromeMessage(UINT message, WPARAM wparam, LPARAM lparam);
    std::optional<LRESULT> updateMessage(UINT message, WPARAM wparam);
    LRESULT handle(UINT message, WPARAM wparam, LPARAM lparam);

    HWND window_{}, tabTip_{};
    uint64_t generation_ = 0;
    std::wstring tipText_;
    void updateTabTips();
    SearchBar searchBar_;
    Config config_;
    std::vector<ShortcutBinding> bindings_;
    Graphics graphics_;
    float points_;
    bool rememberSize_;
    float zoomOffset_ = 0;
    LaunchOptions initialLaunch_;
    WindowStart start_;
    WindowManager& manager_;
    Workspace workspace_;
    SessionReaper reaper_;
    bool reapFallback_ = false;
    WindowFileTasks files_;
    WindowInputController input_;
    HeaderLayout chrome_;
    AccessibleWindow accessibility_ = std::make_shared<AccessibleState>();
    TaskbarController taskbar_;
    bool blink_ = true, activated_ = false, graphicsReady_ = false;
    void updateRefreshRate(bool force);
    HMONITOR monitor_{};
    FrameScheduler scheduler_;
    bool textBlink_ = true, hasBlinkingText_ = false;
    ChromePalette palette_, systemChrome_;
    bool animateProgress_ = true;
    WindowLifecycle lifecycle_;
    bool counted_ = false, sizingWindow_ = false;
    GraphicsRecovery recovery_;
    ClipboardState clipboard_;
    bool accessibilityObserved_ = false, accessibilityPending_ = false;
    UINT dpi_ = 96;
    MenuState menu_;
    std::vector<std::wstring> recentDirectories_;
    int benchmarkFrame_ = -1;
};
}
