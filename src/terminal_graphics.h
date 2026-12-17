#pragma once

#include "terminal.h"
#include "diagnostics.h"
#include "sixel.h"
#include <unordered_map>
#include <chrono>
#include <future>

class TerminalGraphics {
public:
    void write(Terminal& session, std::string_view bytes, std::unique_lock<std::mutex>& lock);
    void requestClear(Terminal& session);
    void endOutput(Terminal& session);
    void clearScreen(GhosttyTerminal terminal);
    void capture(Terminal& session, std::vector<Frame::Image>& images);
    uint64_t advance(GhosttyTerminal terminal, uint64_t now);
    bool indexed(uint64_t generation) const { return indexed_.contains(generation); }
    bool hasIndexedImages() const { return !indexed_.empty(); }
    bool atSnapshotBoundary() const { return state_ == State::Text || state_ == State::Delegate; }
    bool saveSnapshotImages(GhosttyTerminal terminal, std::vector<uint8_t>& bytes) const;
    bool loadSnapshotImages(GhosttyTerminal terminal, std::span<const uint8_t> bytes);

private:
    friend struct TerminalTestAccess;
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
    };
    struct Transfer {
        std::string options, payload;
    };
    struct IndexedImage {
        uint32_t id;
        GhosttyTerminalScreen screen;
    };

    enum class State { Text, Escape, Csi, ApcHeader, Kitty, DcsHeader, Dcs, OscHeader, Osc, Tmux, Delegate };
    void handleKitty(Terminal& session, std::string_view sequence, std::unique_lock<std::mutex>& lock);
    bool handleCsi(Terminal& session, std::string_view sequence);
    void handleDcs(Terminal& session, std::string_view sequence);
    void handleOsc(Terminal& session, std::string_view sequence, std::unique_lock<std::mutex>& lock);
    void place(Terminal& session, still::RasterImage image, uint32_t width, uint32_t height, bool sixel,
               bool keepCursor, still::AnimatedRaster animation = {});
    void writeText(Terminal& session, std::string_view text);
    void erase(Terminal& session, unsigned row, uint32_t firstColumn, uint32_t endColumn,
               GhosttyPointTag tag = GHOSTTY_POINT_TAG_ACTIVE);
    void clearAtBoundary(Terminal& session);
    std::pair<unsigned, unsigned> horizontalBounds(unsigned column, unsigned columns) const;
    void editColumns(Terminal& session, unsigned row, unsigned column, unsigned count, bool insert);
    void eraseDisplay(Terminal& session, unsigned mode);
    void prune(GhosttyTerminal terminal);
    bool reserveImages(GhosttyTerminal terminal, size_t requestedBytes);
    void inlineImage(Terminal& session, std::string_view args, std::string_view payload,
                     std::string& storage, bool multipart, std::unique_lock<std::mutex>& lock);
    enum class ImageJobStatus { Complete, Busy, Cancelled, TimedOut, Failed };
    template<class Work>
    static auto runImageJob(Terminal& session, std::unique_lock<std::mutex>& lock, Work work,
                            std::chrono::milliseconds budget = std::chrono::seconds(4))
        -> std::pair<ImageJobStatus, std::invoke_result_t<Work, const std::atomic_bool&>> {
        using Result = std::invoke_result_t<Work, const std::atomic_bool&>;
        const auto generation = session.gridGeneration_.load(std::memory_order_relaxed);
        const auto abandoned = [&] {
            return session.stopping_ || session.abortOutput_ ||
                   session.gridGeneration_.load(std::memory_order_relaxed) != generation;
        };
        if (abandoned()) return {ImageJobStatus::Cancelled, {}};
        if (imageJobs_.fetch_add(1) >= MaxImageJobs) {
            --imageJobs_;
            diagnose(DiagnosticOperation::DecodeInlineMedia, DiagnosticDomain::Win32, ERROR_BUSY,
                     session.id_, L"Decoder slots occupied");
            return {ImageJobStatus::Busy, {}};
        }
        std::thread worker;
        std::future<Result> result;
        std::shared_ptr<std::atomic_bool> cancelled;
        try {
            cancelled = std::make_shared<std::atomic_bool>(false);
            std::packaged_task<Result()> task([cancelled, work = std::move(work)] { return work(*cancelled); });
            result = task.get_future();
            worker = std::thread([task = std::move(task)]() mutable {
                task();
                --imageJobs_;
            });
        } catch (...) {
            --imageJobs_;
            diagnoseException(DiagnosticOperation::DecodeInlineMedia, session.id_);
            return {ImageJobStatus::Failed, {}};
        }
        const auto deadline = std::chrono::steady_clock::now() + budget;
        // The output reader retains its place in the stream while the window
        // and resize worker can use the terminal independently.
        lock.unlock();
        bool completed = false;
        while (!abandoned()) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) break;
            if (result.wait_until(std::min(deadline, now + std::chrono::milliseconds(20))) == std::future_status::ready) {
                completed = true;
                break;
            }
        }
        if (completed) worker.join();
        else {
            *cancelled = true;
            CancelSynchronousIo(worker.native_handle());
            worker.detach();
        }
        lock.lock();
        if (abandoned()) return {ImageJobStatus::Cancelled, {}};
        if (!completed) {
            diagnose(DiagnosticOperation::DecodeInlineMedia, DiagnosticDomain::Win32, ERROR_TIMEOUT, session.id_);
            return {ImageJobStatus::TimedOut, {}};
        }
        try { return {ImageJobStatus::Complete, result.get()}; }
        catch (...) {
            diagnoseException(DiagnosticOperation::DecodeInlineMedia, session.id_);
            return {ImageJobStatus::Failed, {}};
        }
    }
    static constexpr unsigned MaxImageJobs = 2;
    inline static std::atomic_uint imageJobs_{0};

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
