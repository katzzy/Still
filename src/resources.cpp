#include "resources.h"
#include "config.h"

#include <algorithm>
#include <fstream>
#include <set>

namespace still {
namespace fs = std::filesystem;

std::wstring resourceKey(std::wstring value) {
    for (auto& c : value)
        if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
    return value;
}

std::wstring PresetSource::get(const std::wstring& section, const std::wstring& key, std::wstring fallback) const {
    if (auto it = sections.find(section); it != sections.end())
        for (const auto& [field, value] : it->second)
            if (field == key) return value;
    return fallback;
}

const PresetSource* ResourceCatalog::find(const std::wstring& id) const {
    const auto key = resourceKey(id);
    for (const auto& item : entries)
        if (item.id == key) return &item;
    return nullptr;
}

ResourceCatalog loadResources(const std::wstring& kind, const fs::path& root) {
    ResourceCatalog result;
    std::vector<PresetSource> pending;
    std::set<std::wstring> ids;
    const auto add = [&](std::wstring path, std::string bytes, bool builtin) {
        const auto fail = [&](std::wstring reason) { result.errors.push_back(path + L": " + reason); };
        std::wstring error;
        if (!bytes.starts_with("\xef\xbb\xbf") && !bytes.starts_with("\xff\xfe"))
            bytes.insert(0, "\xef\xbb\xbf");
        auto doc = decodeConfigDocument(std::move(bytes), error);
        if (!doc) return fail(error);
        PresetSource item;
        item.path = path;
        item.builtin = builtin;
        for (auto& [section, fields] : doc->readSections(error, true)) {
            std::set<std::wstring> keys;
            for (auto& [key, value] : fields) {
                key = resourceKey(key);
                if (!keys.insert(key).second) return fail(L"Duplicate key " + key);
            }
            item.sections.emplace(resourceKey(section), std::move(fields));
        }
        if (!error.empty()) return fail(error);
        if (item.get(kind, L"version") != L"1") return fail(L"Expected [" + kind + L"] version = 1");
        item.id = resourceKey(item.get(kind, L"id"));
        item.parent = resourceKey(item.get(kind, L"extends"));
        item.name = item.get(kind, L"name", item.id);
        if (item.id.empty() || item.id.size() > 80 ||
            item.id.find_first_not_of(L"abcdefghijklmnopqrstuvwxyz0123456789-_.") != std::wstring::npos)
            return fail(L"Invalid id");
        if (!ids.insert(item.id).second) return fail(L"Duplicate id " + item.id);
        pending.push_back(std::move(item));
    };
    static constexpr struct { const wchar_t* path; const char* data; } embedded[] = {
#include "embedded_presets.inc"
        {nullptr, nullptr}
    };
    const auto folder = kind + L"s";
    for (const auto& entry : embedded)
        if (entry.path && std::wstring_view(entry.path).starts_with(folder + L"/"))
            add(entry.path, entry.data, true);
    if (!root.empty()) {
        std::error_code ec;
        std::vector<fs::path> paths;
        for (fs::directory_iterator it(root / folder, ec), end; !ec && it != end; it.increment(ec)) {
            if (resourceKey(it->path().extension().wstring()) == L".ini" && it->is_regular_file(ec))
                paths.push_back(it->path());
            if (paths.size() == 256 || ec) break;
        }
        if (ec && ec != std::errc::no_such_file_or_directory)
            result.errors.push_back(L"Cannot enumerate " + (root / folder).wstring());
        std::ranges::sort(paths);
        size_t remaining = 4 * 1024 * 1024;
        for (const auto& path : paths) {
            std::ifstream file(path, std::ios::binary | std::ios::ate);
            const std::streamoff length = file.tellg();
            if (length < 0 || length > 65536 || static_cast<size_t>(length) > remaining) {
                result.errors.push_back(path.wstring() + L": unreadable or too large");
                continue;
            }
            remaining -= static_cast<size_t>(length);
            std::string bytes(static_cast<size_t>(length), '\0');
            if (file.seekg(0).read(bytes.data(), length)) add(path.wstring(), std::move(bytes), false);
            else result.errors.push_back(path.wstring() + L": incomplete read");
        }
    }
    while (!pending.empty()) {
        const auto before = pending.size();
        std::erase_if(pending, [&](PresetSource& item) {
            if (!item.parent.empty() && !result.find(item.parent)) return false;
            result.entries.push_back(std::move(item));
            return true;
        });
        if (pending.size() == before) {
            for (const auto& item : pending)
                result.errors.push_back(item.path + L": missing or cyclic extends = " + item.parent);
            break;
        }
    }
    return result;
}
}
