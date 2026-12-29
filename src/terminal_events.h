#pragma once

#include <ghostty/vt.h>
#include <atomic>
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
    struct ProgramSummary {
        unsigned priority = 0;
        std::wstring label;
    };
    bool update(const GhosttyTerminalProgramStatus& report);
    bool updateCommand(const GhosttyTerminalSemanticPrompt& event);
    bool updateProgress(const GhosttyTerminalProgressReport& report) noexcept;
    bool settle();
    bool reset();
    ProgramSummary summary(bool finished) const;
    bool takeChanged() { return programStatusChanged_.exchange(false); }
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
    bool begin() {
        auto idle = Notification::Idle;
        return notification_.compare_exchange_strong(idle, Notification::Posted);
    }
    void fallback() { notification_ = Notification::Fallback; }
    void acknowledge() { notification_ = Notification::Idle; }
    bool pending() const { return notification_ == Notification::Fallback; }

private:
    enum class Notification { Idle, Posted, Fallback };
    std::atomic<Notification> notification_{Notification::Idle};
};
