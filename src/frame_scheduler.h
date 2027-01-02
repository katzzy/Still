#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>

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
    static constexpr auto FallbackInterval = std::chrono::milliseconds(10);

    void setRefreshRate(unsigned hz) {
        // EnumDisplaySettings reports 0 or 1 for the default display rate.
        if (hz < 24 || hz > 1000) hz = 60;
        nextTick_ = {};
        interval_ = std::chrono::nanoseconds(1'000'000'000 / hz);
    }
    Clock::duration interval() const { return interval_; }
    static uint64_t nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
    }

    Action output(uint64_t now, bool interactive) {
        constexpr uint64_t outputIdleMs = 32, burstIdleMs = 100;
        const auto gap = now - lastOutput_;
        if (!lastOutput_ || gap >= burstIdleMs) coalesce_ = false;
        else if (gap < outputIdleMs) coalesce_ = true;
        lastOutput_ = now;
        // Redrawing an interactive batch must preserve an earlier echo deadline.
        const auto interactiveIntervalMs = static_cast<uint64_t>(
            std::chrono::ceil<std::chrono::milliseconds>(interval_).count());
        if (interactive && coalesce_ && now - lastInteractive_ >= interactiveIntervalMs) {
            lastInteractive_ = now;
            return Action::Redraw;
        }
        if (pending_) return Action::Defer;
        return coalesce_ ? Action::ArmTimer : Action::Redraw;
    }

    bool typingIdle(uint64_t now) const { return now - lastInteractive_ >= 250; }
    std::optional<Clock::duration> arm(uint64_t now, Clock::time_point start, bool active, bool bulk, bool software) {
        pending_ = true;
        if (!active) return std::nullopt;
        // Keep small WARP batches coalesced for the usual timer interval. A precise
        // foreground wake avoids waiting for a second coarse WM_TIMER tick.
        if (!bulk && software) {
            limit_ = start + FallbackInterval;
            return FallbackInterval;
        }
        // Reserve part of the refresh period for the snapshot, drawing and Present.
        const Clock::duration budget = std::chrono::milliseconds(bulk ? 16 : 7);
        const auto wait = std::min(budget, interval_ * 3 / 4);
        limit_ = start + (typingIdle(now) ? wait : std::min<Clock::duration>(QuietTime, wait));
        return std::min<Clock::duration>(QuietTime, wait);
    }
    Clock::time_point target(Clock::time_point last) const { return std::min(last + QuietTime, limit_); }
    void finish() { pending_ = false; }
    void reset() { finish(); lastOutput_ = 0; }
    bool pending() const { return pending_; }

    void beginPaint(Clock::time_point start = Clock::now()) {
        delay_ = 0;
        paintStart_ = start;
        animated_ = false;
    }
    void animate() { animated_ = true; }
    Clock::duration remaining(Clock::time_point now) {
        if (!animated_) nextTick_ = {};
        else {
            // Advance on a stable timeline, without replaying missed frames after a stall.
            if (nextTick_ == Clock::time_point{} || nextTick_ + interval_ <= paintStart_)
                nextTick_ = paintStart_ + interval_;
            else if (nextTick_ <= paintStart_) nextTick_ += interval_;
        }
        const Clock::duration delay = std::chrono::milliseconds(delay_);
        if (!animated_) return delay;
        const auto tick = std::max(Clock::duration{1}, nextTick_ - now);
        return delay_ ? std::min(tick, delay) : tick;
    }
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
    Clock::duration interval_ = std::chrono::nanoseconds(16'666'666);
    Clock::time_point limit_{}, paintStart_{}, nextTick_{};
    bool animated_ = false;
    unsigned delay_ = 0;
};

}
