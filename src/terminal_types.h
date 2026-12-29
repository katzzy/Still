#pragma once

#include <windows.h>
#include <atomic>
#include <cstdint>
#include <mutex>

class TerminalMutex {
public:
    void lock() {
        if (GetCurrentThreadId() == owner_) {
            if (mutex_.try_lock()) return;
            ++interrupt_;
        }
        mutex_.lock();
    }
    bool try_lock() { return mutex_.try_lock(); }
    void unlock() { mutex_.unlock(); }
    uint64_t interrupt() const { return interrupt_.load(); }
private:
    const DWORD owner_ = GetCurrentThreadId();
    std::atomic_uint64_t interrupt_{0};
    std::mutex mutex_;
};

struct TerminalSize {
    uint16_t columns = 80, rows = 24;
    uint32_t width = 8, height = 16;
    bool operator==(const TerminalSize&) const = default;
};
