#pragma once

#include "terminal_types.h"
#include <ghostty/vt.h>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class TerminalGraphics;

class SnapshotCodec {
public:
    class SnapshotSave;
    struct SnapshotRestore;
    class SnapshotMemory {
    public:
        SnapshotMemory() = default;
        SnapshotMemory(const SnapshotMemory&) = delete;
        SnapshotMemory& operator=(const SnapshotMemory&) = delete;
        SnapshotMemory(SnapshotMemory&& other) noexcept : bytes_(std::exchange(other.bytes_, 0)) {}
        ~SnapshotMemory() { release(bytes_); }
        bool reserve(size_t length);
        void release(size_t length);
        size_t size() const { return bytes_; }
    private:
        size_t bytes_ = 0;
    };

    using PreparedSnapshot = std::unique_ptr<SnapshotRestore>;
    struct SnapshotBuffer {
        SnapshotMemory memory;
        std::vector<uint8_t> bytes;
    };
    static constexpr size_t SnapshotFileLimit = 192 * 1024 * 1024;
    static constexpr size_t SnapshotProcessLimit = 768 * 1024 * 1024;
    static bool snapshotsAvailable();
    static std::optional<SnapshotBuffer> allocateSnapshotBuffer(size_t length);
    static PreparedSnapshot prepareSnapshot(SnapshotBuffer buffer, bool compressHistory, HRESULT& status);
    static bool encode(GhosttyTerminal vt, const TerminalGraphics& graphics, SnapshotSave& output);
    bool advance(GhosttyTerminal vt, TerminalGraphics& graphics, UINT_PTR id);
    bool loading() const { return snapshotRestore_ && !snapshotRestore_->input.bytes.empty(); }
    void deferResize(TerminalSize size) { snapshotRestore_->size = size; }
    TerminalSize restoreSize() const { return snapshotRestore_->size; }
    bool incomplete() const { return snapshotIncomplete_; }
    bool opened() const { return snapshotRestore_ != nullptr; }
    void stopDecoding() { if (snapshotRestore_) snapshotRestore_->decoder.reset(); }
    std::wstring title() const;
    void adopt(PreparedSnapshot restore, std::wstring name) {
        snapshotRestore_ = std::move(restore);
        snapshotName_ = std::move(name);
    }

    // UI-thread-owned restore state. Its allocator must outlive the decoded terminal.
    struct SnapshotRestore {
        explicit SnapshotRestore(SnapshotBuffer buffer) : input(std::move(buffer)) {}
        GhosttyAllocator allocator{};
        SnapshotMemory memory;
        SnapshotBuffer input;
        bool budgetExceeded = false;
        size_t offset = 0;
        size_t vtEnd = 0;
        TerminalSize size;
        std::unique_ptr<std::remove_pointer_t<GhosttyTerminal>, decltype(&ghostty_terminal_free)>
            candidate{nullptr, ghostty_terminal_free};
        std::unique_ptr<std::remove_pointer_t<GhosttySnapshotDecoder>, decltype(&ghostty_snapshot_decoder_free)>
            decoder{nullptr, ghostty_snapshot_decoder_free};
    };

private:
    PreparedSnapshot snapshotRestore_;
    std::wstring snapshotName_;
    bool snapshotIncomplete_ = false;
};
