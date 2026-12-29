#pragma once

#include "terminal_types.h"
#include "config.h"
#include "frame.h"

struct LocalFileLink {
    std::wstring path;
    std::wstring location;
};

std::optional<LocalFileLink> localFileLink(std::wstring_view target);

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
