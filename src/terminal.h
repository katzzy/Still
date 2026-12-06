#pragma once

#include "config.h"
#include <ghostty/vt.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

inline constexpr UINT SessionUpdate = WM_APP + 1;

struct Cell {
    std::wstring text;
    uint32_t foreground = 0;
    uint32_t background = 0;
    GhosttyStyleFlags flags = 0;
    uint8_t width = 1;
    GhosttySgrUnderline underline = GHOSTTY_SGR_UNDERLINE_NONE;
    uint32_t underlineColor = 0;
};

struct Frame {
    std::vector<std::vector<Cell>> rows;
    uint32_t background = 0;
    uint32_t foreground = 0;
    uint32_t cursorColor = 0;
    GhosttyRenderStateCursor cursor{};
    bool hasBlinkingText = false;
};

enum class PasteResult { Queued, NeedsConfirmation, QueueFull, Unavailable };
enum class RecoveryAction { Restart, LocateBash, ChooseFolder };

class Terminal {
public:
    Terminal(HWND window, UINT_PTR id, const Config& config, std::wstring directory,
             std::optional<Shell> shell = std::nullopt);
    ~Terminal();
    Terminal(const Terminal&) = delete;
    Terminal& operator=(const Terminal&) = delete;

    void start();
    void stop();
    bool finished() const { return done_; }
    bool shutdownOverdue() const;
    UINT_PTR id() const { return id_; }
    Shell shell() const { return shell_; }
    static bool hasCapacity() { return instances_ < 32; }
    void setVisible(bool visible) { visible_ = visible; }
    void acknowledge() { notified_ = false; }
    void resize(uint16_t columns, uint16_t rows, uint32_t width, uint32_t height);
    const Frame& frame();
    UINT frameDelay() const;
    std::wstring title();
    std::wstring directory();
    std::wstring retryDirectory();
    std::wstring status();
    const wchar_t* warning() const;
    bool applicationKeypad();
    RecoveryAction recovery() const { return recovery_; }
    PasteResult key(GhosttyKey key, GhosttyMods mods, GhosttyKeyAction action, std::string_view text = {});
    bool mouse(GhosttyMouseAction action, GhosttyMouseButton button, GhosttyMods mods,
               float x, float y, bool held);
    void focus(bool focused);
    void scroll(int lines);
    void select(int column, int row, bool begin, bool word = false);
    void clearSearch();
    std::wstring copy();
    PasteResult paste(std::wstring_view text, bool allowUnsafe);
    std::optional<std::wstring> find(std::wstring_view text, bool backward);
    std::optional<std::wstring> advanceSearch();
    bool valid() const { return ready_; }

private:
    friend struct TerminalTestAccess;
    void run();
    void notify() noexcept;
    PasteResult send(std::string_view bytes) noexcept;
    PasteResult queueInput(std::string bytes, size_t reserve = 0);
    std::wstring reportedDirectory();
    void finish(std::wstring status, RecoveryAction recovery = RecoveryAction::Restart);
    void stopWriter();
    void reportReady(std::string_view bytes);
    void consumeOutput(const uint8_t* bytes, size_t size);
    void clearSearchSelectionLocked();
    void updateSize(COORD& size, HPCON console);

    HWND window_;
    UINT_PTR id_;
    Config config_;
    std::wstring initialDirectory_;
    Shell shell_;
    std::wstring status_;
    std::mutex terminalMutex_;
    std::mutex snapshotMutex_;
    GhosttyTerminal terminal_{};
    GhosttyRenderState snapshot_{};
    GhosttyRenderStateRowIterator rows_{};
    GhosttyRenderStateRowCells cells_{};
    GhosttySearch search_{};
    GhosttyKeyEncoder keyEncoder_{};
    GhosttyKeyEvent keyEvent_{};
    GhosttyMouseEncoder mouseEncoder_{};
    GhosttyMouseEvent mouseEvent_{};
    GhosttyTrackedGridRef anchor_{};
    std::string needle_;
    bool searchNeedsFeed_ = false, searchBackward_ = false, searchSelection_ = false;
    Frame frame_;
    std::vector<bool> blinkingRows_;
    uint16_t columns_ = 80, lines_ = 24;
    uint32_t cellWidth_ = 8, cellHeight_ = 16;
    struct Size {
        uint16_t columns = 80, rows = 24;
        uint32_t width = 8, height = 16;
        bool operator==(const Size&) const = default;
    };
    Size desiredSize_;
    bool focused_ = false, focusReporting_ = false;
    bool snapshotBlocked_ = false;
    std::atomic<ULONGLONG> holdDeadline_{0}, frameRetry_{0};
    bool ready_ = false;

    HANDLE control_ = nullptr;
    std::thread worker_;
    std::mutex queueMutex_;
    std::condition_variable queued_;
    std::deque<std::string> input_;
    size_t inputBytes_ = 0;
    bool writerStopped_ = false;
    std::string* pasteBuffer_ = nullptr;
    bool pasteOverflow_ = false;
    std::atomic_bool stopping_{false}, done_{false}, notified_{false};
    std::atomic<ULONGLONG> stopTime_{0}, inputWarningUntil_{0};
    std::atomic_bool resizeFailed_{false}, ioFailed_{false};
    inline static std::atomic_uint instances_{0};
    std::atomic_bool visible_{true};
#ifdef STILL_SMOKE_TESTS
    std::atomic_bool failNextResize_{false};
    std::atomic_bool failNextRead_{false};
    std::wstring smokeRcPath_;
    bool holdOutputWriter_ = false;
    bool failNextFrame_ = false;
    bool failNextHoldRelease_ = false;
#endif
#ifdef STILL_WINDOW_TESTS
    std::atomic_bool stallShutdown_{false};
#endif
    std::atomic<RecoveryAction> recovery_{RecoveryAction::Restart};
    bool readyReported_ = false, stressStarted_ = false, stressFinished_ = false;
    std::string benchmarkTail_;
};

bool checkVt();
bool benchmarkEnabled() noexcept;
void benchmarkEvent(const wchar_t* name) noexcept;
