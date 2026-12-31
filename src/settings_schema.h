#pragma once

#include "config.h"

namespace still::settings_schema {
enum class Page { General, Appearance, Profiles, Terminal, Interaction, Shortcuts, Updates, File };
inline constexpr const wchar_t* pages[] = {L"General", L"Appearance", L"Profiles", L"Terminal",
                                         L"Interaction", L"Shortcuts", L"Updates", L"Config file"};
inline constexpr const wchar_t* titles[] = {L"auto", L"directory", L"profile", L"application", nullptr};
inline constexpr const wchar_t* toggle[] = {L"on", L"off", nullptr};
inline constexpr const wchar_t* updateChannels[] = {updateChannelKey(UpdateChannel::Automatic),
    updateChannelKey(UpdateChannel::Stable), updateChannelKey(UpdateChannel::Prerelease), nullptr};
inline constexpr const wchar_t* clipboardPolicies[] = {L"ask", L"allow", L"deny", nullptr};
inline constexpr const wchar_t* confirmCloseModes[] = {L"true", L"false", L"always", nullptr};
inline constexpr const wchar_t* profileClipboardPolicies[] = {L"", L"ask", L"allow", L"deny", nullptr};
inline constexpr std::wstring_view TerminalSection = L"terminal";
inline constexpr int ContentLeft = 135, LabelWidth = 104, FieldLeft = 240, FieldWidth = 197, FieldHeight = 17;

enum class Choices { Static, Themes, Keymaps };

struct Field {
    const wchar_t* key;
    const wchar_t* label;
    const wchar_t* fallback = L"";
    const wchar_t* const* options = nullptr;
    Choices choices = Choices::Static;
};

inline constexpr Field appearance[] = {
    {L"font", L"&Font family", DefaultTerminalFont}, {L"font-size", L"Font &size (pt)", L"12"},
    {L"font-ligatures", L"&Ligatures", L"on", toggle}, {L"padding", L"&Padding (DIP)", L"12"},
    {L"theme", L"&Theme", L"still-dark", nullptr, Choices::Themes},
};
inline constexpr Field general[] = {
    {L"default-profile", L"Default &profile"}, {L"directory", L"Starting &folder", L"%USERPROFILE%"},
    {L"tab-title", L"Tab &title", L"auto", titles},
    {L"confirm-close-surface", L"Confirm &close", L"true", confirmCloseModes},
};
inline constexpr Field updates[] = {
    {L"check-for-updates", L"Automatic &checks", L"on", toggle},
    {L"update-channel", L"Update &channel", updateChannels[0], updateChannels},
};
inline constexpr Field terminal[] = {
    {L"scrollback-mib", L"Scroll&back (MiB)", L"16"},
    {L"shell-integration", L"Shell inte&gration", L"on", toggle},
    {L"shell-integration-cursor", L"Integration &cursor", L"on", toggle},
    {L"kitty-image-previews", L"&Image previews", L"on", toggle},
    {L"bell", L"&Bell", L"on", toggle},
};
inline constexpr Field interaction[] = {
    {L"scroll-on-input", L"&Scroll on input", L"on", toggle},
    {L"clipboard-read", L"Clipboard &read", L"ask", clipboardPolicies},
    {L"clipboard-write", L"Clipboard &write", L"ask", clipboardPolicies},
};
inline constexpr Field profileFields[] = {
    {L"", L"&Name"}, {L"executable", L"&Executable"}, {L"arguments", L"&Arguments"}, {L"directory", L"&Folder"},
    {L"clipboard-write", L"Clipboard &write", L"", profileClipboardPolicies},
    {L"clipboard-read", L"Clipboard &read", L"", profileClipboardPolicies},
    {L"", L"En&vironment (KEY=value)"},
};
inline constexpr size_t ProfileEnvironment = std::size(profileFields) - 1;
inline constexpr Field shortcut[] = {{L"shortcut-style", L"&Preset", L"mac", nullptr, Choices::Keymaps}, {L"", L"&Binding (optional)"}};

inline std::wstring terminalValue(const Config& config, std::wstring_view key) {
    const auto toggleValue = [](bool enabled) { return enabled ? L"on" : L"off"; };
    if (key == L"font") return config.font;
    if (key == L"font-size") return std::to_wstring(static_cast<int>(config.points));
    if (key == L"font-ligatures") return toggleValue(config.fontLigatures);
    if (key == L"padding") return std::to_wstring(config.padding);
    if (key == L"theme") return config.preset().key;
    if (key == L"tab-title") return config.tabTitle;
    if (key == L"shell") return shellKey(config.shell);
    if (key == L"default-profile") return config.defaultProfile;
    if (key == L"directory") return config.directory;
    if (key == L"bash") return config.bash;
    if (key == L"check-for-updates") return toggleValue(config.automaticUpdateChecks);
    if (key == L"update-channel") return updateChannelKey(config.updateChannel);
    if (key == L"shortcut-style") return config.shortcutStyle.key;
    if (key == L"bell") return toggleValue(config.bell);
    if (key == L"confirm-close-surface") {
        switch (config.confirmCloseSurface) {
        case ConfirmCloseSurface::Running: return L"true";
        case ConfirmCloseSurface::Never: return L"false";
        case ConfirmCloseSurface::Always: return L"always";
        }
    }
    if (key == L"scroll-on-input") return toggleValue(config.scrollOnInput);
    if (key == L"scrollback-mib") return std::to_wstring(config.scrollback / (1024 * 1024));
    if (key == L"shell-integration") return toggleValue(config.shellIntegration);
    if (key == L"shell-integration-cursor") return toggleValue(config.shellIntegrationCursor);
    if (key == L"kitty-image-previews") return toggleValue(config.kittyImagePreviews);
    if (key == L"clipboard-read") return clipboardPolicyName(config.clipboardRead);
    if (key == L"clipboard-write") return clipboardPolicyName(config.clipboardWrite);
    return {};
}

inline const wchar_t* choiceLabel(std::wstring_view value) {
    if (value.empty()) return L"Inherit";
    if (value == L"on") return L"On";
    if (value == L"off") return L"Off";
    if (value == L"auto") return L"Automatic (match installed version)";
    if (value == L"stable") return L"Stable only";
    if (value == L"prerelease") return L"Stable and prerelease";
    if (value == L"ask") return L"Ask";
    if (value == L"allow") return L"Allow";
    if (value == L"deny") return L"Deny";
    if (value == L"true") return L"When a command may be running";
    if (value == L"false") return L"Never";
    if (value == L"always") return L"Always for active sessions";
    if (const auto shell = parseShell(value)) return shellName(*shell);
    return value.data();
}

}
