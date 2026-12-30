#pragma once

#include "config.h"
#include "input_queue.h"
#include "terminal_types.h"
#include <thread>

inline constexpr DWORD SessionShutdownGraceMs = 5000;
enum class RecoveryAction { Restart, LocateBash, ChooseFolder };

// Borrowed until join(). The owning session keeps launch data stable.
struct SessionLaunch {
    const SessionConfig& config;
    Shell shell;
    const LaunchProfile* profile;
    const std::optional<std::wstring>& executable;
    const StartingDirectory& directory;
};

class SessionEvents {
public:
    virtual void started() = 0;
    virtual void receive(const uint8_t* bytes, DWORD count, bool trace) = 0;
    virtual void endOutput() = 0;
    virtual void notify() noexcept = 0;
    virtual void settlePrograms() = 0;
    virtual bool resizeGrid(TerminalSize size) = 0;
    virtual bool compressionPending() const = 0;
    virtual void compress() = 0;

protected:
    ~SessionEvents() = default;
};

// The UI publishes requests while the worker may be blocked inside ConPTY.
// Never keep this lock across a console call or a callback into the VT.
class GridRequests {
public:
    struct Request {
        TerminalSize size;
        uint64_t generation = 0;
    };
    bool publish(TerminalSize next, bool retry) {
        std::lock_guard lock(mutex_);
        if (current_.size == next && !retry) return false;
        current_.size = next;
        ++current_.generation;
        return true;
    }
    Request latest() const {
        std::lock_guard lock(mutex_);
        return current_;
    }

private:
    mutable std::mutex mutex_;
    Request current_;
};

class SessionRuntime {
public:
    SessionRuntime(UINT_PTR id, SessionEvents& events, InputQueue& input, std::wstring name);
    ~SessionRuntime();
    SessionRuntime(const SessionRuntime&) = delete;
    SessionRuntime& operator=(const SessionRuntime&) = delete;

    bool valid() const { return control_ != nullptr; }
    void start(SessionLaunch launch);
    void stop();
    void join();
    void wake() { if (control_) SetEvent(control_); }
    bool launched() const { return worker_.joinable(); }
    bool finished() const { return done_; }
    void markFinished() { done_ = true; }
    const std::atomic_bool& stopping() const { return stopping_; }
    const std::atomic_bool& abortOutput() const { return abortOutput_; }
    bool shutdownOverdue() const;
    bool reportOverdueShutdown();
    bool resizeFailed() const { return resizeFailed_; }
    bool ioFailed() const { return ioFailed_; }
    void requestGrid(TerminalSize size) {
        if (grid_.publish(size, resizeFailed())) wake();
    }
    std::wstring status() const;
    std::wstring startingDirectory(const std::wstring& requested) const {
        std::lock_guard lock(statusMutex_);
        return startingDirectory_.empty() ? requested : startingDirectory_;
    }
    RecoveryAction recovery() const {
        std::lock_guard lock(statusMutex_);
        return recovery_;
    }
    void openSnapshot() {
        std::lock_guard lock(statusMutex_);
        status_.clear();
        done_ = true;
    }

private:
    void finish(std::wstring status, RecoveryAction recovery = RecoveryAction::Restart);
    std::wstring failureMessage() const;
    GridRequests grid_;
    mutable std::mutex statusMutex_;
    std::wstring status_, startingDirectory_;
    RecoveryAction recovery_ = RecoveryAction::Restart;
    void run(const SessionLaunch& launch);
    void updateSize(COORD& signalled, HPCON console);
    UINT_PTR id_;
    SessionEvents& events_;
    InputQueue& inputQueue_;
    HANDLE control_;
    std::thread worker_;
    std::atomic_bool stopping_{false}, done_{false}, abortOutput_{false};
    std::atomic<ULONGLONG> stopTime_{0};
    bool resizeMismatch_ = false;
    enum class ShutdownStage { SessionWorker, CloseJob, CloseConsole, JoinReader, JoinWriter };
    std::atomic<ShutdownStage> shutdownStage_{ShutdownStage::SessionWorker};
    bool shutdownTimeoutReported_ = false;
    std::atomic_bool resizeFailed_{false}, ioFailed_{false};
    std::atomic<DWORD> readError_{0}, writeError_{0}, waitError_{0};
#ifdef STILL_SMOKE_TESTS
    friend struct TerminalTestAccess;
    std::wstring smokeDesktop_;
    std::atomic_uint failResizeAttempts_{0};
    std::atomic_bool failNextRead_{false};
    std::wstring smokeRcPath_;
    bool holdOutputWriter_ = false;
#endif
#ifdef STILL_WINDOW_TESTS
    friend struct TerminalTestAccess;
    std::atomic<DWORD> shutdownDelay_{0};
#endif
};
