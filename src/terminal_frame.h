#pragma once

#include "terminal_surface.h"
#include <utility>

class TerminalGraphics;

class TerminalFrameBuilder {
public:
    struct ImageDecode {
        std::shared_ptr<Frame::Image::Pixels> pixels;
        bool gray, alpha;
        std::shared_ptr<const std::array<uint32_t, 256>> palette;
    };
    struct Images {
        std::vector<ImageDecode> decodes;
        std::shared_ptr<const Frame::ImageBatch> batch;
    };
    bool initialize();
    bool enableImages();
    void release();
    std::unique_lock<std::mutex> lock() { return std::unique_lock(mutex_); }
    void setHold(bool active, TerminalSurface surface, TerminalGraphics& media,
                 const TerminalPalette& palette, UINT_PTR id) noexcept;
    bool releaseExpiredHold(GhosttyTerminal vt, ULONGLONG now);
    bool held() const { return holdDeadline_ != 0; }
    bool blocked() const { return snapshotBlocked_; }
    struct ImageSource {
        GhosttyKittyGraphics graphics{};
        uint64_t generation = 0;
    };
    ImageSource advance(GhosttyTerminal vt, TerminalGraphics& media, ULONGLONG now);
    void recordOutput(size_t bytes) { bytesSinceFrame_ += bytes; }
    void finishCapture() {
        // One full pipe read buffer between snapshots indicates sustained bulk output.
        bulkOutput_ = std::exchange(bytesSinceFrame_, 0) >= 32 * 1024;
    }
    bool bulkOutput() const { return bulkOutput_; }
    bool due(ULONGLONG now) {
        if (frameRetry_ > now) return false;
        frameRetry_ = 0;
        return true;
    }
    void retryAt(ULONGLONG deadline) { frameRetry_ = deadline; }
    UINT delay(ULONGLONG warning) const;
    GhosttyResult update(GhosttyTerminal vt, bool force);
    Images capture(TerminalSurface surface, TerminalGraphics& media, const TerminalPalette& palette,
                   GhosttyKittyGraphics graphics, uint64_t generation);
    bool publish(Images images, uint32_t selectionForeground, uint32_t selectionBackground, uint32_t cursorText,
                 bool powerShellPrompt, GhosttyTerminalScrollbar scrollbar, std::optional<LinkRange> hoveredLink);
    const Frame& published() const { return frame_; }
    void resetHover() { frame_.hoveredLink.reset(); }

#ifdef STILL_SMOKE_TESTS
    void expireHoldWithFailure() {
        holdDeadline_ = GetTickCount64();
        failNextHoldRelease_ = true;
    }
    void failNextFrame() { failNextFrame_ = true; }
#endif

private:
    bool hold(TerminalSurface surface, TerminalGraphics& media, const TerminalPalette& palette);
    size_t bytesSinceFrame_ = 0;
    bool bulkOutput_ = false;
    bool snapshotBlocked_ = false;
    std::atomic<ULONGLONG> holdDeadline_{0}, frameRetry_{0};
    ULONGLONG imageDeadline_ = 0;
    std::shared_ptr<const Frame::ImageBatch> captureImages(TerminalSurface surface, TerminalGraphics& media,
        const TerminalPalette& palette, GhosttyKittyGraphics graphics, uint64_t storageGeneration,
        std::vector<ImageDecode>& decodes);
    void finishImages(Images& images);
    static void convertImages(const std::vector<ImageDecode>& decodes);
    std::mutex mutex_;
    GhosttyRenderState snapshot_{};
    GhosttyRenderStateRowIterator rows_{};
    GhosttyRenderStateRowCells cells_{};
    GhosttyRenderStateImageIterator images_{};
    std::shared_ptr<const Frame::ImageBatch> snapshotImages_;
    Frame frame_;
    uint64_t rowRevision_ = 0;
#ifdef STILL_SMOKE_TESTS
    bool failNextFrame_ = false, failNextHoldRelease_ = false;
#endif
};
