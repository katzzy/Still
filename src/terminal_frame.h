#pragma once

#include "terminal_surface.h"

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
    bool imagesEnabled() const { return images_ != nullptr; }
    void release();
    std::unique_lock<std::mutex> lock() { return std::unique_lock(mutex_); }
    bool hold(TerminalSurface surface, TerminalGraphics& media, const TerminalPalette& palette);
    GhosttyResult update(GhosttyTerminal vt, bool force);
    Images capture(TerminalSurface surface, TerminalGraphics& media, const TerminalPalette& palette,
                   GhosttyKittyGraphics graphics, uint64_t generation);
    bool publish(Images images, uint32_t selectionForeground, uint32_t selectionBackground, uint32_t cursorText,
                 bool powerShellPrompt, GhosttyTerminalScrollbar scrollbar, std::optional<LinkRange> hoveredLink);
    const Frame& published() const { return frame_; }
    void resetHover() { frame_.hoveredLink.reset(); }

#ifdef STILL_SMOKE_TESTS
    void failNextFrame() { failNextFrame_ = true; }
#endif

private:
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
    bool failNextFrame_ = false;
#endif
};
