#pragma once

#include <windows.h>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

enum class ShortcutStyle { Mac, Windows, Tui };
enum class Shell { Bash, Cmd, PowerShell };

using Settings = std::vector<std::pair<std::wstring, std::wstring>>;

struct LaunchProfile {
    std::wstring name;
    std::wstring executable;
    std::wstring arguments;
    std::wstring directory;
    Settings environment;
    bool clipboardWrite = false;
    bool shiftEnterAsCtrlJ = false;
};

struct Config {
    Shell shell = Shell::PowerShell;
    std::wstring bash;
    std::wstring directory;
    std::wstring font = L"Consolas";
    float points = 12;
    int padding = 12;
    size_t scrollback = 16 * 1024 * 1024;
    uint32_t background = 0x15171b;
    uint32_t foreground = 0xe2e4e9;
    ShortcutStyle shortcutStyle = ShortcutStyle::Mac;
    Settings shortcuts;
    std::vector<LaunchProfile> profiles;
    std::wstring defaultProfile;
    bool bell = true;
    bool scrollOnInput = true;
};

std::wstring widen(std::string_view text);
std::string narrow(std::wstring_view text);
std::wstring environment(const wchar_t* key);
bool directoryExists(const std::wstring& path);
std::wstring configPath();
bool ensureConfigFile(const std::wstring& path);
Config readConfig();
bool saveBashPath(const std::wstring& path);
bool isWindowsExecutable(const std::wstring& path);
const wchar_t* shellName(Shell shell);
std::wstring shellPath(Shell shell, const Config& config);
std::wstring localDirectory(std::string_view reported);
std::optional<std::wstring> launchDirectory(const wchar_t* commandLine);
std::wstring profileExecutable(const LaunchProfile& profile);
std::vector<wchar_t> shellEnvironment(Shell shell, const LaunchProfile* profile = nullptr);
