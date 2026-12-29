#pragma once

#include "terminal_types.h"
#include "config.h"
#include "png.h"
#include <ghostty/vt.h>
#include <memory>
#include <span>
#include <vector>

struct Cell {
    std::wstring text;
    uint32_t foreground = 0;
    uint32_t background = 0;
    GhosttyStyleFlags flags = 0;
    uint8_t width = 1;
    bool selected = false;
    GhosttySgrUnderline underline = GHOSTTY_SGR_UNDERLINE_NONE;
    uint32_t underlineColor = 0;
    bool operator==(const Cell&) const = default;
};

struct LinkRange {
    // Inclusive cell indices in the viewport, in row-major order.
    size_t first, last;
    bool operator==(const LinkRange&) const = default;
};

struct LocalFileLink {
    std::wstring path;
    std::wstring location;
};

std::optional<LocalFileLink> localFileLink(std::wstring_view target);

struct Frame {
    struct Image {
        using Pixels = still::RasterImage;
        uint64_t generation = 0;
        GhosttyImageLayer layer{};
        int32_t column = 0, row = 0;
        uint32_t offsetX = 0, offsetY = 0, width = 0, height = 0;
        float sourceX = 0, sourceY = 0, sourceWidth = 0, sourceHeight = 0;
        std::shared_ptr<const Pixels> pixels;
        bool inlineImage = false;
        bool operator==(const Image&) const = default;
    };
    struct RowState {
        uint64_t revision = 0;
        bool blinking = false;
    };
    std::vector<std::vector<Cell>> rows;
    std::vector<RowState> rowStates;
    struct ImageBatch {
        uint64_t placementsGeneration, storageGeneration;
        std::vector<Image> placements;
        uint64_t paletteGeneration = 0;
    };
    std::shared_ptr<const ImageBatch> imageBatch;
    std::span<const Image> images() const {
        return imageBatch ? std::span<const Image>(imageBatch->placements) : std::span<const Image>{};
    }
    uint32_t background = 0;
    uint32_t foreground = 0;
    uint32_t cursorColor = 0;
    uint32_t cursorText = DefaultThemeColor;
    GhosttyRenderStateCursor cursor{};
    GhosttyTerminalScrollbar scrollbar{};
    std::optional<LinkRange> hoveredLink;
    bool hasBlinkingText = false;
};

// Short-lived view, valid only under the live VT lock. The size reference
// follows a resize when image decoding temporarily releases that lock.
struct TerminalSurface {
    GhosttyTerminal vt;
    const TerminalSize& size;
};

class GraphicsEvents {
public:
    virtual void replyGraphics(std::string_view bytes) = 0;
    virtual void requestClipboardRead() = 0;
    virtual void clearScreenLocked() = 0;
    virtual void notify() noexcept = 0;
    virtual UINT windowDpi() const = 0;

protected:
    ~GraphicsEvents() = default;
};

struct TerminalDownload {
    std::wstring name;
    std::vector<uint8_t> bytes;
};
