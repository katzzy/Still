#pragma once

#include "theme.h"
#include <filesystem>
#include <map>

namespace still {
struct PresetSource {
    std::wstring id, name, parent, path;
    bool builtin = false;
    std::map<std::wstring, Settings> sections;
    std::wstring get(const std::wstring& section, const std::wstring& key,
                     std::wstring fallback = {}) const;
};

std::wstring resourceKey(std::wstring value);
struct ResourceCatalog {
    std::vector<PresetSource> entries;
    std::vector<std::wstring> errors;
    const PresetSource* find(const std::wstring& id) const;
};

// Parents precede children. Invalid files never mask a valid built-in.
ResourceCatalog loadResources(const std::wstring& kind, const std::filesystem::path& root);
}
