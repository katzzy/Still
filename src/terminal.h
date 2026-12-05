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
    bool underline = false;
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
    Terminal(HWND window, UINT_PTR id, const Config& config, std::wstring directory);
    ~Terminal();
    Terminal(const Terminal&) = delete;
    Terminal& operator=(const Terminal&) = delete;

    void start();
    void stop();
    bool finished() const { return done_; }
    UINT_PTR id() const { return id_; }
    void acknowledge() { notified_ = false; }
    void resize(uint16_t columns, uint16_t rows, uint32_t width, uint32_t height);
    const Frame& frame();
    std::wstring title();
    std::wstring directory();
    std::wstring retryDirectory();
    std::wstring status();
    RecoveryAction recovery() const { return recovery_; }
    void key(GhosttyKey key, GhosttyMods mods, GhosttyKeyAction action, std::string_view text = {});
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
    void run();
    void notify();
    void send(std::string_view bytes);
    PasteResult queueInput(std::string bytes);
    std::wstring reportedDirectory();
    void finish(std::wstring status, RecoveryAction recovery = RecoveryAction::Restart);
    void stopWriter();
    void reportReady(std::string_view bytes);

    HWND window_;
    UINT_PTR id_;
    Config config_;
    std::wstring initialDirectory_;
    std::wstring status_ = L"Starting Git Bash…";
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
    ULONGLONG renderHold_ = 0;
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
    std::atomic<RecoveryAction> recovery_{RecoveryAction::Restart};
    bool benchmark_ = false, readyReported_ = false, stressStarted_ = false, stressFinished_ = false;
    std::string benchmarkTail_;
};

bool checkVt();
void benchmarkEvent(const wchar_t* name);
