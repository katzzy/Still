#pragma once

#include <windows.h>
#include <atomic>
#include <optional>
#include <string>
#include <string_view>

bool benchmarkEnabled() noexcept;
bool benchmarkStagesEnabled() noexcept;
LONGLONG benchmarkTick() noexcept;
void benchmarkEvent(const wchar_t* name) noexcept;

class SessionBenchmark {
public:
    std::optional<unsigned> reportReady(std::string_view bytes, bool trace);
    bool stress() const { return benchmarkStress_; }

private:
    bool readyReported_ = false, stressStarted_ = false, stressFinished_ = false;
    std::atomic_bool benchmarkStress_{false};
    std::string benchmarkTail_;
};
