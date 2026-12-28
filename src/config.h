#pragma once

#include <windows.h>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

enum class ShortcutStyle { Mac, Windows, Tui };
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

using Settings = std::vector<std::pair<std::wstring, std::wstring>>;

struct LaunchProfile {
    std::wstring name;
    std::wstring executable;
    std::wstring arguments;
    std::wstring directory;
    Settings environment;
    std::optional<ClipboardPolicy> clipboardWrite;
    std::optional<ClipboardPolicy> clipboardRead;
};

struct SessionConfig {
    std::wstring bash;
    std::wstring directory;
    size_t scrollback = 16 * 1024 * 1024;
    size_t scrollbackLines = 0;
    bool scrollbackCompression = false;
    bool scrollOnInput = true;
    bool kittyImagePreviews = true;
    bool shellIntegration = true;
    bool shellIntegrationCursor = true;
    ClipboardPolicy clipboardRead = ClipboardPolicy::Ask;
    ClipboardPolicy clipboardWrite = ClipboardPolicy::Ask;
    bool titleReport = false;
    bool allowWindowResize = false;
    std::string answerback;
};

inline constexpr uint32_t DefaultThemeColor = UINT32_MAX;

struct ThemeColors {
    uint32_t background = 0x141b23;
    uint32_t foreground = 0xdfe7ec;
    uint32_t cursor = 0x9fe2d1;
    uint32_t cursorText = 0x141b23;
    uint32_t selectionBackground = 0x2b5151;
    uint32_t selectionForeground = 0xf1faf7;
    uint32_t chromeBackground = 0x1b242e;
    uint32_t chromeForeground = 0xe7eef2;
    uint32_t chromeMuted = 0xa8b6c3;
    uint32_t accent = 0x78c9b7;
    uint32_t border = 0x354653;
    uint32_t divider = 0x364550;
    uint32_t activePane = 0x78c9b7;
    std::array<uint32_t, 16> ansi{
        0x293745, 0xe9918b, 0x9ccb8f, 0xdebb79, 0x8eb5e8, 0xc4a5d7, 0x79c7c1, 0xcbd7de,
        0x8296a7, 0xffaca4, 0xb5e3a6, 0xf6d68e, 0xa9ceff, 0xe1bef2, 0xa0e6d9, 0xf3f8fa,
    };
    bool operator==(const ThemeColors&) const = default;
};

struct ThemeColorField {
    const wchar_t* key;
    const wchar_t* label;
    uint32_t ThemeColors::*member;
};

inline constexpr ThemeColorField ThemeColorFields[] = {
    {L"foreground", L"Terminal · Foreground", &ThemeColors::foreground},
    {L"background", L"Terminal · Background", &ThemeColors::background},
    {L"cursor-color", L"Terminal · Cursor", &ThemeColors::cursor},
    {L"cursor-text", L"Terminal · Cursor text", &ThemeColors::cursorText},
    {L"selection-background", L"Terminal · Selection background", &ThemeColors::selectionBackground},
    {L"selection-foreground", L"Terminal · Selection text", &ThemeColors::selectionForeground},
    {L"chrome-background", L"Window · Background", &ThemeColors::chromeBackground},
    {L"chrome-foreground", L"Window · Text", &ThemeColors::chromeForeground},
    {L"chrome-muted", L"Window · Secondary text", &ThemeColors::chromeMuted},
    {L"accent-color", L"Window · Accent", &ThemeColors::accent},
    {L"border-color", L"Window · Border", &ThemeColors::border},
    {L"split-divider", L"Splits · Divider", &ThemeColors::divider},
    {L"active-pane", L"Splits · Active pane", &ThemeColors::activePane},
};
inline constexpr const wchar_t* AnsiColorNames[] = {
    L"Black", L"Red", L"Green", L"Yellow", L"Blue", L"Magenta", L"Cyan", L"White",
    L"Bright black", L"Bright red", L"Bright green", L"Bright yellow",
    L"Bright blue", L"Bright magenta", L"Bright cyan", L"Bright white",
};
std::wstring ansiColorKey(size_t index);
bool isThemeColorKey(std::wstring_view key);

struct Config : SessionConfig, ThemeColors {
    Shell shell = Shell::PowerShell;
    std::wstring font = DefaultTerminalFont;
    bool fontLigatures = true;
    float points = 12;
    int padding = 12;
    bool lightTheme = false;
    Settings colorOverrides;
    ShortcutStyle shortcutStyle = ShortcutStyle::Mac;
    ConfirmCloseSurface confirmCloseSurface = ConfirmCloseSurface::Running;
    Settings shortcuts;
    std::vector<LaunchProfile> profiles;
    std::wstring defaultProfile;
    bool bell = true;
    bool automaticUpdateChecks = true;
    UpdateChannel updateChannel = UpdateChannel::Automatic;
};

void applyAppearance(Config& config, const Settings& values);

struct ConfigEdit {
    std::wstring section, key;
    std::optional<std::wstring> before, after;
};

class ConfigDocument {
public:
    bool exists = false;
    std::string bytes;
    std::wstring text;
    std::optional<std::wstring> value(std::wstring_view section, std::wstring_view key) const;
    Settings section(std::wstring_view name) const;
    std::vector<std::pair<std::wstring, Settings>> readSections(std::wstring& error, bool strict) const;
    void set(const ConfigEdit& edit);
};

std::optional<ConfigDocument> decodeConfigDocument(std::string bytes, std::wstring& error);
std::optional<ConfigDocument> readConfigDocument(const std::wstring& path, std::wstring& error);
std::optional<Config> parseConfig(const ConfigDocument& document, std::wstring& error, bool strict = true);
struct ConfigConflict {
    size_t index = 0;
    std::optional<std::wstring> onDisk;
};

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

struct LaunchOptions {
    std::wstring directory;
    std::optional<Shell> shell;
    std::wstring profile;
    bool help = false;
    std::optional<std::wstring> executable;
    std::optional<LaunchProfile> resolvedProfile;
    std::optional<WindowGrid> windowGrid;
};

std::wstring widen(std::string_view text);
std::string narrow(std::wstring_view text);
std::wstring environment(const wchar_t* key);
bool directoryExists(const std::wstring& path);
std::wstring configPath();
std::wstring configFilePath(const std::wstring& path);
bool ensureConfigFile(const std::wstring& path);
std::optional<std::wstring> defaultConfigText();
Config readLegacyConfig();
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
std::wstring localDirectory(std::string_view reported);
std::optional<LaunchOptions> parseLaunchOptions(const wchar_t* commandLine, std::wstring& error);
const LaunchProfile* findLaunchProfile(const Config& config, const std::wstring& name);
inline constexpr wchar_t CodexProfileName[] = L"Codex CLI";
inline constexpr wchar_t ClaudeProfileName[] = L"Claude Code";
std::optional<LaunchProfile> detectLaunchProfile(const std::wstring& name);
std::optional<LaunchProfile> resolveLaunchProfile(const Config& config, const std::wstring& name);
std::wstring profileExecutable(const LaunchProfile& profile);
bool isBatchScript(const std::wstring& path);
bool isProfileExecutable(const std::wstring& path);
std::vector<wchar_t> shellEnvironment(Shell shell, const SessionConfig& config, const LaunchProfile* profile = nullptr,
                                      std::wstring_view integrationScript = {}, std::wstring_view batchScript = {});
