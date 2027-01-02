#include "window.h"
#include "windows_shell.h"
#ifdef STILL_WINDOW_TESTS
#include "updates.h"
#include <cstdio>
namespace still {
#include "update_selection.inl"
}
#endif
#include "diagnostics.h"
#include "inline_media.h"
#include "terminal_runtime.h"

#include <shellapi.h>

using namespace still;

namespace {
constexpr wchar_t Usage[] =
    L"Still.exe [--working-directory <folder>] [--shell <name> | --profile <name>] [--size <columns,rows>]\r\n"
    L"Still.exe --help\r\n\r\n"
    L"Shells: bash, cmd, powershell, pwsh.\r\n"
    L"Profiles include built-in shells, detected Codex CLI and Claude Code installations and [profiles.<name>] sections in config.toml.\r\n"
    L"--size opens the window with the requested terminal grid, within the display's size limits.";

void showCommandLineMessage(const std::wstring& message, bool error) {
    const auto line = message + L"\r\n";
    const DWORD stream = error ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE;
    const auto write = [&] {
        const auto output = GetStdHandle(stream);
        DWORD mode{}, written{};
        if (!output || output == INVALID_HANDLE_VALUE) return false;
        if (GetConsoleMode(output, &mode))
            return WriteConsoleW(output, line.data(), static_cast<DWORD>(line.size()), &written, nullptr) != FALSE;
        const auto utf8 = narrow(line);
        return WriteFile(output, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr) != FALSE;
    };
    if (write() || (AttachConsole(ATTACH_PARENT_PROCESS) && write())) return;
    showNotice(nullptr, L"Still Terminal", message.c_str());
}

std::wstring resolveLaunchTarget(LaunchOptions& options, const Config& config) {
    if (options.shell) {
        options.executable = availableShellPath(*options.shell, config, true);
        if (!options.executable) return std::wstring(L"Shell is unavailable: ") + shellName(*options.shell);
    }
    if (options.profile.empty()) return {};
    auto profile = resolveLaunchProfile(config, options.profile);
    if (!profile) return L"Unknown launch profile: " + options.profile;
    auto executable = launchExecutable(*profile, config);
    if (executable.empty() || (!profile->shell && !isProfileExecutable(executable)))
        return L"Executable is unavailable or invalid for launch profile: " + profile->name;
    if (options.directory.empty() && !profile->directory.empty() && !directoryExists(profile->directory))
        return L"Starting folder is unavailable for launch profile: " + profile->directory;
    options.executable = std::move(executable);
    options.resolvedProfile = std::move(profile);
    return {};
}
}

int WINAPI wWinMain(_In_ HINSTANCE module, _In_opt_ HINSTANCE, _In_ PWSTR arguments, _In_ int) try {
    OSVERSIONINFOEXW minimum{};
    minimum.dwOSVersionInfoSize = sizeof(minimum);
    minimum.dwBuildNumber = 26100;
    if (!VerifyVersionInfoW(&minimum, VER_BUILDNUMBER,
                            VerSetConditionMask(0, VER_BUILDNUMBER, VER_GREATER_EQUAL))) {
        MessageBoxW(nullptr, L"Still Terminal requires Windows 11 24H2 (build 26100) or later.",
                    L"Still Terminal", MB_OK | MB_ICONERROR);
        return ERROR_OLD_WIN_VERSION;
    }
    const std::wstring_view command(arguments);
    if (command == L"--installer-remove-tasks") {
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 1;
        initializeShellIdentity();
        const bool removed = removeJumpTasks();
        CoUninitialize();
        return removed ? 0 : 1;
    }
    if (command == L"--history-picker") return runHistoryPicker();
    if (command.starts_with(ImageWorkerArgument)) return runImageWorker(command.substr(ImageWorkerArgument.size()));
    if (command == L"--installer-detect-shells") {
        const auto config = readInstallerShellConfig();
        // The installer uses the low bits for BuiltinShells and 0x100 to recognize a valid result.
        int result = 0x100;
        for (size_t i = 0; i < std::size(BuiltinShells); ++i)
            if (availableShellPath(BuiltinShells[i], config, true)) result |= 1 << i;
        return result;
    }
    constexpr std::wstring_view setPreferences = L"--installer-preferences ";
    if (command.starts_with(setPreferences)) {
        auto directory = command.substr(setPreferences.size());
        std::wstring_view fields[3];
        for (auto& field : fields) {
            const auto split = directory.find(L' ');
            if (split == directory.npos) return 1;
            field = directory.substr(0, split);
            directory.remove_prefix(split + 1);
        }
        // The remaining argument is the directory verbatim, including spaces and trailing backslashes.
        return saveInstallerPreferences(fields[0], fields[1], fields[2], directory) ? 0 : 1;
    }
    if (std::wstring_view(arguments) == L"--check-dependencies") return checkVt() && checkConpty() ? 0 : 1;
    if (std::wstring_view(arguments) == L"--dependency-report") {
        const bool vt = checkVt(), conpty = checkConpty();
        const auto report = narrow(diagnosticSummary());
        DWORD written = 0;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), report.data(), static_cast<DWORD>(report.size()), &written, nullptr);
        return vt && conpty ? 0 : 1;
    }
    std::wstring error;
#ifdef STILL_WINDOW_TESTS
    const bool simulateTimeout = std::wstring_view(arguments) == L"--shutdown-timeout";
    const bool graphicsOnly = std::wstring_view(arguments) == L"--graphics-window";
    const bool configReload = command == L"--config-reload";
    auto options = simulateTimeout || graphicsOnly || configReload ? std::optional<LaunchOptions>(std::in_place)
                                                   : parseLaunchOptions(GetCommandLineW(), error);
#else
    auto options = parseLaunchOptions(GetCommandLineW(), error);
#endif
    if (!options) {
        showCommandLineMessage(error + L"\r\n\r\n" + Usage, true);
        return 2;
    }
    if (options->help) {
        showCommandLineMessage(Usage, false);
        return 0;
    }
    if (benchmarkEnabled()) benchmarkEvent(L"entry");
    if (!checkVt()) {
        const auto report = L"Restore ghostty-vt.dll from the Still Terminal package.\r\n\r\n" + diagnosticSummary();
        showNotice(nullptr, L"Still Terminal", report.c_str());
        return 1;
    }
    std::wstring configError;
    auto config = readStartupConfig(configError);
    error = resolveLaunchTarget(*options, config);
    if (!error.empty()) {
        if (!configError.empty()) error += L"\r\n\r\n" + configError;
        showCommandLineMessage(error, true);
        return 2;
    }
    if (!checkConpty()) {
        const auto report = L"Restore conpty.dll and OpenConsole.exe from the Still Terminal package.\r\n\r\n" + diagnosticSummary();
        showNotice(nullptr, L"Still Terminal", report.c_str());
        return 1;
    }
    struct WindowApartment {
        const HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        ~WindowApartment() { if (SUCCEEDED(result)) CoUninitialize(); }
    } apartment;
    if (FAILED(apartment.result))
        diagnose(DiagnosticOperation::Startup, DiagnosticDomain::HResult, static_cast<uint32_t>(apartment.result), 0,
                 L"Could not initialize COM on the window thread.");
    if (SUCCEEDED(apartment.result)) initializeShellIdentity();
    if (!registerWindowClass(module)) return 1;
#ifdef STILL_WINDOW_TESTS
    if (!simulateTimeout && !graphicsOnly && !configReload && !testUpdateReleaseSelection()) return 1;
    if (graphicsOnly && !testWindowsShell()) {
        std::fputs("Jump task arguments and literal notification content failed.\n", stderr);
        return 1;
    }
    return runWindowTests(simulateTimeout, graphicsOnly, configReload);
#else
    Application application;
    return application.run(std::move(*options), std::move(config), configError);
#endif
} catch (...) {
    diagnoseException(DiagnosticOperation::Startup);
    constexpr auto message = L"Still Terminal encountered an unexpected error during startup or message dispatch.";
    try {
        showNotice(nullptr, L"Still Terminal", message);
    } catch (...) {
        OutputDebugStringW(message);
    }
    return 1;
}
