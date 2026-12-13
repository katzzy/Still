#include "window.h"
#include "diagnostics.h"
#include "terminal_runtime.h"

#include <shellapi.h>

using namespace still;

namespace {
std::optional<std::wstring> availableShellPath(Shell shell, const Config& config) {
    auto path = shellPath(shell, config);
    if (!isWindowsExecutable(path)) return std::nullopt;
    return path;
}

constexpr wchar_t Usage[] =
    L"Still.exe [--working-directory <folder>] [--shell <name> | --profile <name>]\r\n"
    L"Still.exe --help\r\n\r\n"
    L"Shells: bash, cmd, powershell, pwsh.\r\n"
    L"Profiles include detected Codex CLI and Claude Code installations and [profile:<name>] sections in config.ini.\r\n"
    L"Launch options apply to the first tab.";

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
    MessageBoxW(nullptr, message.c_str(), L"Still Terminal", MB_OK | (error ? MB_ICONERROR : MB_ICONINFORMATION));
}

std::wstring resolveLaunchTarget(LaunchOptions& options, const Config& config) {
    if (options.shell) {
        options.executable = availableShellPath(*options.shell, config);
        if (!options.executable && *options.shell == Shell::PowerShell7)
            if (auto alias = powerShell7Alias(); !alias.empty()) options.executable = std::move(alias);
        if (!options.executable) return std::wstring(L"Shell is unavailable: ") + shellName(*options.shell);
    }
    if (options.profile.empty()) return {};
    auto profile = resolveLaunchProfile(config, options.profile);
    if (!profile) return L"Unknown launch profile: " + options.profile;
    auto executable = profileExecutable(*profile);
    if (!isProfileExecutable(executable))
        return L"Executable is unavailable or invalid for launch profile: " + profile->name;
    if (options.directory.empty() && !profile->directory.empty() && !directoryExists(profile->directory))
        return L"Starting folder is unavailable for launch profile: " + profile->directory;
    options.executable = std::move(executable);
    options.resolvedProfile = std::move(profile);
    return {};
}
}

int WINAPI wWinMain(_In_ HINSTANCE module, _In_opt_ HINSTANCE, _In_ PWSTR arguments, _In_ int) try {
    const std::wstring_view command(arguments);
    if (command == L"--installer-detect-shells") {
        const auto config = readConfig();
        // The installer uses the low bits for BuiltinShells and 0x100 to recognize a valid result.
        int result = 0x100;
        for (size_t i = 0; i < std::size(BuiltinShells); ++i)
            if (availableShellPath(BuiltinShells[i], config)) result |= 1 << i;
        return result;
    }
    constexpr std::wstring_view setDefault = L"--installer-default-shell ";
    if (command.starts_with(setDefault)) {
        const auto shell = parseShell(command.substr(setDefault.size()));
        return shell && availableShellPath(*shell, readConfig()) && saveDefaultShell(*shell) ? 0 : 1;
    }
    constexpr std::wstring_view setPreference = L"--installer-preference ";
    if (command.starts_with(setPreference)) {
        // Only the key is delimited. Everything after it is the value, including spaces in folder paths.
        const auto setting = command.substr(setPreference.size());
        const auto split = setting.find(L' ');
        return split != setting.npos &&
               saveInstallerPreference(setting.substr(0, split), std::wstring(setting.substr(split + 1))) ? 0 : 1;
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
    auto config = readConfig();
    error = resolveLaunchTarget(*options, config);
    if (!error.empty()) {
        showCommandLineMessage(error, true);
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
    struct WindowApartment {
        const HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        ~WindowApartment() { if (SUCCEEDED(result)) CoUninitialize(); }
    } apartment;
    if (FAILED(apartment.result))
        diagnose(DiagnosticOperation::Startup, DiagnosticDomain::HResult, static_cast<uint32_t>(apartment.result), 0,
                 L"Could not initialize COM on the window thread.");
    if (!registerWindowClass(module)) return 1;
#ifdef STILL_WINDOW_TESTS
    return runWindowTests(simulateTimeout, graphicsOnly, configReload);
#else
    return runWindowApplication(std::move(*options), std::move(config));
#endif
} catch (...) {
    diagnoseException(DiagnosticOperation::Startup);
    MessageBoxW(nullptr, L"Still Terminal encountered an unexpected error during startup or message dispatch.",
                L"Still Terminal", MB_OK | MB_ICONERROR);
    return 1;
}
