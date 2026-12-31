#pragma once

#include <ghostty/vt.h>
#include <atomic>
#include <windows.h>
#include <chrono>
#include <deque>
#include <mutex>
#include <optional>
#include <string>

struct TerminalProgress {
    enum State : uint8_t { None, Normal, Error, Indeterminate, Paused };
    State state = None;
    uint8_t percent = 0;
    bool operator==(const TerminalProgress&) const = default;
};

// Record and command changes are serialized by the VT lock. Return true
// only when the UI needs a new wakeup.
class ProgramStatus {
public:
    enum class CommandState { None, Running, Succeeded, Failed, Waiting, Snapshot, Exited };
    struct ProgramSummary {
        unsigned priority = 0;
        std::wstring label;
        CommandState command = CommandState::None;
    };
    bool update(const GhosttyTerminalProgramStatus& report);
    using Clock = std::chrono::steady_clock;
    bool updateCommand(const GhosttyTerminalSemanticPrompt& event, Clock::time_point now = Clock::now());
    bool updateProgress(const GhosttyTerminalProgressReport& report) noexcept;
    bool settle();
    bool reset();
    ProgramSummary summary(bool finished) const;
    bool takeChanged() { return programStatusChanged_.exchange(false); }
    CommandState takeLongCommand() { return longCommand_.exchange(CommandState::None); }
    TerminalProgress progress() const { return progress_.load(); }

private:
    bool changed() { return !programStatusChanged_.exchange(true); }
    std::atomic<TerminalProgress> progress_{};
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
    std::optional<Clock::time_point> commandStart_;
    std::chrono::seconds duration_{};
    std::atomic<CommandState> longCommand_{CommandState::None};
    std::atomic_bool programStatusChanged_{false};
};

class TerminalNotifications {
public:
    struct DesktopNotification {
        std::wstring title, body;
    };
    bool ring() { return !bellPending_.exchange(true); }
    bool takeBell() { return bellPending_.exchange(false); }
    void titleChanged() { titleChanged_ = true; }
    bool takeTitleChange() { return titleChanged_.exchange(false); }
    void publish(DesktopNotification notice);
    std::deque<DesktopNotification> takeDesktopNotifications();

private:
    std::atomic_bool bellPending_{false}, titleChanged_{false};
    std::mutex desktopNotificationsMutex_;
    std::deque<DesktopNotification> desktopNotifications_;
};

class UpdateDispatcher {
public:
    void setVisible(bool visible) {
        visible_ = visible;
        if (!visible) deferOutputNotification(false);
    }
    void deferOutputNotification(bool defer) { outputNotificationDeferred_ = defer; }
    std::chrono::steady_clock::time_point lastOutputTime() const {
        return lastOutputTime_.load(std::memory_order_relaxed);
    }
    bool takeInteractiveOutput() { return interactiveOutputReady_.exchange(false); }
    void prioritizeEcho() { interactiveOutputUntil_ = GetTickCount64() + 32; }
    bool onOutput() {
        // Scheduling hint only. The terminal mutex still protects the snapshot.
        lastOutputTime_.store(std::chrono::steady_clock::now(), std::memory_order_relaxed);
        const auto now = GetTickCount64();
        // Give only the first output batch after recent keyboard input priority.
        auto interactiveUntil = interactiveOutputUntil_.load(std::memory_order_relaxed);
        const bool interactive = interactiveUntil &&
            interactiveOutputUntil_.compare_exchange_strong(interactiveUntil, 0) && now < interactiveUntil;
        if (interactive) interactiveOutputReady_ = true;
        if (interactive || (!outputNotificationDeferred_ && (visible_ || now >= nextBackgroundUpdate_))) {
            nextBackgroundUpdate_ = now + 250;
            return true;
        }
        return false;
    }
#ifdef STILL_WINDOW_TESTS
    bool deferred() const { return outputNotificationDeferred_; }
    void setOutputTime(std::chrono::steady_clock::time_point time) { lastOutputTime_ = time; }
#endif
    bool begin() {
        auto idle = Notification::Idle;
        return notification_.compare_exchange_strong(idle, Notification::Posted);
    }
    void fallback() { notification_ = Notification::Fallback; }
    void acknowledge() { notification_ = Notification::Idle; }
    bool pending() const { return notification_ == Notification::Fallback; }

private:
    ULONGLONG nextBackgroundUpdate_ = 0;
    std::atomic_bool visible_{true}, outputNotificationDeferred_{false};
    std::atomic<std::chrono::steady_clock::time_point> lastOutputTime_{};
    std::atomic<ULONGLONG> interactiveOutputUntil_{0};
    std::atomic_bool interactiveOutputReady_{false};
    enum class Notification { Idle, Posted, Fallback };
    std::atomic<Notification> notification_{Notification::Idle};
};
