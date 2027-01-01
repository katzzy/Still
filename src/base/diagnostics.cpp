#include "diagnostics.h"

#include <array>
#include <cwchar>
#include <new>
#include <system_error>

namespace {
struct Event {
    DiagnosticOperation operation{};
    DiagnosticDomain domain{};
    uint32_t code = 0;
    UINT_PTR session = 0;
    size_t occurrences = 0;
    wchar_t detail[160]{};
};
constexpr const wchar_t* Operations[]{
    L"libghostty-vt.dll", L"conpty.dll", L"OpenConsole.exe", L"Create console pipes", L"Create pseudoconsole",
    L"Start shell process", L"Session worker", L"Read console output", L"Write console input", L"Wait for child",
    L"Resize console", L"Update render snapshot", L"Create graphics device", L"Resize swap chain", L"Draw frame",
    L"Present frame", L"Dispatch window message", L"Handle keyboard message", L"Start Still", L"Select terminal font",
    L"Initialize glyph atlas", L"Close terminal session", L"Decode inline media", L"Open terminal session",
};
constexpr const wchar_t* Domains[]{L"Win32", L"HRESULT", L"Ghostty", L"Integrity", L"Version", L"Exception"};
static_assert(std::size(Operations) == static_cast<size_t>(DiagnosticOperation::SessionCapacity) + 1);
static_assert(std::size(Domains) == static_cast<size_t>(DiagnosticDomain::Exception) + 1);

SRWLOCK lock = SRWLOCK_INIT;
std::array<Event, 32> recent{};
size_t next = 0, used = 0;
}

void diagnose(DiagnosticOperation operation, DiagnosticDomain domain, uint32_t code, UINT_PTR session,
              std::wstring_view detail) noexcept {
    AcquireSRWLockExclusive(&lock);
    auto& last = recent[(next + recent.size() - 1) % recent.size()];
    detail = detail.substr(0, std::size(last.detail) - 1);
    if (used && last.operation == operation && last.domain == domain && last.code == code && last.session == session &&
        detail == last.detail) {
        ++last.occurrences;
    } else {
        recent[next] = {operation, domain, code, session, 1};
        if (!detail.empty()) detail.copy(recent[next].detail, detail.size());
        next = (next + 1) % recent.size();
        if (used < recent.size()) ++used;
    }
    ReleaseSRWLockExclusive(&lock);
}

void diagnoseException(DiagnosticOperation operation, UINT_PTR session) noexcept {
    // Called inside a catch handler. Exception messages can include local paths and command arguments.
    try {
        throw;
    } catch (const std::bad_alloc&) {
        diagnose(operation, DiagnosticDomain::Win32, ERROR_NOT_ENOUGH_MEMORY, session);
    } catch (const std::system_error& error) {
        diagnose(operation, error.code().category() == std::system_category() ? DiagnosticDomain::Win32 :
                 DiagnosticDomain::Exception, static_cast<uint32_t>(error.code().value()), session);
    } catch (...) {
        diagnose(operation, DiagnosticDomain::Exception, 0, session);
    }
}

std::wstring diagnosticSummary() {
    std::array<Event, recent.size()> snapshot;
    size_t count = 0;
    AcquireSRWLockShared(&lock);
    count = used;
    for (size_t i = 0; i < count; ++i) snapshot[i] = recent[(next + recent.size() - count + i) % recent.size()];
    ReleaseSRWLockShared(&lock);

    std::wstring result = L"Still Terminal " STILL_VERSION L"\r\nlibghostty-vt " GHOSTTY_EXPECTED_VERSION
                          L"\r\nConPTY " CONPTY_EXPECTED_VERSION L"\r\n\r\n";
    if (!count) result += L"No errors recorded.\r\n";
    for (size_t i = 0; i < count; ++i) {
        const auto& event = snapshot[i];
        wchar_t code[16]{};
        swprintf_s(code, L"0x%08X", event.code);
        result += std::wstring(Operations[static_cast<size_t>(event.operation)]) + L" [" +
                  Domains[static_cast<size_t>(event.domain)] + L" " + code + L"]";
        if (event.session) result += L" session " + std::to_wstring(event.session);
        if (*event.detail) result += L" " + std::wstring(event.detail);
        if (event.occurrences > 1) result += L" (" + std::to_wstring(event.occurrences) + L" occurrences)";
        result += L"\r\n";
    }
    return result;
}
