#include "config.h"
#include "setting_limits.h"
#include "resources.h"
#include <stdexcept>

#include <memory>

#include <shellapi.h>
#include <shlwapi.h>
#include <algorithm>
#include <cerrno>
#include <cwchar>
#include <filesystem>
#include <map>

std::wstring environment(const wchar_t* key) {
    DWORD size = GetEnvironmentVariableW(key, nullptr, 0);
    if (!size) return {};
    std::wstring result(size, L'\0');
    DWORD written = GetEnvironmentVariableW(key, result.data(), size);
    if (written >= size) return {};
    result.resize(written);
    return result;
}

bool directoryExists(const std::wstring& path) {
    DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring configFilePath(const std::wstring& path) {
    if (path.size() < 220 || path.starts_with(L"\\\\?\\") || path.starts_with(L"\\\\.\\")) return path;
    const auto normalized = std::filesystem::path(path).lexically_normal().make_preferred().wstring();
    if (normalized.starts_with(L"\\\\")) return L"\\\\?\\UNC\\" + normalized.substr(2);
    if (normalized.size() >= 3 && normalized[1] == L':' && normalized[2] == L'\\')
        return L"\\\\?\\" + normalized;
    return normalized;
}

namespace {
long number(const std::wstring& value, long fallback, long minimum, long maximum) {
    wchar_t* end = nullptr;
    errno = 0;
    const auto parsed = std::wcstol(value.c_str(), &end, 10);
    if (end == value.c_str() || *end || errno == ERANGE) return fallback;
    return std::clamp(parsed, minimum, maximum);
}

std::wstring expand(const std::wstring& text) {
    DWORD size = ExpandEnvironmentStringsW(text.c_str(), nullptr, 0);
    if (!size) return text;
    std::wstring result(size, L'\0');
    if (ExpandEnvironmentStringsW(text.c_str(), result.data(), size) != size) return text;
    result.pop_back();
    return result;
}

bool fileExists(const std::wstring& path) {
    DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}


}

namespace {
// Slots are the stable installer bit positions. Only trusted embedded files
// can select integration behavior or supply a system executable name.
struct ShellEntry {
    std::wstring id, executable;
    LaunchProfile profile;
};

const ShellEntry& shellEntry(Shell shell) {
    static const auto entries = [] {
        std::array<ShellEntry, std::size(BuiltinShells)> table{};
        const auto sources = still::loadResources(L"shell", {});
        for (const auto& item : sources.entries) {
            const auto slot = item.get(L"shell", L"slot");
            const auto path = item.get(L"shell", L"executable");
            if (slot.size() != 1 || slot.front() < L'0' || slot.front() > L'9' ||
                path.empty() || path.find_first_of(L":/\\") != path.npos)
                throw std::logic_error("Invalid embedded shell profile");
            const auto index = static_cast<size_t>(slot.front() - L'0');
            auto& entry = table.at(index);
            if (!entry.id.empty()) throw std::logic_error("Duplicate shell slot");
            entry.id = item.id;
            entry.executable = path;
            entry.profile.name = item.name;
            entry.profile.executable = L"shell:" + item.id;
            entry.profile.shell = BuiltinShells[index];
            entry.profile.arguments = item.get(L"shell", L"arguments");
        }
        for (const auto& entry : table)
            if (entry.id.empty()) throw std::logic_error("Missing embedded shell profile");
        return table;
    }();
    return entries.at(static_cast<size_t>(shell));
}
}

const LaunchProfile& shellProfile(Shell shell) { return shellEntry(shell).profile; }
const wchar_t* shellKey(Shell shell) { return shellEntry(shell).id.c_str(); }
const wchar_t* shellName(Shell shell) { return shellProfile(shell).name.c_str(); }
const wchar_t* shellExecutableName(Shell shell) { return shellEntry(shell).executable.c_str(); }

std::wstring widen(std::string_view text) {
    if (text.empty()) return {};
    int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring result(length, 0);
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), length);
    return result;
}

std::string narrow(std::wstring_view text) {
    if (text.empty()) return {};
    int length = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                    nullptr, 0, nullptr, nullptr);
    std::string result(length, 0);
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        result.data(), length, nullptr, nullptr);
    return result;
}

ConfigPaths configPaths() {
    auto base = environment(L"LOCALAPPDATA");
    if (base.empty()) base = environment(L"USERPROFILE");
    return {std::filesystem::path(base) / L"Still"};
}

namespace {
std::wstring settingValue(const Settings& settings, const wchar_t* key, const wchar_t* fallback = L"") {
    for (const auto& [name, value] : settings)
        if (_wcsicmp(name.c_str(), key) == 0) return value;
    return fallback;
}
}

std::optional<std::wstring> Config::resourceWarning() const {
    for (const auto* errors : {&themes->errors, &keymaps->errors, &fonts->errors})
        if (!errors->empty()) return errors->front();
    return std::nullopt;
}

ConfigDiff::ConfigDiff(const Config& previous, const Config& next)
    : family(previous.font != next.font || previous.fontFallback != next.fontFallback ||
             previous.fonts->files != next.fonts->files),
      typography(family || previous.fontLigatures != next.fontLigatures || previous.points != next.points),
      colors(static_cast<const ThemeColors&>(previous) != static_cast<const ThemeColors&>(next)),
      layout(previous.padding != next.padding),
      keys(previous.shortcutStyle != next.shortcutStyle || previous.shortcuts != next.shortcuts) {}

void applyAppearance(Config& config, const Settings& values) {
    applyTheme(config, values);
    const auto* profile = config.fonts->find(settingValue(values, L"font-profile", L"default"));
    if (!profile) profile = config.fonts->find(L"default");
    config.fontProfile = profile->key;
    config.font = profile->family;
    config.fontFallback = profile->fallback;
    config.points = static_cast<float>(profile->size);
    if (auto font = settingValue(values, L"font"); !font.empty()) config.font = std::move(font);
    config.fontLigatures = _wcsicmp(settingValue(values, L"font-ligatures", profile->ligatures ? L"on" : L"off").c_str(), L"off") != 0;
    config.points = static_cast<float>(number(settingValue(values, L"font-size"), static_cast<long>(config.points),
                                              MinFontPoints, MaxFontPoints));
    config.padding = static_cast<int>(number(settingValue(values, L"padding"), config.padding, 0, 40));
}

static bool validAnswerback(std::wstring_view value) {
    return value.size() <= 128 && std::ranges::all_of(value, [](wchar_t ch) { return ch >= 32 && ch <= 126; });
}

std::optional<Config> parseConfig(const ConfigDocument& document, std::wstring& error, bool strict,
                                  const std::filesystem::path& root) {
    error.clear();
    Config config;
    config.themes = loadThemes(root);
    config.fonts = loadFonts(root);
    config.keymaps = still::loadKeymaps(root);
    auto sections = document.sections();
    if (!error.empty()) return std::nullopt;
    Settings empty;
    const auto sectionValues = [&](const std::wstring& name) -> Settings& {
        for (auto& [section, values] : sections)
            if (CompareStringOrdinal(section.c_str(), -1, name.c_str(), -1, TRUE) == CSTR_EQUAL) return values;
        return empty;
    };
    const auto& terminal = sectionValues(L"terminal");
    const auto same = [](const std::wstring& a, const wchar_t* b) { return _wcsicmp(a.c_str(), b) == 0; };
    const auto setting = [&](const wchar_t* key, const wchar_t* fallback = L"") {
        return settingValue(terminal, key, fallback);
    };
    const auto clipboardPolicy = [&](const std::wstring& value, bool read) -> std::optional<ClipboardPolicy> {
        if (same(value, L"ask") || (read && same(value, L"on"))) return ClipboardPolicy::Ask;
        if (same(value, L"allow") || same(value, L"on")) return ClipboardPolicy::Allow;
        if (same(value, L"deny") || same(value, L"off")) return ClipboardPolicy::Deny;
        return std::nullopt;
    };
    const auto confirmClose = [&](const std::wstring& value) -> std::optional<ConfirmCloseSurface> {
        if (same(value, L"true")) return ConfirmCloseSurface::Running;
        if (same(value, L"false")) return ConfirmCloseSurface::Never;
        if (same(value, L"always")) return ConfirmCloseSurface::Always;
        return std::nullopt;
    };
    const auto updateChannel = [&](const std::wstring& value) -> std::optional<UpdateChannel> {
        for (const auto channel : {UpdateChannel::Automatic, UpdateChannel::Stable, UpdateChannel::Prerelease})
            if (same(value, updateChannelKey(channel))) return channel;
        return std::nullopt;
    };
    if (strict) {
        for (const auto& [key, value] : terminal) {
            bool valid = true;
            if (const auto* range = settingRange(key.c_str()))
                valid = range->contains(number(value, -1, LONG_MIN, LONG_MAX));
            else if (isThemeColorKey(key)) valid = parseThemeColor(value) != DefaultThemeColor;
            else if (same(key, L"font-profile")) valid = config.fonts->find(value) != nullptr;
            else if (same(key, L"theme")) valid = config.themes->find(value) != nullptr;
            else if (same(key, L"shell")) valid = parseShell(value).has_value();
            else if (same(key, L"shortcut-style")) valid = config.keymaps->find(value) != nullptr;
            else if (same(key, L"confirm-close-surface")) valid = confirmClose(value).has_value();
            else if (same(key, L"tab-title"))
                valid = value == L"auto" || value == L"directory" || value == L"profile" || value == L"application";
            else if (same(key, L"update-channel")) valid = updateChannel(value).has_value();
            else if (same(key, L"answerback")) valid = validAnswerback(value);
            else if (same(key, L"clipboard-read") || same(key, L"clipboard-write"))
                valid = clipboardPolicy(value, same(key, L"clipboard-read")).has_value();
            else if (same(key, L"bell") || same(key, L"scroll-on-input") || same(key, L"font-ligatures") ||
                     same(key, L"kitty-image-previews") || same(key, L"shell-integration") ||
                     same(key, L"shell-integration-cursor") || same(key, L"title-report") ||
                     same(key, L"check-for-updates") || same(key, L"allow-window-resize") ||
                     same(key, L"scrollback-compression"))
                valid = same(value, L"on") || same(value, L"off");
            if (!valid) {
                error = document.find(L"terminal", key)->location() + L"Invalid value for " + key + L".";
                if (same(key, L"theme") || same(key, L"shortcut-style") || same(key, L"font-profile"))
                    error += L" " + config.resourceWarning().value_or(L"Unknown resource " + value);
                return std::nullopt;
            }
        }
    }
    constexpr size_t MiB = 1024 * 1024;
    config.shell = parseShell(setting(L"shell")).value_or(config.shell);
    config.bash = expand(setting(L"bash"));
    config.directory = expand(setting(L"directory", L"%USERPROFILE%"));
    if (!directoryExists(config.directory)) config.directory = environment(L"USERPROFILE");
    if (!directoryExists(config.directory)) config.directory = environment(L"SystemRoot");
    applyAppearance(config, terminal);
    config.scrollback = static_cast<size_t>(number(setting(L"scrollback-mib"),
                                                   static_cast<long>(config.scrollback / MiB), 1, 128)) * MiB;
    config.scrollbackLines = static_cast<size_t>(number(setting(L"scrollback-lines"), 0, 0, 1000000));
    config.scrollbackCompression = same(setting(L"scrollback-compression"), L"on");
    if (const auto* map = config.keymaps->find(setting(L"shortcut-style"))) config.shortcutStyle = *map;
    config.shortcuts = std::move(sectionValues(L"shortcuts"));
    if (strict) {
        still::readBindings(config.shortcuts, &error);
        if (!error.empty()) {
            for (const auto& [key, chord] : config.shortcuts) {
                if (!error.contains(key)) continue;
                error = document.find(L"shortcuts", key)->location() + error;
                break;
            }
            return std::nullopt;
        }
    }
    config.defaultProfile = setting(L"default-profile");
    config.bell = !same(setting(L"bell"), L"off");
    config.longCommandNotifications = !same(setting(L"long-command-notifications"), L"off");
    config.pwshAutoCd = !same(setting(L"pwsh-auto-cd"), L"off");
    config.pwshZoxide = same(setting(L"pwsh-zoxide"), L"on");
    config.automaticUpdateChecks = !same(setting(L"check-for-updates"), L"off");
    config.updateChannel = updateChannel(setting(L"update-channel")).value_or(config.updateChannel);
    config.confirmCloseSurface = confirmClose(setting(L"confirm-close-surface")).value_or(config.confirmCloseSurface);
    config.tabTitle = setting(L"tab-title", L"auto");
    config.scrollOnInput = !same(setting(L"scroll-on-input"), L"off");
    config.kittyImagePreviews = _wcsicmp(setting(L"kitty-image-previews").c_str(), L"off") != 0;
    config.shellIntegration = _wcsicmp(setting(L"shell-integration").c_str(), L"off") != 0;
    config.shellIntegrationCursor = _wcsicmp(setting(L"shell-integration-cursor").c_str(), L"off") != 0;
    config.clipboardRead = clipboardPolicy(setting(L"clipboard-read"), true).value_or(config.clipboardRead);
    config.clipboardWrite = clipboardPolicy(setting(L"clipboard-write"), false).value_or(config.clipboardWrite);
    config.titleReport = same(setting(L"title-report"), L"on");
    config.allowWindowResize = same(setting(L"allow-window-resize"), L"on");
    const auto answerback = setting(L"answerback");
    if (validAnswerback(answerback)) config.answerback = narrow(answerback);

    constexpr std::wstring_view prefix = L"profile:";
    for (const auto& [section, values] : sections) {
        if (config.profiles.size() >= 32) break;
        if (section.size() <= prefix.size() || _wcsnicmp(section.c_str(), prefix.data(), prefix.size()) != 0) continue;
        LaunchProfile profile;
        profile.name = section.substr(prefix.size());
        for (const auto& [key, value] : values) {
            if (_wcsicmp(key.c_str(), L"executable") == 0) profile.executable = expand(value);
            else if (_wcsicmp(key.c_str(), L"arguments") == 0) profile.arguments = value;
            else if (_wcsicmp(key.c_str(), L"directory") == 0) profile.directory = expand(value);
            else if (same(key, L"clipboard-write") || same(key, L"clipboard-read")) {
                const bool reading = same(key, L"clipboard-read");
                const auto policy = clipboardPolicy(value, reading);
                if (strict && !value.empty() && !policy) {
                    error = document.find(section, key)->location() + L"Invalid value for [" + section + L"] " + key + L".";
                    return std::nullopt;
                }
                if (reading) profile.clipboardRead = policy;
                else profile.clipboardWrite = policy;
            }
        }
        if (profile.executable.empty()) continue;
        if (!_wcsnicmp(profile.executable.c_str(), L"shell:", 6)) {
            profile.shell = parseShell(std::wstring_view(profile.executable).substr(6));
            if (!profile.shell) {
                if (!strict) continue;
                error = document.find(section, L"executable")->location() + L"Unknown shell in [" + section + L"] executable.";
                return std::nullopt;
            }
            if (profile.arguments.empty()) profile.arguments = shellProfile(*profile.shell).arguments;
        }
        profile.environment = std::move(sectionValues(L"environment:" + profile.name));
        config.profiles.push_back(std::move(profile));
    }
    return config;
}

SessionConfig readInstallerShellConfig() {
    SessionConfig config;
    std::wstring error;
    const auto document = readConfigDocument(configFilePath(configPath()), error);
    // Setup runs before the terminal dependencies are loaded. Only Git Bash needs a setting.
    if (document) {
        if (const auto bash = document->value(L"terminal", L"bash")) config.bash = expand(*bash);
    }
    return config;
}

std::optional<std::wstring> defaultConfigText() {
    const auto resource = FindResourceW(nullptr, L"STILL_DEFAULT_CONFIG", RT_RCDATA);
    if (!resource) return std::nullopt;
    const auto loaded = LoadResource(nullptr, resource);
    if (!loaded) return std::nullopt;
    const auto bytes = static_cast<const char*>(LockResource(loaded));
    const auto size = SizeofResource(nullptr, resource);
    if (!bytes || !size) return std::nullopt;
    return widen({bytes, size});
}

bool saveBashPath(const std::wstring& path) {
    std::wstring error;
    return saveConfigEdits({{L"terminal", L"bash", {}, path}}, error, ConfigSave::PreserveUnvalidatedSettings);
}

static std::vector<ConfigEdit> defaultShellEdits(Shell shell) {
    return {{L"terminal", L"shell", {}, shellKey(shell)}, {L"terminal", L"default-profile", {}, L""}};
}

bool saveDefaultShell(Shell shell) {
    std::wstring error;
    return saveConfigEdits(defaultShellEdits(shell), error, ConfigSave::PreserveUnvalidatedSettings);
}

bool saveInstallerPreferences(std::wstring_view shell, std::wstring_view shortcuts,
                              std::wstring_view fontSize, std::wstring_view directory) {
    std::vector<ConfigEdit> edits;
    if (shell != L"-") {
        const auto selected = parseShell(shell);
        if (!selected || !availableShellPath(*selected, readInstallerShellConfig(), true)) return false;
        edits = defaultShellEdits(*selected);
    }
    if (shortcuts != L"-") {
        if (!still::loadKeymaps()->find(std::wstring(shortcuts))) return false;
        edits.push_back({L"terminal", L"shortcut-style", {}, std::wstring(shortcuts)});
    }
    if (fontSize != L"-") {
        const auto points = number(std::wstring(fontSize), -1, LONG_MIN, LONG_MAX);
        if (points < MinFontPoints || points > MaxFontPoints) return false;
        edits.push_back({L"terminal", L"font-size", {}, std::to_wstring(points)});
    }
    if (directory != L"-") {
        const std::wstring path(directory);
        if (path != L"%USERPROFILE%" && (path.find_first_of(L"\r\n\"") != path.npos ||
            !std::filesystem::path(path).is_absolute() || !directoryExists(path))) return false;
        edits.push_back({L"terminal", L"directory", {}, path});
    }
    std::wstring error;
    return edits.empty() || saveConfigEdits(edits, error, ConfigSave::PreserveUnvalidatedSettings);
}

bool isWindowsExecutable(const std::wstring& path) {
    if (!fileExists(path)) return false;
    DWORD type{};
    return GetBinaryTypeW(path.c_str(), &type) && (type == SCS_32BIT_BINARY || type == SCS_64BIT_BINARY);
}

bool isAppExecutionAlias(const std::wstring& path) {
    WIN32_FIND_DATAW data{};
    const HANDLE search = FindFirstFileW(path.c_str(), &data);
    if (search == INVALID_HANDLE_VALUE) return false;
    FindClose(search);
    return (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
           data.dwReserved0 == IO_REPARSE_TAG_APPEXECLINK;
}

namespace {
std::vector<std::filesystem::path> pathFolders(bool expandEntries = true) {
    std::vector<std::filesystem::path> folders;
    const auto paths = environment(L"PATH");
    for (size_t start = 0; start < paths.size();) {
        const auto end = paths.find(L';', start);
        auto entry = paths.substr(start, end - start);
        if (expandEntries) entry = expand(entry);
        start = end == paths.npos ? paths.size() : end + 1;
        if (entry.size() > 1 && entry.front() == L'"' && entry.back() == L'"')
            entry = entry.substr(1, entry.size() - 2);
        std::filesystem::path folder(entry);
        if (folder.is_absolute()) folders.push_back(std::move(folder));
    }
    return folders;
}

std::wstring findBash(const SessionConfig& config) {
    if (isWindowsExecutable(config.bash)) return config.bash;
    std::wstring rootBuffer(32768, L'\0');
    for (auto hive : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        for (auto view : {RRF_SUBKEY_WOW6464KEY, RRF_SUBKEY_WOW6432KEY}) {
            DWORD size = static_cast<DWORD>(rootBuffer.size() * sizeof(wchar_t));
            if (RegGetValueW(hive, L"SOFTWARE\\GitForWindows", L"InstallPath",
                             RRF_RT_REG_SZ | view, nullptr, rootBuffer.data(), &size) != ERROR_SUCCESS) continue;
            auto bash = std::wstring(rootBuffer.c_str()) + L"\\bin\\bash.exe";
            if (isWindowsExecutable(bash)) return bash;
        }
    }
    for (auto key : {L"ProgramW6432", L"ProgramFiles", L"ProgramFiles(x86)", L"LOCALAPPDATA"}) {
        auto root = environment(key);
        if (root.empty()) continue;
        auto bash = root + (std::wstring_view(key) == L"LOCALAPPDATA" ? L"\\Programs" : L"") + L"\\Git\\bin\\bash.exe";
        if (isWindowsExecutable(bash)) return bash;
    }
    for (const auto& folder : pathFolders()) {
        if (!fileExists((folder / L"git.exe").wstring())) continue;
        for (const auto& root : {folder, folder.parent_path(), folder.parent_path().parent_path()}) {
            auto bash = (root / L"bin" / L"bash.exe").wstring();
            if (isWindowsExecutable(bash)) return bash;
        }
    }
    return {};
}

bool isPowerShell7(const std::wstring& path) {
    if (!isWindowsExecutable(path)) return false;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), nullptr);
    if (!size) return false;
    std::vector<char> info(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, info.data())) return false;
    void* value = nullptr;
    UINT length = 0;
    return VerQueryValueW(info.data(), L"\\", &value, &length) && length >= sizeof(VS_FIXEDFILEINFO) &&
           HIWORD(static_cast<const VS_FIXEDFILEINFO*>(value)->dwProductVersionMS) == 7;
}

std::wstring registeredExecutable(const wchar_t* executable, bool (*validate)(const std::wstring&)) {
    const auto appPath = std::wstring(L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\") + executable;
    std::vector<wchar_t> registered(32768);
    for (auto hive : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        for (auto view : {RRF_SUBKEY_WOW6464KEY, RRF_SUBKEY_WOW6432KEY}) {
            DWORD size = static_cast<DWORD>(registered.size() * sizeof(wchar_t));
            if (RegGetValueW(hive, appPath.c_str(), nullptr, RRF_RT_REG_SZ | view, nullptr, registered.data(), &size) == ERROR_SUCCESS &&
                std::filesystem::path(registered.data()).is_absolute() && validate(registered.data()))
                return registered.data();
        }
    }
    return {};
}

std::wstring findPowerShell7() {
    if (auto registered = registeredExecutable(L"pwsh.exe", isPowerShell7); !registered.empty()) return registered;
    for (auto key : {L"ProgramW6432", L"ProgramFiles", L"ProgramFiles(x86)", L"LOCALAPPDATA"}) {
        auto root = environment(key);
        if (root.empty()) continue;
        if (std::wstring_view(key) == L"LOCALAPPDATA") root += L"\\Programs";
        auto path = root + L"\\PowerShell\\7\\pwsh.exe";
        if (isPowerShell7(path)) return path;
    }
    for (const auto& folder : pathFolders()) {
        auto path = (folder / L"pwsh.exe").wstring();
        if (isPowerShell7(path)) return path;
    }
    return {};
}
}

std::wstring powerShell7Alias() {
    const auto local = environment(L"LOCALAPPDATA");
    if (local.empty()) return {};
    auto alias = local + L"\\Microsoft\\WindowsApps\\pwsh.exe";
    return isAppExecutionAlias(alias) ? std::move(alias) : std::wstring{};
}

std::optional<Shell> parseShell(std::wstring_view value) {
    if (value.empty()) return std::nullopt;
    for (const auto shell : BuiltinShells)
        if (CompareStringOrdinal(value.data(), static_cast<int>(value.size()), shellKey(shell), -1, TRUE) == CSTR_EQUAL)
            return shell;
    return std::nullopt;
}

std::wstring shellPath(Shell shell, const SessionConfig& config) {
    if (shell == Shell::Bash) return findBash(config);
    if (shell == Shell::PowerShell7) return findPowerShell7();
    wchar_t system[MAX_PATH]{};
    const auto length = GetSystemDirectoryW(system, static_cast<UINT>(std::size(system)));
    if (!length || length >= std::size(system)) return {};
    const auto folder = shell == Shell::Cmd ? L"\\" : L"\\WindowsPowerShell\\v1.0\\";
    return std::wstring(system, length) + folder + shellExecutableName(shell);
}

std::optional<std::wstring> availableShellPath(Shell shell, const SessionConfig& config, bool allowAlias) {
    auto path = shellPath(shell, config);
    if (!path.empty() && (shell == Shell::Bash || shell == Shell::PowerShell7 || isWindowsExecutable(path))) return path;
    if (allowAlias && shell == Shell::PowerShell7) {
        if (auto alias = powerShell7Alias(); !alias.empty()) return alias;
    }
    return std::nullopt;
}

std::wstring parseLocalDirectory(std::string_view reported) {
    if (reported.find('\0') != reported.npos) return {};
    std::wstring path;
    if (reported.starts_with("file://")) {
        const auto hostEnd = reported.find('/', 7);
        if (hostEnd == reported.npos) return {};
        const auto host = widen(reported.substr(7, hostEnd - 7));
        if (!host.empty() && _wcsicmp(host.c_str(), L"localhost")) {
            wchar_t machine[MAX_COMPUTERNAME_LENGTH + 1]{};
            DWORD length = std::size(machine);
            if (!GetComputerNameW(machine, &length) || _wcsicmp(host.c_str(), machine)) return {};
        }
        auto encoded = reported.substr(hostEnd);
        std::string repaired;
        // Replace malformed raw UTF-8 before escaped bytes can join it into a valid sequence.
        if (encoded.find('%') != encoded.npos &&
            !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, encoded.data(),
                                 static_cast<int>(encoded.size()), nullptr, 0)) {
            repaired = narrow(widen(encoded));
            encoded = repaired;
        }
        std::string decoded;
        decoded.reserve(encoded.size());
        auto hex = [](char c) {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        for (size_t i = 0; i < encoded.size(); ++i) {
            if (encoded[i] != '%') { decoded += encoded[i]; continue; }
            if (i + 2 >= encoded.size()) return {};
            int high = hex(encoded[i + 1]), low = hex(encoded[i + 2]);
            if (high < 0 || low < 0 || (high == 0 && low == 0)) return {};
            decoded += static_cast<char>(high * 16 + low);
            i += 2;
        }
        path = widen(decoded);
    } else {
        path = widen(reported);
    }
    if (path.size() >= 3 && path[0] == L'/' && path[2] == L':') path.erase(0, 1);
    if (path.size() >= 3 && path[0] == L'/' && path[2] == L'/')
        path = path.substr(1, 1) + L":" + path.substr(2);
    std::replace(path.begin(), path.end(), L'/', L'\\');
    if (path.size() < 3 || path[1] != L':' || path[2] != L'\\') return {};
    return path;
}

std::wstring localDirectory(std::string_view reported) {
    const auto path = parseLocalDirectory(reported);
    return !path.empty() && directoryExists(path) ? path : std::wstring{};
}

std::wstring StartingDirectory::resolve() const {
    if (!path.empty() && directoryExists(path)) return path;
    if (!fallback) return {};
    if (!previous.empty() && directoryExists(previous)) return previous;
    return directoryExists(*fallback) ? *fallback : std::wstring{};
}

std::optional<LaunchOptions> parseLaunchOptions(const wchar_t* commandLine, std::wstring& error) {
    int count = 0;
    std::unique_ptr<wchar_t*[], decltype(&LocalFree)> args(CommandLineToArgvW(commandLine, &count), LocalFree);
    error.clear();
    const auto fail = [&](std::wstring message) -> std::optional<LaunchOptions> {
        error = std::move(message);
        return std::nullopt;
    };
    if (!args) return fail(L"Could not read the command line.");

    LaunchOptions options;
    for (int i = 1; i < count; ++i) {
        const std::wstring option(args[i]);
        if (option == L"--help") {
            if (count != 2) return fail(L"Use --help by itself.");
            options.help = true;
            break;
        }
        if (option != L"--working-directory" && option != L"--shell" && option != L"--profile" && option != L"--size")
            return fail(L"Unknown option: " + option);
        if (++i == count || !*args[i])
            return fail(L"Missing value for " + option + L".");
        const std::wstring value(args[i]);
        if (option == L"--working-directory") {
            if (!options.directory.empty()) return fail(L"Specify --working-directory only once.");
            const DWORD size = GetFullPathNameW(value.c_str(), 0, nullptr, nullptr);
            if (!size) return fail(L"Invalid working directory: " + value);
            std::wstring resolved(size, L'\0');
            const DWORD written = GetFullPathNameW(value.c_str(), size, resolved.data(), nullptr);
            if (!written || written >= size) return fail(L"Invalid working directory: " + value);
            resolved.resize(written);
            if (!directoryExists(resolved)) return fail(L"Working directory is unavailable: " + resolved);
            options.directory = std::move(resolved);
        } else if (option == L"--size") {
            if (options.windowGrid) return fail(L"Specify --size only once.");
            const auto comma = value.find(L',');
            if (comma == value.npos || value.find_first_not_of(L"0123456789,", 0) != value.npos)
                return fail(L"Specify --size as columns,rows (1–1000 each).");
            const auto columns = number(value.substr(0, comma), 0, LONG_MIN, LONG_MAX);
            const auto rows = number(value.substr(comma + 1), 0, LONG_MIN, LONG_MAX);
            if (columns < 1 || columns > 1000 || rows < 1 || rows > 1000)
                return fail(L"Specify --size as columns,rows (1–1000 each).");
            options.windowGrid = WindowGrid{static_cast<int>(columns), static_cast<int>(rows)};
        } else {
            if (options.shell || !options.profile.empty()) return fail(L"Specify one --shell or --profile.");
            if (option == L"--shell") {
                options.shell = parseShell(value);
                if (!options.shell) return fail(L"Unknown shell: " + value);
            } else {
                options.profile = value;
            }
        }
    }
    return options;
}

const LaunchProfile* findLaunchProfile(const Config& config, const std::wstring& name) {
    const auto find = [&](const wchar_t* label) -> const LaunchProfile* {
        const auto found = std::find_if(config.profiles.begin(), config.profiles.end(), [&](const LaunchProfile& profile) {
            return _wcsicmp(profile.name.c_str(), label) == 0;
        });
        return found == config.profiles.end() ? nullptr : &*found;
    };
    if (const auto* profile = find(name.c_str())) return profile;
    if (_wcsicmp(name.c_str(), CodexProfileName) == 0) return find(L"Codex");
    if (_wcsicmp(name.c_str(), L"Codex") == 0) return find(CodexProfileName);
    return nullptr;
}

bool isBatchScript(const std::wstring& path) {
    const auto extension = std::filesystem::path(path).extension().wstring();
    return _wcsicmp(extension.c_str(), L".cmd") == 0 || _wcsicmp(extension.c_str(), L".bat") == 0;
}

bool isProfileExecutable(const std::wstring& path) {
    return isBatchScript(path) ? fileExists(path) : isAppExecutionAlias(path) || isWindowsExecutable(path);
}

std::optional<LaunchProfile> detectLaunchProfile(const std::wstring& name) {
    const bool codex = _wcsicmp(name.c_str(), CodexProfileName) == 0 || _wcsicmp(name.c_str(), L"Codex") == 0;
    if (!codex && _wcsicmp(name.c_str(), ClaudeProfileName) != 0) return std::nullopt;
    LaunchProfile profile;
    profile.name = codex ? CodexProfileName : ClaudeProfileName;
    const auto* executable = codex ? L"codex.exe" : L"claude.exe";
    auto folders = pathFolders(false);
    const auto pathFolderCount = folders.size();
    auto addFolder = [&](const wchar_t* key, const wchar_t* subfolder) {
        std::filesystem::path root(environment(key));
        if (root.is_absolute()) folders.push_back(root / subfolder);
    };
    if (codex) {
        addFolder(L"CODEX_INSTALL_DIR", L"");
        addFolder(L"LOCALAPPDATA", L"Programs\\OpenAI\\Codex\\bin");
        if (environment(L"CODEX_HOME").empty())
            addFolder(L"USERPROFILE", L".codex\\packages\\standalone\\current\\bin");
        else
            addFolder(L"CODEX_HOME", L"packages\\standalone\\current\\bin");
    } else {
        addFolder(L"USERPROFILE", L".local\\bin");
    }
    addFolder(L"LOCALAPPDATA", L"Microsoft\\WinGet\\Links");
    addFolder(L"LOCALAPPDATA", L"Microsoft\\WindowsApps");
    addFolder(L"ProgramFiles", L"WinGet\\Links");
    addFolder(L"APPDATA", L"npm");
    addFolder(L"PNPM_HOME", L"");
    addFolder(L"LOCALAPPDATA", L"pnpm");
    addFolder(L"USERPROFILE", L".bun\\bin");
    addFolder(L"USERPROFILE", L"scoop\\shims");

    auto find = [&](const wchar_t* filename, size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) {
            auto candidate = (folders[i] / filename).wstring();
            if (isProfileExecutable(candidate)) return candidate;
        }
        return std::wstring{};
    };
    profile.executable = find(executable, 0, pathFolderCount);
    const auto* cmd = codex ? L"codex.cmd" : L"claude.cmd";
    const auto* bat = codex ? L"codex.bat" : L"claude.bat";
    if (profile.executable.empty()) profile.executable = find(cmd, 0, pathFolderCount);
    if (profile.executable.empty()) profile.executable = find(bat, 0, pathFolderCount);
    if (profile.executable.empty()) profile.executable = registeredExecutable(executable, isProfileExecutable);
    if (profile.executable.empty()) profile.executable = find(executable, pathFolderCount, folders.size());
    if (profile.executable.empty()) profile.executable = find(cmd, pathFolderCount, folders.size());
    if (profile.executable.empty()) profile.executable = find(bat, pathFolderCount, folders.size());
    if (profile.executable.empty()) return std::nullopt;
    return profile;
}

std::optional<LaunchProfile> resolveLaunchProfile(const Config& config, const std::wstring& name) {
    if (const auto* profile = findLaunchProfile(config, name)) return *profile;
    if (const auto shell = parseShell(name)) return shellProfile(*shell);
    return detectLaunchProfile(name);
}

std::wstring launchExecutable(const LaunchProfile& profile, const SessionConfig& config) {
    if (profile.shell) return availableShellPath(*profile.shell, config, true).value_or(std::wstring{});
    return profileExecutable(profile);
}

std::wstring profileExecutable(const LaunchProfile& profile) {
    const auto& path = profile.executable;
    if (path.find_first_of(L":/\\") != path.npos)
        return std::filesystem::path(path).is_absolute() ? path : std::wstring{};
    auto searchPath = environment(L"PATH");
    for (const auto& [key, value] : profile.environment)
        if (_wcsicmp(key.c_str(), L"PATH") == 0) searchPath = expand(value);
    if (searchPath.empty()) return {};
    std::wstring resolved(32768, L'\0');
    const auto size = SearchPathW(searchPath.c_str(), path.c_str(), L".exe",
                                  static_cast<DWORD>(resolved.size()), resolved.data(), nullptr);
    if (!size || size >= resolved.size()) return {};
    resolved.resize(size);
    return resolved;
}

std::vector<wchar_t> shellEnvironment(Shell shell, const SessionConfig& config, const LaunchProfile* profile,
                                      std::wstring_view integrationScript, std::wstring_view batchScript) {
    struct Less {
        bool operator()(const std::wstring& left, const std::wstring& right) const {
            return _wcsicmp(left.c_str(), right.c_str()) < 0;
        }
    };
    std::map<std::wstring, std::wstring, Less> entries;
    const std::unique_ptr<wchar_t, decltype(&FreeEnvironmentStringsW)>
        block(GetEnvironmentStringsW(), FreeEnvironmentStringsW);
    if (block) {
        for (auto* item = block.get(); *item; item += std::wcslen(item) + 1) {
            std::wstring value(item);
            auto separator = value.find(L'=', 1);
            if (separator != value.npos) entries[value.substr(0, separator)] = value.substr(separator + 1);
        }
    }
    entries[L"TERM"] = L"xterm-256color";
    entries[L"COLORTERM"] = L"truecolor";
    // The new console belongs to Still, even when Still was started inside another terminal.
    for (const auto* key : {L"WT_SESSION", L"WT_PROFILE_ID", L"VTE_VERSION", L"TMUX", L"TMUX_PANE"})
        entries.erase(key);
    entries[L"TERM_PROGRAM"] = L"Still";
    entries[L"TERM_PROGRAM_VERSION"] = STILL_VERSION;
    entries.erase(L"STILL_HISTORY_HOST");
    entries.erase(L"STILL_PWSH_AUTO_CD");
    entries.erase(L"STILL_PWSH_ZOXIDE");
    const bool integrated = !profile || (profile->shell && profile->arguments == shellProfile(shell).arguments);
    if (integrated && shell == Shell::PowerShell7 && config.shellIntegration) {
        if (!config.pwshAutoCd) entries[L"STILL_PWSH_AUTO_CD"] = L"off";
        if (config.pwshZoxide) entries[L"STILL_PWSH_ZOXIDE"] = L"on";
        std::wstring host(32768, L'\0');
        const auto length = GetModuleFileNameW(nullptr, host.data(), static_cast<DWORD>(host.size()));
        if (length && length < host.size()) {
            host.resize(length);
            if (_wcsicmp(std::filesystem::path(host).filename().c_str(), L"Still.exe") == 0)
                entries[L"STILL_HISTORY_HOST"] = std::move(host);
        }
    }
    entries[L"TERM_FEATURES"] = widen(TerminalGraphicsFeatures);
    // Codex checks for this variable to enable Kitty image previews on Windows.
    if (config.kittyImagePreviews) entries[L"KITTY_WINDOW_ID"] = L"0";
    else entries.erase(L"KITTY_WINDOW_ID");
    if (integrated && shell == Shell::Bash) {
        entries[L"CHERE_INVOKING"] = L"1";
        entries.erase(L"MSYSTEM");
    }
    if (integrated && config.shellIntegration && !config.shellIntegrationCursor)
        entries[L"STILL_SHELL_INTEGRATION_CURSOR"] = L"off";
    if (!integrationScript.empty() && shell == Shell::Bash) {
        entries[L"STILL_SHELL_INTEGRATION"] = integrationScript;
        if (const auto previous = entries.find(L"ENV"); previous != entries.end())
            entries[L"STILL_BASH_PREVIOUS_ENV"] = previous->second;
        else entries.erase(L"STILL_BASH_PREVIOUS_ENV");
        entries[L"ENV"] = L"${STILL_SHELL_INTEGRATION}";
    }
    if (profile) {
        for (const auto& [key, value] : profile->environment) entries[key] = expand(value);
    }
    if (!batchScript.empty()) entries[L"STILL_LAUNCH_SCRIPT"] = batchScript;
    std::vector<wchar_t> output;
    for (const auto& [key, value] : entries) {
        output.insert(output.end(), key.begin(), key.end());
        output.push_back(L'=');
        output.insert(output.end(), value.begin(), value.end());
        output.push_back(0);
    }
    output.push_back(0);
    return output;
}
