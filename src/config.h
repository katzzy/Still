#pragma once

#include "theme.h"
#include "keymap.h"
#include "font_catalog.h"

#include <windows.h>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

enum class Shell { Bash, Cmd, PowerShell, PowerShell7 };
inline constexpr Shell BuiltinShells[] = {Shell::Bash, Shell::Cmd, Shell::PowerShell, Shell::PowerShell7};
enum class ConfirmCloseSurface { Running, Never, Always };
enum class UpdateChannel { Automatic, Stable, Prerelease };
constexpr const wchar_t* updateChannelKey(UpdateChannel channel) {
    switch (channel) {
    case UpdateChannel::Stable: return L"stable";
    case UpdateChannel::Prerelease: return L"prerelease";
    default: return L"auto";
    }
}
enum class ClipboardPolicy { Ask, Allow, Deny };
constexpr const wchar_t* clipboardPolicyName(ClipboardPolicy policy) {
    switch (policy) {
    case ClipboardPolicy::Ask: return L"ask";
    case ClipboardPolicy::Allow: return L"allow";
    case ClipboardPolicy::Deny: return L"deny";
    }
    return L"deny";
}
inline constexpr wchar_t DefaultTerminalFont[] = L"JetBrains Mono";
inline constexpr std::string_view TerminalGraphicsFeatures = "SxF";
inline constexpr int MinFontPoints = 8, MaxFontPoints = 36;

struct LaunchProfile {
    std::wstring name;
    std::wstring executable;
    std::wstring arguments;
    std::wstring directory;
    Settings environment;
    std::optional<ClipboardPolicy> clipboardWrite;
    std::optional<ClipboardPolicy> clipboardRead;
    std::optional<Shell> shell;
};

const LaunchProfile& shellProfile(Shell shell);

struct SessionConfig {
    std::wstring bash;
    std::wstring directory;
    size_t scrollback = 16 * 1024 * 1024;
    size_t scrollbackLines = 0;
    bool scrollbackCompression = false;
    std::wstring tabTitle = L"auto";
    bool scrollOnInput = true;
    bool kittyImagePreviews = true;
    bool shellIntegration = true;
    bool shellIntegrationCursor = true;
    bool pwshAutoCd = true;
    bool pwshZoxide = false;
    ClipboardPolicy clipboardRead = ClipboardPolicy::Ask;
    ClipboardPolicy clipboardWrite = ClipboardPolicy::Ask;
    bool titleReport = false;
    bool allowWindowResize = false;
    std::string answerback;
};

struct Config : SessionConfig, ThemeSettings {
    Shell shell = Shell::PowerShell;
    Fonts fonts = loadFonts();
    std::wstring fontProfile = L"default";
    std::wstring font = DefaultTerminalFont;
    std::vector<std::wstring> fontFallback = fonts->find(fontProfile)->fallback;
    bool fontLigatures = true;
    float points = 12;
    int padding = 12;
    still::Keymaps keymaps = still::loadKeymaps();
    still::Keymap shortcutStyle = still::builtinKeymap(L"mac");
    ConfirmCloseSurface confirmCloseSurface = ConfirmCloseSurface::Running;
    Settings shortcuts;
    std::vector<LaunchProfile> profiles;
    std::wstring defaultProfile;
    bool bell = true;
    bool longCommandNotifications = true;
    bool automaticUpdateChecks = true;
    UpdateChannel updateChannel = UpdateChannel::Automatic;

    std::optional<std::wstring> resourceWarning() const;
};

struct ConfigDiff {
    bool family, typography, colors, layout, keys;
    ConfigDiff(const Config& previous, const Config& next);
};

void applyAppearance(Config& config, const Settings& values);

struct ConfigEdit {
    std::wstring section, key;
    std::optional<std::wstring> before, after;
};

using ConfigSections = std::vector<std::pair<std::wstring, Settings>>;

struct IniDocument {
    std::wstring text;
    ConfigSections readSections(std::wstring& error, bool strict, bool collapse = true) const;
};
std::optional<IniDocument> decodeIniDocument(std::string contents, std::wstring& error);

struct ConfigDocument {
    struct Field {
        std::wstring section, key, value;
        size_t keyStart, valueStart, end, line, column;
        std::wstring location() const;
    };
    bool exists = false;
    std::string bytes;
    std::vector<Field> fields;
    std::vector<std::pair<std::wstring, size_t>> tables;
    const Field* find(std::wstring_view section, std::wstring_view key) const;
    std::optional<std::wstring> value(std::wstring_view section, std::wstring_view key) const;
    Settings section(std::wstring_view name) const;
    ConfigSections sections() const;
    std::optional<ConfigDocument> edited(const std::vector<ConfigEdit>& edits, std::wstring& error) const;
};

std::optional<ConfigDocument> decodeConfigDocument(std::string bytes, std::wstring& error);
std::optional<ConfigDocument> readConfigDocument(const std::wstring& path, std::wstring& error);
std::optional<Config> parseConfig(const ConfigDocument& document, std::wstring& error, bool strict = true,
                                  const std::filesystem::path& root = {});
struct ConfigConflict {
    size_t index = 0;
    std::optional<std::wstring> onDisk;
};

struct ConfigImport {
    std::wstring source, report;
    std::string sourceBytes;
    ConfigDocument original;
    std::vector<ConfigEdit> edits;
    bool ready = false;
    std::optional<IniDocument> readSource(std::wstring& error);
};
std::optional<ConfigImport> previewConfigImport(const std::wstring& path, std::wstring& error);
bool confirmConfigImport(const ConfigImport& plan, std::wstring& error, std::wstring (*validate)(const Config&));

enum class ConfigSave { CheckConflicts, PreserveUnvalidatedSettings };
// A successful write can carry a warning when a displaced version was preserved.
bool saveConfigEdits(const std::vector<ConfigEdit>& edits, std::wstring& error,
                     ConfigSave mode = ConfigSave::CheckConflicts, ConfigConflict* conflict = nullptr,
                     std::wstring (*validate)(const Config&) = nullptr);
#ifdef STILL_WINDOW_TESTS
void setConfigReplaceTestHook(void (*hook)(const std::wstring&));
#endif

struct WindowGrid {
    int columns, rows;
};

// Only inherited paths may fall back. Explicit working directories must report failure.
struct StartingDirectory {
    StartingDirectory(std::wstring path = {}) : path(std::move(path)) {}
    StartingDirectory(const wchar_t* path) : path(path) {}
    std::wstring path;
    std::wstring previous;
    std::optional<std::wstring> fallback;
    std::wstring resolve() const;
};

struct LaunchOptions {
    std::wstring directory;
    std::optional<Shell> shell;
    std::wstring profile;
    bool help = false;
    std::optional<std::wstring> executable;
    std::optional<LaunchProfile> resolvedProfile;
    std::optional<WindowGrid> windowGrid;
    std::optional<StartingDirectory> inheritedDirectory;
};

std::wstring widen(std::string_view text);
std::string narrow(std::wstring_view text);
std::wstring environment(const wchar_t* key);
bool directoryExists(const std::wstring& path);
struct ConfigPaths {
    std::filesystem::path root;
    std::filesystem::path file() const { return root / L"config.toml"; }
    std::filesystem::path themes() const { return root / L"themes"; }
    std::filesystem::path keymaps() const { return root / L"keymaps"; }
    std::filesystem::path fonts() const { return root / L"fonts"; }
    std::filesystem::path state() const { return root / L"state"; }
    std::filesystem::path cache() const { return root / L"cache"; }
    std::filesystem::path logs() const { return root / L"logs"; }
};
ConfigPaths configPaths();
inline std::wstring configPath() { return configPaths().file().wstring(); }
std::wstring configFilePath(const std::wstring& path);
bool ensureConfigFile(const std::wstring& path);
std::optional<std::wstring> defaultConfigText();
SessionConfig readInstallerShellConfig();
bool saveBashPath(const std::wstring& path);
bool saveDefaultShell(Shell shell);
bool saveInstallerPreferences(std::wstring_view shell, std::wstring_view shortcuts,
                              std::wstring_view fontSize, std::wstring_view directory);
bool isWindowsExecutable(const std::wstring& path);
bool isAppExecutionAlias(const std::wstring& path);
std::optional<Shell> parseShell(std::wstring_view value);
const wchar_t* shellKey(Shell shell);
const wchar_t* shellName(Shell shell);
const wchar_t* shellExecutableName(Shell shell);
std::wstring shellPath(Shell shell, const SessionConfig& config);
std::wstring powerShell7Alias();
std::optional<std::wstring> availableShellPath(Shell shell, const SessionConfig& config, bool allowAlias = false);
std::wstring parseLocalDirectory(std::string_view reported);
std::wstring localDirectory(std::string_view reported);
std::optional<LaunchOptions> parseLaunchOptions(const wchar_t* commandLine, std::wstring& error);
const LaunchProfile* findLaunchProfile(const Config& config, const std::wstring& name);
inline constexpr wchar_t CodexProfileName[] = L"Codex CLI";
inline constexpr wchar_t ClaudeProfileName[] = L"Claude Code";
std::optional<LaunchProfile> detectLaunchProfile(const std::wstring& name);
std::optional<LaunchProfile> resolveLaunchProfile(const Config& config, const std::wstring& name);
std::wstring profileExecutable(const LaunchProfile& profile);
std::wstring launchExecutable(const LaunchProfile& profile, const SessionConfig& config);
bool isBatchScript(const std::wstring& path);
bool isProfileExecutable(const std::wstring& path);
std::vector<wchar_t> shellEnvironment(Shell shell, const SessionConfig& config, const LaunchProfile* profile = nullptr,
                                      std::wstring_view integrationScript = {}, std::wstring_view batchScript = {});
