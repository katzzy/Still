#include "benchmark.h"
#include "config.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace {
const std::wstring& benchmarkPath() {
    static const auto path = environment(L"STILL_BENCH_LOG");
    return path;
}

struct Event {
    std::array<char, 128> name{};
    LONGLONG ticks = 0;
};

class BenchmarkLog {
public:
    explicit BenchmarkLog(const std::wstring& path) {
        file_ = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file_ == INVALID_HANDLE_VALUE) return;
        try { worker_ = std::thread([this] { flush(); }); }
        catch (...) { CloseHandle(file_); file_ = INVALID_HANDLE_VALUE; }
    }
    ~BenchmarkLog() {
        if (file_ == INVALID_HANDLE_VALUE) return;
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_one();
        worker_.join();
        CloseHandle(file_);
    }
    void record(const wchar_t* name) {
        if (file_ == INVALID_HANDLE_VALUE) return;
        LARGE_INTEGER time{};
        QueryPerformanceCounter(&time);
        Event event{};
        event.ticks = time.QuadPart;
        if (!WideCharToMultiByte(CP_UTF8, 0, name, -1, event.name.data(),
                                 static_cast<int>(event.name.size()), nullptr, nullptr)) return;
        std::lock_guard lock(mutex_);
        auto& pending = buffers_[pending_];
        if (count_ == pending.size()) {
            ++dropped_;
            return;
        }
        pending[count_++] = event;
    }
private:
    void flush() noexcept {
        try {
            std::string output;
            output.reserve(buffers_.front().size() * 150);
            for (;;) {
                size_t batch = 0;
                size_t count = 0, dropped = 0;
                bool stopping = false;
                {
                    std::unique_lock lock(mutex_);
                    wake_.wait_for(lock, std::chrono::milliseconds(40), [this] { return stopping_; });
                    if (!count_ && !dropped_ && !stopping_) continue;
                    batch = pending_;
                    pending_ = 1 - pending_;
                    count = std::exchange(count_, 0);
                    dropped = std::exchange(dropped_, 0);
                    stopping = stopping_;
                }
                output.clear();
                for (size_t i = 0; i < count; ++i) {
                    output += buffers_[batch][i].name.data();
                    output += ' ';
                    output += std::to_string(buffers_[batch][i].ticks);
                    output += '\n';
                }
                if (dropped) output += "dropped " + std::to_string(dropped) + "\n";
                if (!output.empty()) {
                    DWORD written = 0;
                    if (!WriteFile(file_, output.data(), static_cast<DWORD>(output.size()), &written, nullptr) ||
                        written != output.size()) return;
                }
                if (stopping) return;
            }
        } catch (...) {}
    }
    HANDLE file_ = INVALID_HANDLE_VALUE;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::array<std::array<Event, 128>, 2> buffers_{};
    size_t pending_ = 0;
    std::thread worker_;
    size_t count_ = 0, dropped_ = 0;
    bool stopping_ = false;
};
}

bool benchmarkEnabled() noexcept {
    try { return !benchmarkPath().empty(); }
    catch (...) { return false; }
}

bool benchmarkStagesEnabled() noexcept {
    try {
        static const bool enabled = benchmarkEnabled() && environment(L"STILL_BENCH_STAGES") == L"1";
        return enabled;
    } catch (...) { return false; }
}

LONGLONG benchmarkTick() noexcept {
    LARGE_INTEGER time{};
    QueryPerformanceCounter(&time);
    return time.QuadPart;
}

void benchmarkEvent(const wchar_t* name) noexcept {
    try {
        static auto log = []() -> std::unique_ptr<BenchmarkLog> {
            const auto& path = benchmarkPath();
            return path.empty() ? nullptr : std::make_unique<BenchmarkLog>(path);
        }();
        if (log) log->record(name);
    } catch (...) {}
}

std::optional<unsigned> SessionBenchmark::reportReady(std::string_view bytes, bool trace) {
    if (!benchmarkEnabled() || stressFinished_) return {};
    constexpr std::string_view ready = "STILL:[READY]";
    constexpr std::string_view start = "STILL:[STRESS-BEGIN]";
    constexpr std::string_view end = "STILL:[STRESS-END]";
    const auto retained = benchmarkTail_.size();
    benchmarkTail_.append(bytes);
    if (!readyReported_ && benchmarkTail_.find(ready) != std::string::npos) {
        readyReported_ = true;
        benchmarkEvent(L"shell-ready");
    }
    if (!stressStarted_ && benchmarkTail_.find(start) != std::string::npos) {
        stressStarted_ = true;
        benchmarkStress_ = true;
        benchmarkEvent(L"stress-begin");
    }
    if (stressStarted_ && benchmarkTail_.find(end) != std::string::npos) {
        stressFinished_ = true;
        benchmarkStress_ = false;
        benchmarkEvent(L"stress-end");
    }
    std::optional<unsigned> update;
    if (trace && benchmarkStress_) {
        constexpr std::string_view prefix = "STILL-FRAME-";
        constexpr size_t digits = 4;
        constexpr size_t overlap = prefix.size() + digits - 1;
        const auto first = retained > overlap ? retained - overlap : 0;
        const auto marker = benchmarkTail_.find(prefix, first);
        if (marker != std::string::npos && marker + prefix.size() + digits <= benchmarkTail_.size()) {
            const auto code = std::string_view(benchmarkTail_).substr(marker + prefix.size(), digits);
            if (std::all_of(code.begin(), code.end(), [](char c) { return c >= '0' && c <= '9'; })) {
                unsigned index = 0;
                for (char c : code) index = index * 10 + static_cast<unsigned>(c - '0');
                update = index;
            }
        }
    }
    if (benchmarkTail_.size() > start.size())
        benchmarkTail_.erase(0, benchmarkTail_.size() - start.size());
    return update;
}
