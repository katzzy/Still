#pragma once

#include "benchmark.h"
#include "clipboard.h"
#include "clipboard_protocol.h"
#include "config.h"
#include "terminal_input.h"
#include "session_runtime.h"
#include "terminal_events.h"
#include "terminal_core.h"
#include "snapshot_codec.h"
#include "terminal_frame.h"
#include <ghostty/vt.h>
#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <memory>
#include <mutex>
#include <span>
#include <utility>

inline constexpr UINT SessionUpdate = WM_APP + 1;
inline constexpr size_t SessionLimit = 32;

enum class OutputRange { Viewport, Selection, History };

class Terminal : private GraphicsEvents, private SessionEvents {
public:
    using SnapshotBuffer = SnapshotCodec::SnapshotBuffer;
    using PreparedSnapshot = SnapshotCodec::PreparedSnapshot;
    Terminal(HWND window, UINT_PTR id, const Config& config, std::wstring directory,
             std::optional<Shell> shell = std::nullopt, const LaunchProfile* profile = nullptr,
             std::optional<std::wstring> executable = std::nullopt);
    ~Terminal();
    Terminal(const Terminal&) = delete;
    Terminal& operator=(const Terminal&) = delete;

    void start();
    void stop();
    bool resizeFailed() const { return runtime_.resizeFailed(); }
    bool finished() const { return runtime_.finished(); }
    bool readOnly() const { return snapshots_.opened(); }
    bool canRecover() const { return !readOnly() && finished(); }
    static constexpr size_t SnapshotFileLimit = SnapshotCodec::SnapshotFileLimit;
    static constexpr size_t SnapshotProcessLimit = SnapshotCodec::SnapshotProcessLimit;
    static bool snapshotsAvailable() { return SnapshotCodec::snapshotsAvailable(); }
    bool encodingSnapshot() const { return encodingSnapshot_; }
    std::optional<SnapshotBuffer> encodeSnapshot();
#ifdef STILL_SMOKE_TESTS
    std::vector<uint8_t> saveSnapshot();
#endif
    bool openSnapshot(std::vector<uint8_t> bytes, std::wstring name);
    static std::optional<SnapshotBuffer> allocateSnapshotBuffer(size_t length) {
        return SnapshotCodec::allocateSnapshotBuffer(length);
    }
    static PreparedSnapshot prepareSnapshot(SnapshotBuffer buffer, bool compressHistory, HRESULT& status) {
        return SnapshotCodec::prepareSnapshot(std::move(buffer), compressHistory, status);
    }
    bool openSnapshot(PreparedSnapshot restore, std::wstring name);
    bool loadSnapshotStep();
    bool snapshotLoading() const { return snapshots_.loading(); }
    bool snapshotIncomplete() const { return snapshots_.incomplete(); }
    bool needsCloseConfirmation(ConfirmCloseSurface mode);
    bool shutdownOverdue() const { return runtime_.shutdownOverdue(); }
    bool reportOverdueShutdown() { return runtime_.reportOverdueShutdown(); }
    UINT_PTR id() const { return id_; }
    Shell shell() const { return shell_; }
    const LaunchProfile* profile() const { return profile_ ? &*profile_ : nullptr; }
    bool takeBell() { return notices_.takeBell(); }
    using DesktopNotification = TerminalNotifications::DesktopNotification;
    std::deque<DesktopNotification> takeDesktopNotifications() { return notices_.takeDesktopNotifications(); }
    TerminalProgress progress() const { return runtime_.finished() ? TerminalProgress{} : programs_.progress(); }
    using ProgramSummary = ProgramStatus::ProgramSummary;
    ProgramSummary programSummary();
    bool takeProgramStatusChange() { return programs_.takeChanged(); }
    std::optional<GhosttyTerminalResizeWindowGrid> takeWindowResizeRequest();
    void applyLiveConfig(const Config& config, bool colorsChanged) noexcept;
    using ClipboardWrite = ClipboardProtocol::ClipboardWrite;
    std::optional<ClipboardWrite> takeClipboardWrite();
    std::optional<ClipboardPolicy> takeClipboardRead();
    ClipboardPolicy clipboardReadPolicy() const;
    ClipboardPolicy clipboardWritePolicy() const;
    void replyClipboardRead(std::wstring_view text = {});
    using Download = TerminalDownload;
    std::optional<Download> takeDownload();
    void notifyPendingDownload();
    static bool hasCapacity();
    void setVisible(bool visible) { updates_.setVisible(visible); }
    void deferOutputNotification(bool defer) { updates_.deferOutputNotification(defer); }
    auto lastOutputTime() const { return updates_.lastOutputTime(); }
    bool takeInteractiveOutput() { return updates_.takeInteractiveOutput(); }
    void acknowledge() { updates_.acknowledge(); }
    bool needsUpdateDispatch() const { return updates_.pending(); }
    static HANDLE updateFallbackEvent() noexcept;
    void resize(uint16_t columns, uint16_t rows, uint32_t width, uint32_t height);
    const Frame& frame(std::optional<POINT> hoverCell = std::nullopt);
    const Frame& publishedFrame() const { return frames_.published(); }
    bool bulkOutput() const { return bulkOutput_; }
    UINT frameDelay() const;
    std::wstring title();
    bool takeTitleChange() { return notices_.takeTitleChange(); }
    std::wstring directory();
    std::wstring retryDirectory();
    std::wstring status();
    const wchar_t* warning() const;
    bool applicationKeypad();
    RecoveryAction recovery() const { return recovery_; }
    PasteResult key(GhosttyKey key, GhosttyMods mods, GhosttyKeyAction action, std::string_view text = {},
                    uint32_t baseCodepoint = 0, unsigned repeat = 1, GhosttyKeyEventWin32 win32 = {},
                    bool interactive = false);
    PasteResult commitText(std::string_view text);
    bool mouse(GhosttyMouseAction action, GhosttyMouseButton button, GhosttyMods mods,
               float x, float y, bool held);
    void wheel(bool positive, GhosttyMods mods, float x, float y, bool held, bool horizontal = false);
    bool mouseReporting();
    void focus(bool focused);
    void scroll(int direction, bool byPrompt = false);
    void scrollPage(int direction);
    void scrollTo(double fraction);
    std::wstring linkAt(int column, int row);
    void select(int x, int y, bool begin, bool word = false, int scrollDirection = 0,
                bool line = false, bool rectangle = false);
    void selectAll();
    bool trackCommandOutput(POINT cell);
    std::string exportOutput(OutputRange range, GhosttyFormatterFormat format);
    void endSelectionGesture();
    void clearSearch();
    void clearScreen();
    bool hasSelection();
    std::wstring copy(std::string* html = nullptr, bool commandOutput = false);
    bool usesKittyPasteEvents();
    PasteResult pasteClipboard(const still::ClipboardReadRequest& clipboard);
    PasteResult paste(std::wstring_view text, bool allowUnsafe);
    std::optional<std::wstring> find(std::wstring_view text, bool backward);
    std::optional<std::wstring> advanceSearch();
    bool valid() const { return ready_; }
    bool benchmarkStress() const { return benchmark_.stress(); }

private:
    friend struct TerminalTestAccess;
    void started() override;
    void receive(const uint8_t* bytes, DWORD count, bool trace) override;
    void endOutput() override;
    bool compressionPending() const override { return core_.compressionScheduled(); }
    void compress() override;
    std::pair<TerminalSize, uint64_t> requestedGrid() override;
    void notify() noexcept override;
    UINT windowDpi() const override { return GetDpiForWindow(window_); }
    void replyGraphics(std::string_view bytes) override { send(bytes, InputPriority::Reply); }
    std::wstring linkAtLocked(int column, int row, LinkRange* range = nullptr);
    using InputPriority = InputQueue::Priority;
    PasteResult send(std::string_view bytes, InputPriority priority = InputPriority::Normal, bool motion = false) noexcept;
    PasteResult sendOwned(std::string bytes, InputPriority priority, bool motion = false) noexcept;
    PasteResult warnInputFull() noexcept;
    PasteResult queueInput(std::string bytes, InputPriority priority, bool motion = false) {
        if (runtime_.stopping()) return PasteResult::Unavailable;
        return inputQueue_.enqueue(std::move(bytes), priority, motion);
    }
    void followInput(PasteResult result, bool interactive = false);
    std::wstring reportedDirectory();
    void finish(std::wstring status, RecoveryAction recovery) override;
    void consumeOutput(const uint8_t* bytes, size_t size);
    void requestClipboardRead() override;
    void sendClipboardRead(std::wstring_view text);
    void replyKittyClipboardRead(const GhosttyClipboardRead& request);
    PasteResult encodePaste(const GhosttyPaste& paste);
    void sendFocusReport(bool focused);
    void reportColorSchemeLocked();
    void clearScreenLocked() override;
    using Size = TerminalSize;
    bool resizeGrid(Size size) override;
    void wakeScrollbackCompressionLocked();

    HWND window_;
    UINT_PTR id_;
    void applyTerminalColors(const TerminalPalette& colors, bool initial = false) noexcept;
    SessionConfig config_;
    TerminalPalette terminalColors_;
    bool themeRedraw_ = false;
    std::optional<std::wstring> executable_;
    std::wstring initialDirectory_;
    Shell shell_;
    std::optional<LaunchProfile> profile_;
    std::wstring status_;
    std::atomic_bool encodingSnapshot_{false};
    std::mutex statusMutex_;
    size_t bytesSinceFrame_ = 0;
    InputQueue inputQueue_;
    SessionRuntime runtime_;
    // The restore allocator must outlive the VT. Acquire core_.mutex() before frames_.lock().
    SnapshotCodec snapshots_;
    TerminalCore core_;
    TerminalFrameBuilder frames_;
    TerminalInput input_;
    bool bulkOutput_ = false;
    Size desiredSize_;
    uint64_t resizeGeneration_ = 0;
    std::optional<GhosttyColorScheme> lastColorScheme_;
    std::optional<GhosttyTerminalResizeWindowGrid> windowResizeRequest_;
    ProgramStatus programs_;
    bool snapshotBlocked_ = false;
    std::atomic<ULONGLONG> holdDeadline_{0}, frameRetry_{0};
    ULONGLONG imageDeadline_ = 0;
    bool ready_ = false;

    using KittyPaste = ClipboardProtocol::KittyPaste;
    UpdateDispatcher updates_;
    std::atomic<ULONGLONG> inputWarningUntil_{0}, replyWarningUntil_{0};
    inline static std::atomic_uint instances_{0};
    TerminalNotifications notices_;
    bool bellEnabled_ = true;
    ClipboardProtocol clipboard_;
#ifdef STILL_SMOKE_TESTS
    std::string* outputFixture_ = nullptr;
    bool failNextHoldRelease_ = false;
#endif
#ifdef STILL_WINDOW_TESTS
    static inline bool failNextTerminalFinalNotification_ = false;
    bool failFinalNotification_ = std::exchange(failNextTerminalFinalNotification_, false);
#endif
    std::atomic<RecoveryAction> recovery_{RecoveryAction::Restart};
    SessionBenchmark benchmark_;
};
