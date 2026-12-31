#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

struct FontProfile {
    std::wstring key, label, family;
    std::vector<std::wstring> fallback;
    int size = 12;
    bool ligatures = true;
};

struct FontCatalog {
    std::vector<FontProfile> profiles;
    std::vector<std::wstring> errors;
    using File = std::pair<std::filesystem::path, std::filesystem::file_time_type>;
    std::vector<File> files;
    const FontProfile* find(const std::wstring& id) const;
};
using Fonts = std::shared_ptr<const FontCatalog>;
Fonts loadFonts(const std::filesystem::path& root = {});
std::vector<std::wstring> terminalFamilies(const FontCatalog& catalog);
