#include "input_queue.h"

#include <algorithm>

namespace {
constexpr size_t InputItems = 8192;
constexpr size_t InputReserveBytes = 32 * 1024;
constexpr size_t InputReserveItems = 128;
}

PasteResult InputQueue::enqueue(std::string bytes, Priority priority, bool motion) {
    if (bytes.empty()) return PasteResult::Queued;
    const auto reserve = static_cast<size_t>(priority);
    const auto byteLimit = Capacity + reserve * InputReserveBytes;
    const auto itemLimit = InputItems + reserve * InputReserveItems;
    {
        std::lock_guard lock(queueMutex_);
        if (writerStopped_) return PasteResult::Unavailable;
        if (motion && !input_.empty() && input_.back().motion) {
            const auto next = inputBytes_ - input_.back().bytes.size() + bytes.size();
            if (next + writingBytes_ > byteLimit) return PasteResult::QueueFull;
            input_.back().bytes = std::move(bytes);
            inputBytes_ = next;
            return PasteResult::Queued;
        }
        if (input_.size() >= itemLimit || inputBytes_ + writingBytes_ + bytes.size() > byteLimit)
            return PasteResult::QueueFull;
        const auto size = bytes.size();
        // A reply can pass queued paste, but the writer never injects bytes
        // into a paste that has already started.
        if (priority == Priority::Reply) {
            const auto paste = std::ranges::find(input_, Priority::Bulk, &Input::priority);
            input_.insert(paste, Input{std::move(bytes), priority, motion});
        } else input_.push_back({std::move(bytes), priority, motion});
        inputBytes_ += size;
        if (priority == Priority::Interrupt) {
            ++pasteInterrupt_;
            std::erase_if(input_, [&](const Input& input) {
                if (input.priority != Priority::Bulk) return false;
                inputBytes_ -= input.bytes.size();
                return true;
            });
        }
    }
    queued_.notify_one();
    return PasteResult::Queued;
}

void InputQueue::stop() {
    {
        std::lock_guard lock(queueMutex_);
        writerStopped_ = true;
        input_.clear();
        inputBytes_ = 0;
    }
    queued_.notify_all();
}

InputQueue::WriteLease::WriteLease(InputQueue& queue)
    : bytes(std::move(queue.input_.front().bytes)), priority(queue.input_.front().priority),
      queue_(&queue), interrupt_(queue.pasteInterrupt_.load()) {
    queue.input_.pop_front();
    queue.writingBytes_ = bytes.size();
    queue.inputBytes_ -= bytes.size();
}

InputQueue::WriteLease::~WriteLease() {
    if (!queue_) return;
    std::lock_guard lock(queue_->queueMutex_);
    queue_->writingBytes_ = 0;
}

InputQueue::WriteLease InputQueue::waitNext() {
    std::unique_lock lock(queueMutex_);
    queued_.wait(lock, [&] { return writerStopped_ || !input_.empty(); });
    if (writerStopped_) return WriteLease();
    return WriteLease(*this);
}

size_t InputQueue::pendingBytes() const {
    std::lock_guard lock(queueMutex_);
    return inputBytes_ + writingBytes_;
}
