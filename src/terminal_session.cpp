#include "terminal.h"
#include "win32_resource.h"
#include "diagnostics.h"

#include <algorithm>

using still::Win32Handle;

void Terminal::start() {
    if (ready_ && !readOnly()) runtime_.start({config_, shell_, profile(), executable_, initialDirectory_});
}

void Terminal::stop() {
    runtime_.stop();
}

void Terminal::started() {
    {
        std::lock_guard lock(core_.mutex());
        std::lock_guard statusLock(statusMutex_);
        status_.clear();
    }
    notify();
    core_.startCompression(config_.scrollbackCompression);
}

void Terminal::endOutput() {
    std::lock_guard lock(core_.mutex());
    core_.endOutput();
    runtime_.markFinished();
}

void Terminal::compress() {
    std::unique_lock lock(core_.mutex(), std::try_to_lock);
    if (lock && !runtime_.stopping() && !frames_.blocked()) core_.compress();
}

std::pair<TerminalSize, uint64_t> Terminal::requestedGrid() {
    std::lock_guard lock(core_.mutex());
    return {desiredSize_, resizeGeneration_};
}

void Terminal::receive(const uint8_t* bytes, DWORD count, bool trace) {
    const auto received = trace ? benchmarkTick() : 0;
    const auto update = benchmark_.reportReady({reinterpret_cast<const char*>(bytes), count}, trace);
    for (DWORD offset = 0; offset < count; offset += 4096)
        consumeOutput(bytes + offset, std::min<DWORD>(4096, count - offset));
    if (update) {
        const auto parsed = benchmarkTick();
        wchar_t event[128];
        swprintf_s(event, L"workload-output-%u-%lld-%lld", *update, received, parsed);
        benchmarkEvent(event);
    }
    if (updates_.onOutput()) notify();
}

HANDLE Terminal::updateFallbackEvent() noexcept {
    static const Win32Handle event(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    return event.get();
}

void Terminal::notify() noexcept {
    if (!updates_.begin()) return;
#ifdef STILL_WINDOW_TESTS
    if (runtime_.finished() && failFinalNotification_) {
        SetLastError(ERROR_NOT_ENOUGH_QUOTA);
    } else
#endif
    if (PostMessageW(window_, SessionUpdate, id_, 0)) return;
    const auto error = GetLastError();
    if (!IsWindow(window_)) {
        updates_.acknowledge();
        return;
    }
    updates_.fallback();
    if (const auto event = updateFallbackEvent()) SetEvent(event);
    diagnose(DiagnosticOperation::WindowMessage, DiagnosticDomain::Win32, error, id_,
             L"Could not post a session update. Queued for fallback dispatch.");
}

void Terminal::wakeScrollbackCompressionLocked() {
    if (config_.scrollbackCompression && !runtime_.finished() && core_.scheduleCompression()) runtime_.wake();
}

void Terminal::resize(uint16_t columns, uint16_t rows, uint32_t width, uint32_t height) {
    if (!ready_ || runtime_.stopping() || (runtime_.finished() && !readOnly()) || !columns || !rows || !width || !height) return;
    std::lock_guard lock(core_.mutex());
    const Size next{columns, rows, width, height};
    if (readOnly()) {
        desiredSize_ = next;
        if (!snapshotLoading()) core_.resize(next);
        return;
    }
    if (desiredSize_ == next && !runtime_.resizeFailed()) return;
    desiredSize_ = next;
    ++resizeGeneration_;
    runtime_.wake();
}

bool Terminal::resizeGrid(Size size) {
    std::lock_guard lock(core_.mutex());
    if (core_.size() == size) return true;
    if (!core_.resize(size)) return false;
    wakeScrollbackCompressionLocked();
    return true;
}
