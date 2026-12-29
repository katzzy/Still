#pragma once

#include "clipboard.h"
#include "config.h"
#include "keyboard.h"
#include "png.h"
#include <ghostty/vt.h>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <utility>

inline constexpr UINT SessionUpdate = WM_APP + 1;
inline constexpr DWORD SessionShutdownGraceMs = 5000;
inline constexpr size_t SessionLimit = 32;

struct Cell {
    std::wstring text;
    uint32_t foreground = 0;
    uint32_t background = 0;
    GhosttyStyleFlags flags = 0;
    uint8_t width = 1;
    bool selected = false;
    GhosttySgrUnderline underline = GHOSTTY_SGR_UNDERLINE_NONE;
    uint32_t underlineColor = 0;
    bool operator==(const Cell&) const = default;
};

struct LinkRange {
    // Inclusive cell indices in the viewport, in row-major order.
    size_t first, last;
    bool operator==(const LinkRange&) const = default;
};

struct LocalFileLink {
    std::wstring path;
    std::wstring location;
};

std::optional<LocalFileLink> localFileLink(std::wstring_view target);

struct Frame {
    struct Image {
        using Pixels = still::RasterImage;
        uint64_t generation = 0;
        GhosttyImageLayer layer{};
        int32_t column = 0, row = 0;
        uint32_t offsetX = 0, offsetY = 0, width = 0, height = 0;
        float sourceX = 0, sourceY = 0, sourceWidth = 0, sourceHeight = 0;
        std::shared_ptr<const Pixels> pixels;
        bool inlineImage = false;
        bool operator==(const Image&) const = default;
    };
    struct RowState {
        uint64_t revision = 0;
        bool blinking = false;
    };
    std::vector<std::vector<Cell>> rows;
    std::vector<RowState> rowStates;
    struct ImageBatch {
        uint64_t placementsGeneration, storageGeneration;
        std::vector<Image> placements;
        uint64_t paletteGeneration = 0;
    };
    std::shared_ptr<const ImageBatch> imageBatch;
    std::span<const Image> images() const {
        return imageBatch ? std::span<const Image>(imageBatch->placements) : std::span<const Image>{};
    }
    uint32_t background = 0;
    uint32_t foreground = 0;
    uint32_t cursorColor = 0;
    uint32_t cursorText = DefaultThemeColor;
    GhosttyRenderStateCursor cursor{};
    GhosttyTerminalScrollbar scrollbar{};
    std::optional<LinkRange> hoveredLink;
    bool hasBlinkingText = false;
};

struct TerminalProgress {
    enum State : uint8_t { None, Normal, Error, Indeterminate, Paused };
    State state = None;
    uint8_t percent = 0;
    bool operator==(const TerminalProgress&) const = default;
};

enum class PasteResult {
    Queued, NeedsConfirmation, QueueFull, Unavailable,
    ClipboardBusy, ClipboardTimeout, ClipboardDenied, ClipboardUnavailable, ClipboardTooLarge,
};
enum class RecoveryAction { Restart, LocateBash, ChooseFolder };
enum class OutputRange { Viewport, Selection, History };

class Terminal {
    class SnapshotSave;
    class TerminalMutex {
    public:
        void lock() {
            if (GetCurrentThreadId() == owner_) {
                if (mutex_.try_lock()) return;
                ++interrupt_;
            }
            mutex_.lock();
        }
        bool try_lock() { return mutex_.try_lock(); }
        void unlock() { mutex_.unlock(); }
        uint64_t interrupt() const { return interrupt_.load(); }
    private:
        const DWORD owner_ = GetCurrentThreadId();
        std::atomic_uint64_t interrupt_{0};
        std::mutex mutex_;
    };
    struct SnapshotRestore;
    class SnapshotMemory {
    public:
        SnapshotMemory() = default;
        SnapshotMemory(const SnapshotMemory&) = delete;
        SnapshotMemory& operator=(const SnapshotMemory&) = delete;
        SnapshotMemory(SnapshotMemory&& other) noexcept : bytes_(std::exchange(other.bytes_, 0)) {}
        ~SnapshotMemory() { release(bytes_); }
        bool reserve(size_t length);
        void release(size_t length);
        size_t size() const { return bytes_; }
    private:
        size_t bytes_ = 0;
    };

public:
    using PreparedSnapshot = std::unique_ptr<SnapshotRestore>;
    struct SnapshotBuffer {
        SnapshotMemory memory;
        std::vector<uint8_t> bytes;
    };
    Terminal(HWND window, UINT_PTR id, const Config& config, std::wstring directory,
             std::optional<Shell> shell = std::nullopt, const LaunchProfile* profile = nullptr,
             std::optional<std::wstring> executable = std::nullopt);
    ~Terminal();
    Terminal(const Terminal&) = delete;
    Terminal& operator=(const Terminal&) = delete;

    void start();
    void stop();
    bool resizeFailed() const { return resizeFailed_; }
    bool finished() const { return done_; }
    bool readOnly() const { return readOnly_; }
    bool canRecover() const { return !readOnly() && finished(); }
    static constexpr size_t SnapshotFileLimit = 192 * 1024 * 1024;
    static constexpr size_t SnapshotProcessLimit = 768 * 1024 * 1024;
    static bool snapshotsAvailable();
    bool encodingSnapshot() const { return encodingSnapshot_; }
    std::optional<SnapshotBuffer> encodeSnapshot();
#ifdef STILL_SMOKE_TESTS
    std::vector<uint8_t> saveSnapshot();
#endif
    bool openSnapshot(std::vector<uint8_t> bytes, std::wstring name);
    static std::optional<SnapshotBuffer> allocateSnapshotBuffer(size_t length);
    static PreparedSnapshot prepareSnapshot(SnapshotBuffer buffer, bool compressHistory, HRESULT& status);
    bool openSnapshot(PreparedSnapshot restore, std::wstring name);
    bool loadSnapshotStep();
    bool snapshotLoading() const { return snapshotRestore_ && snapshotRestore_->decoder != nullptr; }
    bool snapshotIncomplete() const { return snapshotIncomplete_; }
    bool needsCloseConfirmation(ConfirmCloseSurface mode);
    bool shutdownOverdue() const;
    bool reportOverdueShutdown();
    UINT_PTR id() const { return id_; }
    Shell shell() const { return shell_; }
    const LaunchProfile* profile() const { return profile_ ? &*profile_ : nullptr; }
    bool takeBell() { return bellPending_.exchange(false); }
    struct DesktopNotification {
        std::wstring title, body;
    };
    std::deque<DesktopNotification> takeDesktopNotifications();
    TerminalProgress progress() const { return done_ ? TerminalProgress{} : progress_.load(); }
    struct ProgramSummary {
        unsigned priority = 0;
        std::wstring label;
    };
    ProgramSummary programSummary();
    bool takeProgramStatusChange() { return programStatusChanged_.exchange(false); }
    std::optional<GhosttyTerminalResizeWindowGrid> takeWindowResizeRequest();
    void applyLiveConfig(const Config& config, bool colorsChanged) noexcept;
    struct ClipboardWrite {
        std::wstring text;
        ClipboardPolicy policy;
    };
    std::optional<ClipboardWrite> takeClipboardWrite();
    std::optional<ClipboardPolicy> takeClipboardRead();
    ClipboardPolicy clipboardReadPolicy() const;
    ClipboardPolicy clipboardWritePolicy() const;
    void replyClipboardRead(std::wstring_view text = {});
    struct Download {
        std::wstring name;
        std::vector<uint8_t> bytes;
    };
    std::optional<Download> takeDownload();
    void notifyPendingDownload();
    static bool hasCapacity();
    void setVisible(bool visible) {
        visible_ = visible;
        if (!visible) deferOutputNotification(false);
    }
    void deferOutputNotification(bool defer) { outputNotificationDeferred_ = defer; }
    std::chrono::steady_clock::time_point lastOutputTime() const {
        return lastOutputTime_.load(std::memory_order_relaxed);
    }
    bool takeInteractiveOutput() { return interactiveOutputReady_.exchange(false); }
    void acknowledge() { notification_ = Notification::Idle; }
    bool needsUpdateDispatch() const { return notification_ == Notification::Fallback; }
    static HANDLE updateFallbackEvent() noexcept;
    void resize(uint16_t columns, uint16_t rows, uint32_t width, uint32_t height);
    const Frame& frame(std::optional<POINT> hoverCell = std::nullopt);
    const Frame& publishedFrame() const { return frame_; }
    bool bulkOutput() const { return bulkOutput_; }
    UINT frameDelay() const;
    std::wstring title();
    bool takeTitleChange() { return titleChanged_.exchange(false); }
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
    bool benchmarkStress() const { return benchmarkStress_; }

private:
    friend struct TerminalTestAccess;
    friend class TerminalGraphics;
    void run();
    void notify() noexcept;
    std::wstring linkAtLocked(int column, int row, LinkRange* range = nullptr);
    enum class InputPriority { Bulk, Normal, Control, Reply, Interrupt };
    PasteResult send(std::string_view bytes, InputPriority priority = InputPriority::Normal, bool motion = false) noexcept;
    PasteResult sendOwned(std::string bytes, InputPriority priority, bool motion = false) noexcept;
    PasteResult warnInputFull() noexcept;
    PasteResult queueInput(std::string bytes, InputPriority priority, bool motion = false);
    void followInput(PasteResult result, bool interactive = false);
    std::wstring reportedDirectory();
    void finish(std::wstring status, RecoveryAction recovery = RecoveryAction::Restart);
    void stopWriter();
    std::optional<unsigned> reportReady(std::string_view bytes, bool trace);
    void consumeOutput(const uint8_t* bytes, size_t size);
    struct ImageDecode {
        std::shared_ptr<Frame::Image::Pixels> pixels;
        bool gray, alpha;
        std::shared_ptr<const std::array<uint32_t, 256>> palette;
    };
    std::shared_ptr<const Frame::ImageBatch> captureImages(GhosttyKittyGraphics graphics, uint64_t storageGeneration,
                                                         std::vector<ImageDecode>& decodes);
    static void convertImages(const std::vector<ImageDecode>& decodes);
    void requestClipboardRead();
    void sendClipboardRead(std::wstring_view text);
    void replyKittyClipboardRead(const GhosttyClipboardRead& request);
    PasteResult encodePaste(const GhosttyPaste& paste);
    void sendFocusReport(bool focused);
    void reportColorSchemeLocked();
    void updateProgramStatus(const GhosttyTerminalProgramStatus& report);
    void updateCommandStatus(const GhosttyTerminalSemanticPrompt& event);
    void settleProgramStatusLocked();
    void programStatusChanged();
    void clearSearchSelectionLocked();
    bool commandSelectionLocked(GhosttyTrackedGridRef cell, GhosttySelection& selection);
    void clearScreenLocked();
    struct Size {
        uint16_t columns = 80, rows = 24;
        uint32_t width = 8, height = 16;
        bool operator==(const Size&) const = default;
    };
    bool resizeGrid(Size size);
    void updateSize(COORD& size, HPCON console);
    void wakeScrollbackCompressionLocked();
    void releaseScrollbackReservation();

    HWND window_;
    UINT_PTR id_;
    void applyTerminalColors(const TerminalPalette& colors, bool initial = false) noexcept;
    SessionConfig config_;
    TerminalPalette terminalColors_;
    bool themeRedraw_ = false;
    std::optional<std::wstring> executable_;
    size_t extraScrollback_ = 0;
    std::wstring initialDirectory_;
    Shell shell_;
    std::optional<LaunchProfile> profile_;
    std::wstring status_;
    // Protects the live VT, sizing and session metadata shared with the workers.
    // When both VT and render state are needed, acquire terminalMutex_ before snapshotMutex_.
    TerminalMutex terminalMutex_;
    std::atomic_bool encodingSnapshot_{false};
    std::mutex statusMutex_;
    size_t bytesSinceFrame_ = 0;
    std::atomic<TerminalProgress> progress_{};
    std::mutex snapshotMutex_;
    // UI-thread-owned restore state. Its allocator must outlive the decoded terminal.
    struct SnapshotRestore {
        explicit SnapshotRestore(SnapshotBuffer buffer) : input(std::move(buffer)) {}
        GhosttyAllocator allocator{};
        SnapshotMemory memory;
        SnapshotBuffer input;
        bool budgetExceeded = false;
        size_t offset = 0;
        size_t vtEnd = 0;
        Size size;
        std::unique_ptr<std::remove_pointer_t<GhosttyTerminal>, decltype(&ghostty_terminal_free)>
            candidate{nullptr, ghostty_terminal_free};
        std::unique_ptr<std::remove_pointer_t<GhosttySnapshotDecoder>, decltype(&ghostty_snapshot_decoder_free)>
            decoder{nullptr, ghostty_snapshot_decoder_free};
    };
    PreparedSnapshot snapshotRestore_;
    std::wstring snapshotName_;
    bool readOnly_ = false, snapshotIncomplete_ = false;
    GhosttyTerminal terminal_{};
    GhosttyRenderState snapshot_{};
    GhosttyRenderStateRowIterator rows_{};
    GhosttyRenderStateRowCells cells_{};
    GhosttyRenderStateImageIterator images_{};
    std::unique_ptr<class TerminalGraphics> terminalGraphics_;
    std::optional<Download> download_;
    std::string* kittyReply_ = nullptr;
    std::shared_ptr<const Frame::ImageBatch> snapshotImages_;
    GhosttySearch search_{};
    SessionKeyboard keyboard_;
    GhosttyMouseEncoder mouseEncoder_{};
    GhosttyMouseEvent mouseEvent_{};
    GhosttySelectionGesture selectionGesture_{};
    GhosttyTrackedGridRef commandCell_{};
    GhosttySelectionGestureEvent selectionPress_{}, selectionDrag_{}, selectionScroll_{};
    std::string needle_;
    bool searchNeedsFeed_ = false, searchBackward_ = false, searchSelection_ = false;
    Frame frame_;
    bool bulkOutput_ = false;
    uint64_t rowRevision_ = 0;
    Size appliedSize_, desiredSize_;
    uint64_t resizeGeneration_ = 0;
    std::atomic_uint64_t gridGeneration_{0};
    bool resizeMismatch_ = false;
    bool focused_ = false, focusReporting_ = false;
    std::optional<GhosttyColorScheme> lastColorScheme_;
    std::optional<GhosttyTerminalResizeWindowGrid> windowResizeRequest_;
    struct ProgramRecord {
        std::string id;
        GhosttyProgramStatusState state;
        GhosttyProgramStatusKind kind;
        int progress;
        std::wstring title, message;
    };
    std::deque<ProgramRecord> programRecords_;
    GhosttySemanticPromptKind commandStage_ = GHOSTTY_SEMANTIC_PROMPT_INVALID;
    std::optional<int32_t> commandExitCode_;
    std::atomic_bool programStatusChanged_{false};
    bool snapshotBlocked_ = false;
    std::atomic_bool compressionScheduled_{false};
    bool compressionUnavailable_ = false;
    std::optional<uint64_t> compressionActivity_;
    std::atomic<ULONGLONG> holdDeadline_{0}, frameRetry_{0};
    ULONGLONG imageDeadline_ = 0;
    bool ready_ = false;

    HANDLE control_ = nullptr;
    std::thread worker_;
    std::mutex queueMutex_;
    std::condition_variable queued_;
    struct Input {
        std::string bytes;
        InputPriority priority;
        bool motion;
    };
    std::deque<Input> input_;
    size_t inputBytes_ = 0, writingBytes_ = 0;
    std::atomic_bool writerStopped_{false}, abortOutput_{false};
    std::atomic_uint64_t pasteInterrupt_{0};
    std::string* pasteBuffer_ = nullptr;
    bool pasteOverflow_ = false;
    struct KittyPaste {
        std::string text, png;
        DWORD sequence;
    };
    std::optional<KittyPaste> kittyPaste_;
    std::atomic_bool stopping_{false}, done_{false};
    enum class Notification { Idle, Posted, Fallback };
    std::atomic<Notification> notification_{Notification::Idle};
    std::atomic<ULONGLONG> stopTime_{0}, inputWarningUntil_{0}, replyWarningUntil_{0};
    enum class ShutdownStage { SessionWorker, CloseJob, CloseConsole, JoinReader, JoinWriter };
    std::atomic<ShutdownStage> shutdownStage_{ShutdownStage::SessionWorker};
    bool shutdownTimeoutReported_ = false;
    std::atomic_bool resizeFailed_{false}, ioFailed_{false};
    std::atomic<DWORD> readError_{0}, writeError_{0}, waitError_{0};
    inline static std::atomic_uint instances_{0};
    std::atomic_bool visible_{true}, outputNotificationDeferred_{false};
    std::atomic<std::chrono::steady_clock::time_point> lastOutputTime_{};
    std::atomic<ULONGLONG> interactiveOutputUntil_{0};
    std::atomic_bool interactiveOutputReady_{false};
    std::atomic_bool bellPending_{false}, titleChanged_{false};
    std::mutex desktopNotificationsMutex_;
    std::deque<DesktopNotification> desktopNotifications_;
    bool bellEnabled_ = true;
    std::mutex clipboardMutex_;
    std::optional<ClipboardWrite> clipboardWrite_;
    std::optional<ClipboardPolicy> clipboardReadRequested_;
    bool clipboardReadInFlight_ = false;
    bool osc52Write_ = false;
#ifdef STILL_SMOKE_TESTS
    std::optional<std::wstring> clipboardReadFixture_;
    std::string* outputFixture_ = nullptr;
    std::wstring smokeDesktop_;
    std::atomic_uint failResizeAttempts_{0};
    std::atomic_bool failNextRead_{false};
    std::wstring smokeRcPath_;
    bool holdOutputWriter_ = false;
    bool failNextFrame_ = false;
    bool failNextHoldRelease_ = false;
#endif
#ifdef STILL_WINDOW_TESTS
    std::atomic<DWORD> shutdownDelay_{0};
    static inline bool failNextTerminalFinalNotification_ = false;
    bool failFinalNotification_ = std::exchange(failNextTerminalFinalNotification_, false);
#endif
    std::atomic<RecoveryAction> recovery_{RecoveryAction::Restart};
    bool readyReported_ = false, stressStarted_ = false, stressFinished_ = false;
    std::atomic_bool benchmarkStress_{false};
    std::string benchmarkTail_;
};

bool benchmarkEnabled() noexcept;
bool benchmarkStagesEnabled() noexcept;
LONGLONG benchmarkTick() noexcept;
void benchmarkEvent(const wchar_t* name) noexcept;
