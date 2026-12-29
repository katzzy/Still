#pragma once

#include "terminal_text.h"
#include "terminal_surface.h"

class TerminalGraphics;

// The caller holds mutex() for all live VT operations. Search advancement
// acquires it separately for each bounded history operation.
class TerminalCore {
public:
    TerminalCore();
    ~TerminalCore();
    void close();
    bool initialize(GraphicsEvents& events, UINT_PTR id, const std::atomic_bool& stopping,
                    const std::atomic_bool& abortOutput);
    void replace(GhosttyTerminal candidate, TerminalSize size);
    GhosttyTerminal vt() const { return vt_; }
    const TerminalSize& size() const { return size_; }
    TerminalSurface surface() const { return {vt_, size_}; }
    TerminalMutex& mutex() { return mutex_; }
    TerminalGraphics& graphics() { return *graphics_; }
    bool resize(TerminalSize size);
    void write(std::string_view bytes, std::unique_lock<TerminalMutex>& lock);
    void endOutput();

    TerminalSelection& selection() { return selection_; }
    void clearSearch();
    void invalidateSearch() { search_.invalidate(); }
    bool startSearch(std::string query, bool backward);
    std::optional<std::wstring> advanceSearch();

    void configureScrollback(const SessionConfig& config);
#ifdef STILL_SMOKE_TESTS
    size_t reservedScrollback() const { return extraScrollback_; }
#endif
    bool scheduleCompression();
    void startCompression(bool enabled) { compressionScheduled_ = enabled; }
    bool compressionScheduled() const { return compressionScheduled_; }
    void compress();

private:
    void releaseScrollbackReservation();
    size_t extraScrollback_ = 0;
    TerminalMutex mutex_;
    GhosttyTerminal vt_{};
    TerminalSize size_;
    std::atomic_uint64_t generation_{0};
    std::unique_ptr<TerminalGraphics> graphics_;
    TerminalSelection selection_;
    TerminalSearch search_;
    std::atomic_bool compressionScheduled_{false};
    bool compressionUnavailable_ = false;
    std::optional<uint64_t> compressionActivity_;
    ULONGLONG idleSince_ = 0;
};
