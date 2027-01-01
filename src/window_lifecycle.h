#pragma once

namespace still {
// UI-thread only. Confirmation dialogs can pump messages while a save is pending.
class WindowLifecycle {
public:
    enum class Phase { Creating, Active, CloseRequested, Saving, Retiring, Destroying, Destroyed };

    Phase phase() const { return phase_; }
    bool active() const { return phase_ == Phase::Active; }
    bool reviewing() const { return phase_ == Phase::CloseRequested; }
    bool retiring() const { return phase_ >= Phase::Retiring; }
    bool canRender() const { return phase_ != Phase::Creating && !retiring(); }

    void activate() {
        if (phase_ == Phase::Creating) phase_ = Phase::Active;
    }
    bool beginReview() {
        if (!active() && phase_ != Phase::Saving) return false;
        resume_ = phase_;
        phase_ = Phase::CloseRequested;
        return true;
    }
    void endReview() {
        if (reviewing()) phase_ = resume_;
    }
    void waitForSave() {
        if (active()) phase_ = Phase::Saving;
    }
    void finishSave() {
        if (phase_ == Phase::Saving) phase_ = Phase::Active;
    }
    bool retire() {
        if (!active()) return false;
        phase_ = Phase::Retiring;
        return true;
    }
    void destroying() { phase_ = Phase::Destroying; }
    void destroyed() { phase_ = Phase::Destroyed; }

private:
    Phase phase_ = Phase::Creating;
    Phase resume_ = Phase::Active;
};
}
