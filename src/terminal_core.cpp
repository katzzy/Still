#include "terminal_core.h"
#include "terminal_graphics.h"

#include <algorithm>
#include <utility>

namespace {
constexpr size_t MinimumScrollback = 1024 * 1024;
constexpr size_t ExtraScrollbackBudget = (512 - 32) * MinimumScrollback;
std::atomic_size_t extraScrollbackUsed{0};
}

TerminalCore::TerminalCore() = default;

TerminalCore::~TerminalCore() { close(); }

void TerminalCore::close() {
    if (!graphics_) return;
    selection_.release(vt_);
    search_.clear();
    graphics_.reset();
    if (vt_) ghostty_terminal_free(std::exchange(vt_, nullptr));
    releaseScrollbackReservation();
}

bool TerminalCore::initialize(GraphicsEvents& events, UINT_PTR id, const std::atomic_bool& stopping,
                              const std::atomic_bool& abortOutput) {
    graphics_ = std::make_unique<TerminalGraphics>(events, id, stopping, abortOutput, generation_);
    return ghostty_terminal_new(nullptr, &vt_, size_.columns, size_.rows) == GHOSTTY_SUCCESS &&
        ghostty_terminal_resize(vt_, size_.columns, size_.rows, size_.width, size_.height) == GHOSTTY_SUCCESS &&
        selection_.initialize();
}

void TerminalCore::replace(GhosttyTerminal candidate, TerminalSize size) {
    selection_.detach(vt_);
    search_.clear();
    ghostty_terminal_free(vt_);
    releaseScrollbackReservation();
    vt_ = candidate;
    size_ = size;
    ++generation_;
}

bool TerminalCore::resize(TerminalSize size) {
    if (size_ == size) return true;
    if (ghostty_terminal_resize(vt_, size.columns, size.rows, size.width, size.height) != GHOSTTY_SUCCESS)
        return false;
    size_ = size;
    ++generation_;
    return true;
}

void TerminalCore::write(std::string_view bytes, std::unique_lock<TerminalMutex>& lock) {
    graphics_->write(surface(), bytes, lock);
}

void TerminalCore::endOutput() {
    graphics_->endOutput(surface());
}

void TerminalCore::clearSearch() {
    selection_.clearMatch(vt_);
    search_.clear();
}

bool TerminalCore::startSearch(std::string query, bool backward) {
    return search_.start(vt_, selection_, std::move(query), backward);
}

std::optional<std::wstring> TerminalCore::advanceSearch() {
    return search_.advance(vt_, mutex_, selection_);
}

void TerminalCore::configureScrollback(const SessionConfig& config) {
    releaseScrollbackReservation();
    auto available = extraScrollbackUsed.load();
    const auto requested = std::max(config.scrollback, MinimumScrollback) - MinimumScrollback;
    do {
        extraScrollback_ = std::min(requested, ExtraScrollbackBudget - available);
    } while (!extraScrollbackUsed.compare_exchange_weak(available, available + extraScrollback_));
    const auto scrollback = MinimumScrollback + extraScrollback_;
    ghostty_terminal_set(vt_, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_BYTES, &scrollback);
    if (config.scrollbackLines)
        ghostty_terminal_set(vt_, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_LINES, &config.scrollbackLines);
}

void TerminalCore::releaseScrollbackReservation() {
    if (const auto reservation = std::exchange(extraScrollback_, 0)) extraScrollbackUsed -= reservation;
}

bool TerminalCore::scheduleCompression() {
    if (compressionUnavailable_ || compressionScheduled_) return false;
    uint64_t activity = 0;
    if (ghostty_terminal_compression_activity(vt_, &activity) != GHOSTTY_SUCCESS ||
        compressionActivity_ == activity) return false;
    compressionScheduled_ = true;
    return true;
}

void TerminalCore::compress() {
    constexpr DWORD compressionIdleInterval = 1500;
    uint64_t activity = 0;
    if (ghostty_terminal_compression_activity(vt_, &activity) != GHOSTTY_SUCCESS) {
        compressionUnavailable_ = true;
        compressionScheduled_ = false;
        return;
    }
    const auto now = GetTickCount64();
    if (compressionActivity_ != activity) {
        compressionActivity_ = activity;
        idleSince_ = now;
    } else if (now - idleSince_ >= compressionIdleInterval) {
        GhosttyTerminalCompressionResult step{};
        const auto compressed = ghostty_terminal_compress(vt_,
            GHOSTTY_TERMINAL_COMPRESSION_MODE_INCREMENTAL, &step);
        compressionUnavailable_ = compressed != GHOSTTY_SUCCESS ||
            step == GHOSTTY_TERMINAL_COMPRESSION_RESULT_UNSUPPORTED;
        if (compressionUnavailable_ || step == GHOSTTY_TERMINAL_COMPRESSION_RESULT_COMPLETE)
            compressionScheduled_ = false;
    }
}
