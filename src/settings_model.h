#pragma once

#include "settings_draft.h"
#include "settings_schema.h"

namespace still {
class SettingsModel : public SettingsDraft {
protected:
    explicit SettingsModel(const Config& active) : theme(active) {}

    Config theme, defaults;
    std::vector<LaunchProfile> detectedProfiles;
    Text selectedProfile;
    bool profilesDetected = false, missingFile = false;

    std::vector<Text> profileNames() const {
        std::vector<Text> names;
        for (const auto& item : theme.profiles) {
            const auto* edit = findEdit(L"profile:" + item.name, L"executable");
            if (!edit || edit->after) names.push_back(item.name);
        }
        for (const auto& edit : edits) {
            if (edit.section.size() <= 8 || _wcsnicmp(edit.section.c_str(), L"profile:", 8) != 0 ||
                !same(edit.key, L"executable") || !edit.after) continue;
            auto name = edit.section.substr(8);
            if (std::ranges::none_of(names, [&](const auto& existing) { return same(name, existing); }))
                names.push_back(std::move(name));
        }
        return names;
    }

    std::vector<Text> availableProfiles() const {
        auto names = profileNames();
        for (const auto& detected : detectedProfiles)
            if (std::ranges::none_of(names, [&](const auto& name) { return same(name, detected.name); }))
                names.push_back(detected.name);
        return names;
    }

    Settings previewValues() const {
        auto values = theme.colorOverrides;
        for (const auto* key : {L"font", L"font-size", L"font-ligatures", L"padding", L"theme"})
            if (!std::wstring_view(key).starts_with(L"font") || !findEdit(L"terminal", L"font-profile"))
                values.emplace_back(key, settings_schema::terminalValue(theme, key));
        for (const auto& edit : edits) {
            if (!same(edit.section, L"terminal")) continue;
            std::erase_if(values, [&](const auto& item) { return same(item.first, edit.key); });
            if (edit.after) values.emplace_back(edit.key, *edit.after);
        }
        return values;
    }

    Text selectedFontProfile() const {
        if (const auto* edit = findEdit(Text(settings_schema::TerminalSection), L"font-profile"))
            return edit->after.value_or(L"default");
        return theme.fontProfile;
    }

    Text defaultLaunch() const {
        auto value = draftValue(Text(settings_schema::TerminalSection), L"default-profile").value_or(L"");
        return value.empty() ? draftValue(Text(settings_schema::TerminalSection), L"shell").value_or(shellKey(defaults.shell)) : value;
    }

    void setLaunch(const Text& value) {
        if (auto shell = parseShell(value); shell && !draftValue(L"profile:" + value, L"executable")) {
            editValue(Text(settings_schema::TerminalSection), L"shell", shellKey(*shell));
            editValue(Text(settings_schema::TerminalSection), L"default-profile", std::nullopt);
        } else editValue(Text(settings_schema::TerminalSection), L"default-profile", value);
    }

    Text profileKey(const Text& name) const {
        if (std::ranges::any_of(profileNames(), [&](const auto& entry) { return same(entry, name); })) return name;
        for (const auto& item : detectedProfiles)
            if (item.shell && same(item.name, name)) return shellKey(*item.shell);
        return name;
    }

    Settings effectiveEnvironment() const {
        return draftSection(L"environment:" + selectedProfile);
    }

    void transferProfile(const Text& old, const Text& name, bool remove) {
        for (const Text& prefix : {Text(L"profile:"), Text(L"environment:")}) {
            const auto previous = prefix + old;
            for (const auto& [key, value] : draftSection(previous)) {
                if (!name.empty()) editValue(prefix + name, key, value);
                if (remove) editValue(previous, key, std::nullopt);
            }
        }
    }
};
}
