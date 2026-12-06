#include "window.h"
#include "diagnostics.h"

#include <shellapi.h>

using namespace still;

namespace {
bool installerShellAvailable(Shell shell, const Config& config) {
    const auto path = shellPath(shell, config);
    return shell == Shell::PowerShell7 ? !path.empty() : isWindowsExecutable(path);
}
}

int WINAPI wWinMain(_In_ HINSTANCE module, _In_opt_ HINSTANCE, _In_ PWSTR arguments, _In_ int) try {
    const std::wstring_view command(arguments);
    if (command == L"--installer-detect-shells") {
        const auto config = readConfig();
        // The installer uses the low bits for BuiltinShells and 0x100 to recognize a valid result.
        int result = 0x100;
        for (size_t i = 0; i < std::size(BuiltinShells); ++i)
            if (installerShellAvailable(BuiltinShells[i], config)) result |= 1 << i;
        return result;
    }
    constexpr std::wstring_view setDefault = L"--installer-default-shell ";
    if (command.starts_with(setDefault)) {
        const auto shell = parseShell(command.substr(setDefault.size()));
        return shell && installerShellAvailable(*shell, readConfig()) && saveDefaultShell(*shell) ? 0 : 1;
    }
    if (std::wstring_view(arguments) == L"--check-dependencies") return checkVt() && checkConpty() ? 0 : 1;
    if (std::wstring_view(arguments) == L"--dependency-report") {
        const bool vt = checkVt(), conpty = checkConpty();
        const auto report = narrow(diagnosticSummary());
        DWORD written = 0;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), report.data(), static_cast<DWORD>(report.size()), &written, nullptr);
        return vt && conpty ? 0 : 1;
    }
    if (benchmarkEnabled()) benchmarkEvent(L"entry");
#ifdef STILL_WINDOW_TESTS
    const bool simulateTimeout = std::wstring_view(arguments) == L"--shutdown-timeout";
    auto directory = simulateTimeout ? std::optional<std::wstring>(std::in_place)
                                     : launchDirectory(GetCommandLineW());
#else
    auto directory = launchDirectory(GetCommandLineW());
#endif
    if (!directory) {
        MessageBoxW(nullptr, L"Specify an existing folder with Still.exe --working-directory \"folder\".",
                    L"Still Terminal", MB_OK | MB_ICONERROR);
        return 2;
    }
    if (!checkVt()) {
        const auto report = L"Restore ghostty-vt.dll from the Still Terminal package.\r\n\r\n" + diagnosticSummary();
        MessageBoxW(nullptr, report.c_str(),
                    L"Still Terminal", MB_OK | MB_ICONERROR);
        return 1;
    }
    if (!checkConpty()) {
        const auto report = L"Restore conpty.dll and OpenConsole.exe from the Still Terminal package.\r\n\r\n" + diagnosticSummary();
        MessageBoxW(nullptr, report.c_str(),
                    L"Still Terminal", MB_OK | MB_ICONERROR);
        return 1;
    }
    if (!registerWindowClass(module)) return 1;
#ifdef STILL_WINDOW_TESTS
    return runWindowTests(simulateTimeout);
#else
    return runWindowApplication(std::move(*directory));
#endif
} catch (...) {
    diagnoseException(DiagnosticOperation::Startup);
    MessageBoxW(nullptr, L"Still Terminal encountered an unexpected error during startup or message dispatch.",
                L"Still Terminal", MB_OK | MB_ICONERROR);
    return 1;
}
