#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace still {

// Only a successful Present ends a run of device failures.
class GraphicsRecovery {
public:
    unsigned failed(uint64_t now) {
        failures_ = std::min(failures_ + 1, 6u);
        const unsigned delay = 50u << failures_;
        retryAt_ = now + delay;
        return delay;
    }
    bool waiting(uint64_t now) const { return now < retryAt_; }
    bool preferSoftware() const { return failures_ >= 3; }
    void presented() {
        failures_ = 0;
        retryAt_ = 0;
    }
#ifdef STILL_WINDOW_TESTS
    void expire() { retryAt_ = 0; }
#endif

private:
    unsigned failures_ = 0;
    uint64_t retryAt_ = 0;
};

class FrameScheduler {
public:
    using Clock = std::chrono::steady_clock;
    enum class Action { Redraw, ArmTimer, Defer };
    static constexpr auto QuietTime = std::chrono::milliseconds(2);

    Action output(uint64_t now, bool interactive) {
        constexpr uint64_t outputIdleMs = 32, burstIdleMs = 100, interactiveIntervalMs = 32;
        const auto gap = now - lastOutput_;
        if (!lastOutput_ || gap >= burstIdleMs) coalesce_ = false;
        else if (gap < outputIdleMs) coalesce_ = true;
        lastOutput_ = now;
        // Redrawing an interactive batch must preserve an earlier echo deadline.
        if (interactive && coalesce_ && now - lastInteractive_ >= interactiveIntervalMs) {
            lastInteractive_ = now;
            return Action::Redraw;
        }
        if (pending_) return Action::Defer;
        return coalesce_ ? Action::ArmTimer : Action::Redraw;
    }

    bool typingIdle(uint64_t now) const { return now - lastInteractive_ >= 250; }
    bool arm(uint64_t now, Clock::time_point start, bool active, bool bulk, bool software) {
        pending_ = true;
        if (!active || !typingIdle(now) || (!bulk && software)) return false;
        limit_ = start + std::chrono::milliseconds(bulk ? 16 : 7);
        return true;
    }
    Clock::time_point target(Clock::time_point last) const { return std::min(last + QuietTime, limit_); }
    void finish() { pending_ = false; }
    void reset() { finish(); lastOutput_ = 0; }
    bool pending() const { return pending_; }

    void beginPaint() { delay_ = 0; }
    void request(unsigned delay) { delay_ = delay_ ? std::min(delay_, delay) : delay; }
    unsigned delay() const { return delay_; }
    void setFallback(uint64_t time) { fallback_ = time; }
    uint64_t fallback() const { return fallback_; }

#ifdef STILL_WINDOW_TESTS
    void simulatePending(Clock::time_point deadline = {}) { pending_ = true; limit_ = deadline; }
    Clock::time_point deadline() const { return limit_; }
#endif

private:
    bool pending_ = false, coalesce_ = false;
    uint64_t lastOutput_ = 0, lastInteractive_ = 0, fallback_ = 0;
    Clock::time_point limit_{};
    unsigned delay_ = 0;
};

}
