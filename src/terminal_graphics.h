#pragma once

#include "terminal_surface.h"
#include "snapshot_codec.h"
#include "diagnostics.h"
#include "sixel.h"
#include <deque>
#include <unordered_map>
#include <chrono>
#include <future>

class TerminalGraphics {
public:
    TerminalGraphics(GraphicsEvents& events, UINT_PTR id, const std::atomic_bool& stopping,
                     const std::atomic_bool& abortOutput, const std::atomic_uint64_t& generation)
        : events_(events), id_(id), stopping_(stopping), abortOutput_(abortOutput), gridGeneration_(generation) {}
    bool writingClipboard() const { return osc52Write_; }
    bool hasDownload() const { return download_.has_value(); }
    std::optional<TerminalDownload> takeDownload() { return std::exchange(download_, std::nullopt); }
    bool captureReply(std::string_view bytes) {
        if (!kittyReply_) return false;
        kittyReply_->append(bytes);
        return true;
    }

    void write(TerminalSurface surface, std::string_view bytes, std::unique_lock<TerminalMutex>& lock);
    void requestClear(TerminalSurface surface);
    void endOutput(TerminalSurface surface);
    void clearScreen(GhosttyTerminal terminal);
    void capture(TerminalSurface surface, std::vector<Frame::Image>& images);
    uint64_t advance(GhosttyTerminal terminal, uint64_t now);
    bool indexed(uint64_t generation) const { return indexed_.contains(generation); }
    bool hasIndexedImages() const { return !indexed_.empty(); }
    bool atSnapshotBoundary() const { return state_ == State::Text || state_ == State::Delegate; }
    bool saveSnapshotImages(GhosttyTerminal terminal, SnapshotCodec::SnapshotSave& bytes) const;
    HRESULT loadSnapshotImages(GhosttyTerminal terminal, std::span<const uint8_t> bytes);

private:
    GraphicsEvents& events_;
    UINT_PTR id_;
    const std::atomic_bool& stopping_;
    const std::atomic_bool& abortOutput_;
    const std::atomic_uint64_t& gridGeneration_;
    std::optional<TerminalDownload> download_;
    std::string* kittyReply_ = nullptr;
    bool osc52Write_ = false;

#if defined(STILL_SMOKE_TESTS) || defined(STILL_WINDOW_TESTS)
    friend struct TerminalTestAccess;
#endif
    struct TrackedCell {
        void operator()(std::remove_pointer_t<GhosttyTrackedGridRef>* pin) const {
            ghostty_tracked_grid_ref_free(pin);
        }
    };
    struct Strip {
        struct Span {
            int32_t left, right;
            uint32_t source;
        };
        std::unique_ptr<std::remove_pointer_t<GhosttyTrackedGridRef>, TrackedCell> anchor;
        uint32_t y, height;
        std::vector<Span> shown;
    };
    struct PendingImage {
        ~PendingImage() { if (cancelled) *cancelled = true; }
        std::shared_ptr<std::atomic_bool> cancelled;
        std::future<still::AnimatedRaster> result;
        uint32_t width, height, maxWidth, maxHeight;
        bool preserve;
    };
    struct Placement {
        struct AnimationFrame {
            std::shared_ptr<const still::RasterImage> pixels;
            uint32_t delay;
        };
        uint64_t id;
        GhosttyTerminalScreen screen;
        uint32_t width, height;
        uint32_t cellWidth, cellHeight;
        bool sixel;
        std::shared_ptr<const still::RasterImage> pixels;
        std::vector<Strip> strips;
        size_t bytes = 0;
        std::vector<AnimationFrame> frames;
        size_t current = 0;
        uint32_t loops = 1;
        uint64_t deadline = 0;
        std::unique_ptr<PendingImage> pending;
    };
    struct ImageRestore {
        std::span<const uint8_t> bytes;
        std::deque<Placement> images;
        uint32_t count = 0, totalStrips = 0, totalSpans = 0;
        uint32_t stripsLeft = 0, spansLeft = 0;
        size_t totalPixels = 0;
    };
    std::unique_ptr<ImageRestore> imageRestore_;
    struct Transfer {
        std::string options, payload;
    };
    struct IndexedImage {
        uint32_t id;
        GhosttyTerminalScreen screen;
    };

    enum class State { Text, Escape, Csi, ApcHeader, Kitty, DcsHeader, Dcs, OscHeader, Osc, Tmux, Delegate };
    void handleKitty(TerminalSurface surface, std::string_view sequence, std::unique_lock<TerminalMutex>& lock);
    bool handleCsi(TerminalSurface surface, std::string_view sequence);
    void handleDcs(TerminalSurface surface, std::string_view sequence);
    void handleOsc(TerminalSurface surface, std::string_view sequence, std::unique_lock<TerminalMutex>& lock);
    void place(TerminalSurface surface, still::RasterImage image, uint32_t width, uint32_t height, bool sixel,
               bool keepCursor, still::AnimatedRaster animation = {}, std::unique_ptr<PendingImage> pending = {});
    void writeText(TerminalSurface surface, std::string_view text);
    void erase(TerminalSurface surface, unsigned row, uint32_t firstColumn, uint32_t endColumn,
               GhosttyPointTag tag = GHOSTTY_POINT_TAG_ACTIVE);
    void clearAtBoundary(TerminalSurface surface);
    std::pair<unsigned, unsigned> horizontalBounds(unsigned column, unsigned columns) const;
    void editColumns(TerminalSurface surface, unsigned row, unsigned column, unsigned count, bool insert);
    void eraseDisplay(TerminalSurface surface, unsigned mode);
    void prune(GhosttyTerminal terminal);
    bool reserveImages(GhosttyTerminal terminal, size_t requestedBytes, bool adding = false);
    void inlineImage(TerminalSurface surface, std::string_view args, std::string_view payload,
                     std::string& storage, bool multipart, std::unique_lock<TerminalMutex>& lock);
    template<class Work>
    static auto startImageJob(UINT_PTR session, Work work)
        -> std::future<std::invoke_result_t<Work>> {
        using Result = std::invoke_result_t<Work>;
        // File reads and media decoding have independent limits.
        static std::atomic_uint jobs{0};
        if (jobs.fetch_add(1) >= 2) {
            --jobs;
            diagnose(DiagnosticOperation::DecodeInlineMedia, DiagnosticDomain::Win32, ERROR_BUSY, session);
            return {};
        }
        try {
            std::packaged_task<Result()> task(std::move(work));
            auto result = task.get_future();
            std::thread([task = std::move(task)]() mutable {
                task();
                --jobs;
            }).detach();
            return result;
        } catch (...) {
            --jobs;
            diagnoseException(DiagnosticOperation::DecodeInlineMedia, session);
            return {};
        }
    }

    void completeInlineImages(GhosttyTerminal terminal);
    static void setPlacementPixels(Placement& placement, still::RasterImage image, still::AnimatedRaster animation);
    static std::pair<uint32_t, uint32_t> inlineSize(const PendingImage& pending, const still::RasterImage& image);
    static void finishInlineImage(Placement& placement, still::AnimatedRaster result);

    State state_ = State::Text;
    bool clearRequested_ = false, outputEnded_ = false;
    std::string sequence_;
    bool stringEscape_ = false, overflow_ = false;
    unsigned nesting_ = 0;
    bool displayMode_ = false, privatePalette_ = false, cursorRight_ = false;
    unsigned colorCount_ = still::SixelColorCount;
    unsigned topMargin_ = 0, bottomMargin_ = 0;
    unsigned leftMargin_ = 0, rightMargin_ = 0;
    still::SixelPalette palette_ = still::defaultSixelPalette();
    std::optional<Transfer> transfer_;
    std::optional<Transfer> indexedTransfer_;
    std::unordered_map<uint64_t, IndexedImage> indexed_;
    uint32_t nextKittyId_ = UINT32_MAX;
    std::deque<Placement> placements_;
    size_t placementBytes_ = 0;
    uint64_t nextImage_ = 0;
};
