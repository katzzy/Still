#pragma once

#include <windows.h>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct Config {
    std::wstring bash;
    std::wstring directory;
    std::wstring font = L"Consolas";
    float points = 12;
    int padding = 12;
    size_t scrollback = 16 * 1024 * 1024;
    uint32_t background = 0x15171b;
    uint32_t foreground = 0xe2e4e9;
};

std::wstring widen(std::string_view text);
std::string narrow(std::wstring_view text);
std::wstring environment(const wchar_t* key);
bool directoryExists(const std::wstring& path);
std::wstring configPath();
Config readConfig();
bool saveBashPath(const std::wstring& path);
std::wstring findBash(const Config& config);
std::wstring localDirectory(std::string_view reported);
std::optional<std::wstring> launchDirectory(const wchar_t* commandLine);
std::vector<wchar_t> bashEnvironment();
