#include "keymap.h"
#include "resources.h"
#include <algorithm>
#include <cwctype>
#include <set>

namespace still {
static const CommandDefinition* lookupCommand(std::wstring_view id, bool legacy) {
    for (const auto& command : commandRegistry) {
        const auto key = legacy ? command.legacyId : command.id;
        if (!key.empty() && key.size() == id.size() && !_wcsnicmp(key.data(), id.data(), key.size())) return &command;
    }
    return nullptr;
}

const CommandDefinition* findCommand(std::wstring_view id) { return lookupCommand(id, false); }
const CommandDefinition* findLegacyCommand(std::wstring_view id) { return lookupCommand(id, true); }

static std::wstring unknownCommand(const std::wstring& name) {
    if (const auto* legacy = findLegacyCommand(name))
        return L"Legacy command " + name + L". Replace it manually with " + std::wstring(legacy->id) + L".";
    return L"Unknown command " + name + L".";
}

constexpr GhosttyMods ShortcutModifiers = GHOSTTY_MODS_ALT | GHOSTTY_MODS_CTRL |
    GHOSTTY_MODS_SHIFT | GHOSTTY_MODS_SUPER;

constexpr std::pair<const wchar_t*, WPARAM> namedShortcutKeys[] = {
    {L"Tab", VK_TAB}, {L"PageUp", VK_PRIOR}, {L"PageDown", VK_NEXT}, {L"Up", VK_UP},
    {L"Down", VK_DOWN}, {L"Left", VK_LEFT}, {L"Right", VK_RIGHT}, {L"Enter", VK_RETURN},
    {L"Esc", VK_ESCAPE}, {L"Insert", VK_INSERT}, {L"Delete", VK_DELETE}, {L"Home", VK_HOME},
    {L"End", VK_END}, {L"Backspace", VK_BACK}, {L"Space", VK_SPACE}, {L",", VK_OEM_COMMA},
    {L"Comma", VK_OEM_COMMA}, {L"NumpadAdd", VK_ADD}, {L"NumpadSubtract", VK_SUBTRACT},
    {L"[", VK_OEM_4}, {L"]", VK_OEM_6}, {L"=", VK_OEM_PLUS}, {L"-", VK_OEM_MINUS},
};

std::wstring_view shortcutName(size_t index) {
    return index < std::size(commandRegistry) && commandRegistry[index].context != CommandContext::Menu
        ? commandRegistry[index].id : L"";
}

std::wstring actionHint(const Keymap& style, const std::vector<ShortcutBinding>& bindings, ShortcutAction action) {
    for (const auto& binding : bindings)
        if (binding.action == action && binding.key) return shortcutChord(binding.key, binding.mods);
    if (auto it = style.chords.find(action); it != style.chords.end())
        for (auto [key, mods] : it->second)
            if (shortcutFor(style, bindings, key, mods) == action) return shortcutChord(key, mods);
    return {};
}

std::wstring shortcutChord(WPARAM key, GhosttyMods mods) {
    if (mods & GHOSTTY_MODS_ALT_SIDE) return {};
    std::wstring chord;
    if (mods & GHOSTTY_MODS_CTRL) chord += L"Ctrl+";
    if (mods & GHOSTTY_MODS_ALT) chord += L"Alt+";
    if (mods & GHOSTTY_MODS_SHIFT) chord += L"Shift+";
    if (key >= VK_F1 && key <= VK_F24) return chord + L"F" + std::to_wstring(key - VK_F1 + 1);
    if (chord.empty()) return {};
    if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')) return chord + static_cast<wchar_t>(key);
    for (const auto& [name, code] : namedShortcutKeys)
        if (key == code) return chord + name;
    return {};
}

bool linkModifiers(const Keymap& style, GhosttyMods mods) {
    return !(mods & GHOSTTY_MODS_ALT_SIDE) && (mods & ShortcutModifiers) == style.link;
}

std::optional<ShortcutBinding> readBinding(const std::wstring& name, const std::wstring& configured) {
    const auto* command = findCommand(name);
    if (!command || command->context == CommandContext::Menu) return std::nullopt;
    ShortcutBinding binding{command->action};
    if (_wcsicmp(configured.c_str(), L"none") == 0) return binding;
    auto uppercase = configured;
    std::transform(uppercase.begin(), uppercase.end(), uppercase.begin(), [](wchar_t c) { return std::towupper(c); });
    std::wstring_view chord = uppercase;
    for (auto plus = chord.find(L'+'); plus != chord.npos; plus = chord.find(L'+')) {
        const auto modifier = chord.substr(0, plus);
        if (modifier == L"CTRL") binding.mods |= GHOSTTY_MODS_CTRL;
        else if (modifier == L"SHIFT") binding.mods |= GHOSTTY_MODS_SHIFT;
        else if (modifier == L"ALT") binding.mods |= GHOSTTY_MODS_ALT;
        else return std::nullopt;
        chord.remove_prefix(plus + 1);
    }
    if (chord.size() == 1 && ((chord[0] >= L'A' && chord[0] <= L'Z') ||
                             (chord[0] >= L'0' && chord[0] <= L'9'))) binding.key = chord[0];
    for (const auto& [label, key] : namedShortcutKeys)
        if (_wcsicmp(chord.data(), label) == 0) binding.key = key;
    if (chord.size() >= 2 && chord.size() <= 3 && chord.front() == L'F' &&
        chord.find_first_not_of(L"0123456789", 1) == chord.npos) {
        const auto function = std::wcstol(chord.data() + 1, nullptr, 10);
        if (function >= 1 && function <= 24) binding.key = VK_F1 + function - 1;
    }
    if (!binding.key || (!binding.mods && (binding.key < VK_F1 || binding.key > VK_F24))) return std::nullopt;
    return binding;
}

std::vector<ShortcutBinding> readBindings(const Settings& settings, std::wstring* error) {
    std::vector<ShortcutBinding> bindings;
    std::map<std::pair<WPARAM, GhosttyMods>, ShortcutAction> chords;
    for (const auto& [name, chord] : settings) {
        const auto binding = readBinding(name, chord);
        if (!binding) {
            if (error && !findCommand(name)) {
                *error = unknownCommand(name);
                return {};
            }
            if (error) {
                *error = L"Invalid shortcut for [keybindings] " + name + L".";
                return {};
            }
            continue;
        }
        if (error && std::ranges::find(bindings, binding->action, &ShortcutBinding::action) != bindings.end()) {
            *error = L"Duplicate shortcut for " + name + L".";
            return {};
        }
        // Explicit chords may override built-in presets. Two explicit actions
        // cannot claim the same chord when saving or reloading.
        if (error && binding->key) {
            const auto [it, inserted] = chords.try_emplace({binding->key, binding->mods}, binding->action);
            if (!inserted && it->second != binding->action) {
                *error = L"The shortcut for " + name + L" is already assigned.";
                return {};
            }
        }
        bindings.push_back(*binding);
    }
    return bindings;
}

std::optional<ShortcutAction> shortcutFor(const Keymap& style, WPARAM key, GhosttyMods mods) {
    if (style.leftAlt && (mods & GHOSTTY_MODS_ALT_SIDE)) return std::nullopt;
    const auto it = style.lookup.find({key, static_cast<GhosttyMods>(mods & ShortcutModifiers)});
    if (it == style.lookup.end()) return std::nullopt;
    return it->second;
}

std::optional<ShortcutAction> shortcutFor(const Keymap& style, const std::vector<ShortcutBinding>& bindings,
                                          WPARAM key, GhosttyMods mods) {
    if ((mods & GHOSTTY_MODS_ALT_SIDE) && (mods & GHOSTTY_MODS_CTRL)) return std::nullopt;
    for (const auto& binding : bindings)
        if (binding.key == key && binding.mods == (mods & ShortcutModifiers)) return binding.action;
    const auto preset = shortcutFor(style, key, mods);
    if (std::any_of(bindings.begin(), bindings.end(), [&](const ShortcutBinding& item) {
        return item.action == preset;
    })) return std::nullopt;
    return preset;
}

const Keymap* KeymapCatalog::find(const std::wstring& id) const {
    for (const auto& item : entries)
        if (!_wcsicmp(item.key.c_str(), id.c_str())) return &item;
    return nullptr;
}

static std::wstring compileBindings(Keymap& map, const Settings& fields) {
    std::map<Keymap::Chord, ShortcutAction> layer;
    std::set<ShortcutAction> seen;
    for (const auto& [name, value] : fields) {
        const auto command = readBinding(name, L"none");
        if (!command) return unknownCommand(name);
        if (!seen.insert(command->action).second) return L"duplicate command " + name;
        std::erase_if(map.lookup, [&](const auto& pair) { return pair.second == command->action; });
        if (resourceKey(value) == L"none") continue;
        size_t start = 0;
        for (;;) {
            const auto end = value.find(L',', start);
            auto chord = value.substr(start, end - start);
            chord.erase(0, chord.find_first_not_of(L" \t"));
            chord.erase(chord.find_last_not_of(L" \t") + 1);
            const auto binding = readBinding(name, chord);
            if (!binding || !binding->key) return L"invalid binding for " + name;
            if (!layer.emplace(Keymap::Chord{binding->key, binding->mods}, command->action).second)
                return L"duplicate chord " + chord;
            if (end == value.npos) break;
            start = end + 1;
        }
    }
    for (const auto& [key, action] : layer) map.lookup[key] = action;
    map.chords.clear();
    for (const auto& [key, action] : map.lookup) map.chords[action].push_back(key);
    return {};
}

static Keymaps buildKeymaps(const std::filesystem::path& root) {
    auto files = loadResources(L"keymap", root);
    auto catalog = std::make_shared<KeymapCatalog>();
    catalog->errors = std::move(files.errors);
    for (auto& item : files.entries) {
        const auto* parent = catalog->find(item.parent);
        auto map = parent ? *parent : Keymap{};
        map.key = item.id;
        map.label = item.name;
        map.builtin = item.builtin;
        std::wstring error;
        if (!parent && !item.parent.empty()) error = L"invalid parent " + item.parent;
        for (const auto& [key, value] : item.sections[L"behavior"]) {
            if (key == L"link-modifier") {
                const auto chord = readBinding(L"terminal.copy", value + L"+C");
                if (chord) map.link = chord->mods;
                else error = key;
            } else if (key == L"alt-side" && (value == L"left" || value == L"either"))
                map.leftAlt = value == L"left";
            else if (key == L"child-shortcuts" && (value == L"on" || value == L"off"))
                map.childShortcuts = value == L"on";
            else if (key == L"ctrl-wheel" && (value == L"application" || value == L"zoom"))
                map.applicationWheel = value == L"application";
            else error = L"invalid behavior " + key;
        }
        if (error.empty()) error = compileBindings(map, item.sections[L"bindings"]);
        if (error.empty()) catalog->entries.push_back(std::move(map));
        else catalog->errors.push_back(item.path + L": " + error);
    }
    return catalog;
}

Keymaps loadKeymaps(const std::filesystem::path& root) {
    static const auto builtin = buildKeymaps({});
    return root.empty() ? builtin : buildKeymaps(root);
}
}
