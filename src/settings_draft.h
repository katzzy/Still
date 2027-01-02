#pragma once

#include "config.h"
#include <algorithm>

namespace still {
class SettingsDraft {
protected:
    using Text = std::wstring;
    ConfigDocument source;
    std::vector<ConfigEdit> edits;

    static bool same(const Text& a, const Text& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }

    std::optional<Text> draftValue(const Text& section, const Text& key) const {
        if (const auto* edit = findEdit(section, key)) return edit->after;
        return source.value(section, key);
    }

    const ConfigEdit* findEdit(const Text& section, const Text& key) const {
        for (const auto& edit : edits) if (same(edit.section, section) && same(edit.key, key)) return &edit;
        return nullptr;
    }

    void editValue(const Text& section, const Text& key, std::optional<Text> value) {
        auto it = std::ranges::find_if(edits, [&](const auto& edit) {
            return same(edit.section, section) && same(edit.key, key);
        });
        if (it == edits.end()) {
            auto original = source.value(section, key);
            if (original != value) edits.push_back({section, key, std::move(original), std::move(value)});
        } else if (source.value(section, key) == value) {
            edits.erase(it);
        } else {
            it->after = std::move(value);
        }
    }

    const ConfigEdit* refreshSource(const ConfigDocument& latest) {
        source = latest;
        std::erase_if(edits, [&](const auto& edit) { return source.value(edit.section, edit.key) == edit.after; });
        for (const auto& edit : edits)
            if (source.value(edit.section, edit.key) != edit.before) return &edit;
        return nullptr;
    }

    Settings draftSection(const Text& name) const {
        auto data = source.section(name);
        for (const auto& edit : edits) {
            if (!same(edit.section, name)) continue;
            std::erase_if(data, [&](const auto& pair) { return same(pair.first, edit.key); });
            if (edit.after) data.emplace_back(edit.key, *edit.after);
        }
        return data;
    }
};
}
