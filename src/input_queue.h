#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

enum class PasteResult {
    Queued, NeedsConfirmation, QueueFull, Unavailable,
    ClipboardBusy, ClipboardTimeout, ClipboardDenied, ClipboardUnavailable, ClipboardTooLarge,
};

// Multiple producers, one pipe writer. A lease keeps in-flight bytes charged.
class InputQueue {
public:
    static constexpr size_t Capacity = 8 * 1024 * 1024;
    enum class Priority { Bulk, Normal, Control, Reply, Interrupt };

    struct Input {
        std::string bytes;
        Priority priority;
        bool motion;
    };

    class WriteLease {
    public:
        WriteLease(const WriteLease&) = delete;
        WriteLease& operator=(const WriteLease&) = delete;
        ~WriteLease();
        explicit operator bool() const { return queue_ != nullptr; }
        bool interrupted() const { return queue_->pasteInterrupt_ != interrupt_; }
        std::string bytes;
        const Priority priority = Priority::Normal;

    private:
        friend class InputQueue;
        explicit WriteLease(InputQueue& queue);
        WriteLease() = default;
        InputQueue* queue_ = nullptr;
        uint64_t interrupt_ = 0;
    };

    PasteResult enqueue(std::string bytes, Priority priority, bool motion = false);
    WriteLease waitNext();
    void stop();
    bool stopped() const { return writerStopped_; }
    size_t pendingBytes() const;

#ifdef STILL_SMOKE_TESTS
    // Only inspect a live view in tests with no worker.
    const auto& itemsForTest() const { return input_; }
#endif

private:
    mutable std::mutex queueMutex_;
    std::condition_variable queued_;
    std::deque<Input> input_;
    size_t inputBytes_ = 0, writingBytes_ = 0;
    std::atomic_bool writerStopped_{false};
    std::atomic_uint64_t pasteInterrupt_{0};
};
