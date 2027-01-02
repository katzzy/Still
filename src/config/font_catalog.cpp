#include "font_catalog.h"
#include "config.h"
#include "resources.h"
#include <algorithm>

const FontProfile* FontCatalog::find(const std::wstring& id) const {
    for (const auto& profile : profiles)
        if (!_wcsicmp(id.c_str(), profile.key.c_str())) return &profile;
    return nullptr;
}

static Fonts buildFonts(const std::filesystem::path& root) {
    namespace fs = std::filesystem;
    auto files = still::loadResources(L"font", root);
    auto catalog = std::make_shared<FontCatalog>();
    catalog->errors = std::move(files.errors);
    for (const auto& item : files.entries) {
        const auto* parent = catalog->find(item.parent.empty() ? L"default" : item.parent);
        if (!parent && !item.parent.empty()) {
            catalog->errors.push_back(item.path + L": invalid parent " + item.parent);
            continue;
        }
        auto profile = parent ? *parent : FontProfile{};
        profile.key = item.id;
        profile.label = item.name;
        profile.family = item.get(L"font", L"family", profile.family);
        const auto size = item.get(L"font", L"size", std::to_wstring(profile.size));
        const auto ligatures = item.get(L"font", L"ligatures", profile.ligatures ? L"on" : L"off");
        wchar_t* end = nullptr;
        const auto points = std::wcstol(size.c_str(), &end, 10);
        if (*end || points < MinFontPoints || points > MaxFontPoints || profile.family.empty() ||
            (ligatures != L"on" && ligatures != L"off" && ligatures != L"true" && ligatures != L"false")) {
            catalog->errors.push_back(item.path + L": invalid family, size or ligatures");
            continue;
        }
        profile.size = points;
        profile.ligatures = ligatures == L"true" || ligatures == L"on";
        const auto names = item.get(L"font", L"fallback");
        if (!names.empty()) {
            profile.fallback.clear();
            size_t start = 0;
            while (start < names.size() && profile.fallback.size() < 32) {
                const auto comma = names.find(L',', start);
                auto name = names.substr(start, comma - start);
                name.erase(0, name.find_first_not_of(L" \t"));
                name.erase(name.find_last_not_of(L" \t") + 1);
                if (!name.empty()) profile.fallback.push_back(name);
                if (comma == names.npos) break;
                start = comma + 1;
            }
        }
        if (std::ranges::find(profile.fallback, DefaultTerminalFont) == profile.fallback.end())
            profile.fallback.emplace_back(DefaultTerminalFont);
        catalog->profiles.push_back(std::move(profile));
    }
    if (!catalog->find(L"default"))
        catalog->profiles.push_back({L"default", L"Default", DefaultTerminalFont, {DefaultTerminalFont}});
    if (root.empty()) return catalog;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(ConfigPaths{root}.fonts(), ec), end; !ec && it != end; it.increment(ec)) {
        if (it.depth() >= 1) it.disable_recursion_pending();
        const auto extension = still::resourceKey(it->path().extension().wstring());
        if ((extension == L".ttf" || extension == L".otf") && it->is_regular_file(ec)) {
            const auto modified = it->last_write_time(ec);
            if (!ec) catalog->files.emplace_back(it->path(), modified);
        }
        if (ec || catalog->files.size() >= 128) break;
    }
    std::ranges::sort(catalog->files);
    return catalog;
}

Fonts loadFonts(const std::filesystem::path& root) {
    static const auto builtin = buildFonts({});
    return root.empty() ? builtin : buildFonts(root);
}
