#pragma once

#include "theme.h"
#include <windows.h>
#include <ghostty/vt.h>
#include <map>

namespace still {
enum class ShortcutAction {
#define COMMAND(action, ...) action,
#include "commands.inc"
#undef COMMAND
};

enum class CommandContext { Window, Tab, Split, Terminal, Menu };

struct CommandDefinition {
    ShortcutAction action;
    std::wstring_view id, label;
    CommandContext context;
    unsigned tabNumber;
    bool repeatable;
    std::wstring_view legacyId;

    constexpr std::wstring_view category() const { return id.substr(0, id.find(L'.')); }
};

inline constexpr CommandDefinition commandRegistry[] = {
#define COMMAND(action, id, label, context, tab, repeat, legacy) \
    {ShortcutAction::action, id, label, CommandContext::context, tab, repeat, legacy},
#include "commands.inc"
#undef COMMAND
};

constexpr const CommandDefinition& commandDefinition(ShortcutAction action) {
    return commandRegistry[static_cast<size_t>(action)];
}
const CommandDefinition* findCommand(std::wstring_view id);
const CommandDefinition* findLegacyCommand(std::wstring_view id);

struct ShortcutBinding {
    ShortcutAction action;
    WPARAM key = 0;
    GhosttyMods mods = 0;
};

struct Keymap {
    std::wstring key, label;
    bool builtin = false, leftAlt = false, applicationWheel = false, childShortcuts = false;
    GhosttyMods link = GHOSTTY_MODS_CTRL;
    using Chord = std::pair<WPARAM, GhosttyMods>;
    std::map<Chord, ShortcutAction> lookup;
    std::map<ShortcutAction, std::vector<Chord>> chords;
    bool operator==(const Keymap&) const = default;
};

struct KeymapCatalog {
    std::vector<Keymap> entries;
    std::vector<std::wstring> errors;
    const Keymap* find(const std::wstring& id) const;
};
using Keymaps = std::shared_ptr<const KeymapCatalog>;
Keymaps loadKeymaps(const std::filesystem::path& root = {});
inline const Keymap& builtinKeymap(const std::wstring& id) {
    static const Keymap empty;
    const auto* found = loadKeymaps()->find(id);
    return found ? *found : empty;
}
bool linkModifiers(const Keymap& style, GhosttyMods mods);
std::optional<ShortcutBinding> readBinding(const std::wstring& name, const std::wstring& configured);
std::vector<ShortcutBinding> readBindings(const Settings& settings, std::wstring* error = nullptr);
std::wstring_view shortcutName(size_t index);
std::wstring actionHint(const Keymap& style, const std::vector<ShortcutBinding>& bindings, ShortcutAction action);
std::wstring shortcutChord(WPARAM key, GhosttyMods mods);
std::optional<ShortcutAction> shortcutFor(const Keymap& style, WPARAM key, GhosttyMods mods);
std::optional<ShortcutAction> shortcutFor(const Keymap& style, const std::vector<ShortcutBinding>& bindings,
                                         WPARAM key, GhosttyMods mods);
}
