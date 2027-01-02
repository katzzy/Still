#include "config.h"
#include "setting_limits.h"
#include "resources.h"

#define TOML_MAX_NESTED_VALUES 32
#pragma warning(push)
// In toml++ 3.4.0 node_deep_equality returns for equal pointers and mismatched nullness
// before dereferencing either node. MSVC analysis misses the latter check.
// parse_integer validates the first digit before filling digits[0] in the loop.
#pragma warning(disable: 5311 6011 28199)
#include "../../third_party/tomlplusplus/toml.hpp"
#pragma warning(pop)

#include <algorithm>
#include <map>

namespace {
using Text = std::wstring;
using View = std::wstring_view;
enum class Kind { String, Boolean, Integer };
struct Setting {
    View table;
    Kind kind = Kind::String;
};

bool same(View a, View b) {
    return a.size() == b.size() && !a.empty() &&
        CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

std::optional<Setting> schema(const Text& key) {
    if (key == L"theme" || isThemeColorKey(key)) return Setting{L"appearance"};
    if (key == L"font" || key == L"font-profile") return Setting{L"font"};
    if (key == L"font-ligatures") return Setting{L"font", Kind::Boolean};
    if (key == L"shortcut-style") return Setting{L"keybindings"};
    if (key == L"confirm-close-surface" || key == L"tab-title") return Setting{L"window"};
    if (key == L"allow-window-resize") return Setting{L"window", Kind::Boolean};
    if (settingRange(key.c_str()))
        return Setting{key == L"padding" ? L"window" : key == L"font-size" ? L"font" : L"terminal", Kind::Integer};
    for (auto name : {L"bash", L"shell", L"default-profile", L"directory", L"answerback",
                      L"clipboard-read", L"clipboard-write", L"update-channel"})
        if (key == name) return Setting{L"terminal"};
    for (auto name : {L"scrollback-compression", L"scroll-on-input", L"kitty-image-previews",
                      L"shell-integration", L"shell-integration-cursor", L"pwsh-auto-cd", L"pwsh-zoxide",
                      L"bell", L"long-command-notifications", L"title-report", L"check-for-updates"})
        if (key == name) return Setting{L"terminal", Kind::Boolean};
    return {};
}

bool profileKey(View key) {
    return key == L"arguments" || key == L"directory" || key == L"executable" ||
           key == L"clipboard-read" || key == L"clipboard-write";
}

std::string quote(View value) {
    std::string result = "\"";
    for (const auto ch : narrow(value)) {
        if (ch == '\\' || ch == '"') result += '\\';
        if (static_cast<unsigned char>(ch) < 32 || ch == 127) {
            constexpr char hex[] = "0123456789abcdef";
            result += "\\u00";
            result += hex[(ch >> 4) & 15];
            result += hex[ch & 15];
        } else result += ch;
    }
    return result + '"';
}

Text location(toml::source_position p) {
    return L"config.toml (" + std::to_wstring(p.line) + L", " + std::to_wstring(p.column) + L"): ";
}

// toml++ columns count Unicode scalar values. Keep byte offsets for lossless edits.
struct Source {
    std::string_view bytes;
    std::vector<size_t> starts;
    explicit Source(std::string_view data) : bytes(data), starts{data.starts_with("\xef\xbb\xbf") ? 3u : 0u} {
        for (size_t i = 0; i < bytes.size(); ++i)
            if (bytes[i] == '\n') starts.push_back(i + 1);
    }

    size_t offset(toml::source_position p) const {
        if (!p.line || p.line > starts.size()) return bytes.size();
        auto at = starts[p.line - 1];
        for (size_t i = 1; i < p.column && at < bytes.size(); ++i) {
            ++at;
            while (at < bytes.size() && (bytes[at] & 0xc0) == 0x80) ++at;
        }
        return at;
    }
};

struct Reader {
    ConfigDocument& doc;
    Text& error;
    Source source;

    bool fail(toml::source_position pos, const Text& message) {
        error = location(pos) + message;
        return false;
    }

    bool table(const toml::table& data, const Text& name, const Text& profile = {}) {
        const auto header = data.source().begin;
        const auto start = source.offset(header);
        if (data.is_inline() || start >= doc.bytes.size() || doc.bytes[start] != '[')
            return fail(header, L"Use an explicit table header for " + name + L".");
        const auto eol = doc.bytes.find('\n', start);
        const Text section = profile.empty() ? name : (name == L"environment" ? L"environment:" : L"profile:") + profile;
        doc.tables.emplace_back(section, eol == std::string::npos ? doc.bytes.size() : eol + 1);
        for (const auto& [field, node] : data) {
            auto key = widen(field.str());
            const auto pos = field.source().begin;
            if (key.empty() || key.size() > 256 || key.find_first_of(L"\r\n=") != Text::npos || key.contains(L'\0'))
                return fail(pos, L"Invalid setting name.");
            if (name == L"profiles" && key == L"environment" && node.is_table()) {
                if (!table(*node.as_table(), L"environment", profile)) return false;
                continue;
            }
            Kind kind = Kind::String;
            Text group = L"terminal";
            if (!profile.empty()) {
                group = section;
                if (name != L"environment" && !profileKey(key)) return fail(pos, L"Unknown profile field " + key);
            } else if (name == L"keybindings" && key != L"shortcut-style") {
                const auto* command = still::findCommand(key);
                if (!command || command->context == still::CommandContext::Menu) {
                    const auto* legacy = still::findLegacyCommand(key);
                    return fail(pos, legacy ? L"Replace " + key + L" manually with " + Text(legacy->id) :
                                              L"Unknown command " + key);
                }
                key = command->id;
                group = L"shortcuts";
            } else {
                const auto spec = schema(key);
                if (!spec || spec->table != name) return fail(pos, L"Unknown setting [" + name + L"] " + key);
                kind = spec->kind;
            }
            const auto begin = node.source().begin;
            Text value;
            if (kind == Kind::String && node.is_string()) value = widen(node.as_string()->get());
            else if (kind == Kind::Boolean && node.is_boolean()) value = node.as_boolean()->get() ? L"on" : L"off";
            else if (kind == Kind::Integer && node.is_integer()) {
                const auto n = node.as_integer()->get();
                const auto* range = settingRange(key.c_str());
                if (n < range->minimum || n > range->maximum) return fail(begin, L"Out of range: " + key);
                value = std::to_wstring(n);
            } else return fail(begin, L"Wrong type for " + key);
            if (value.size() > 32767 || value.contains(L'\0') || value.find_first_of(L"\r\n") != Text::npos)
                return fail(begin, L"Invalid or oversized value for " + key);
            if (doc.fields.size() >= 4096 || doc.find(group, key)) return fail(pos, L"Duplicate or excess field " + key);
            doc.fields.push_back({group, key, value, source.offset(pos), source.offset(begin),
                                  source.offset(node.source().end), begin.line, begin.column});
        }
        return true;
    }

    bool read(const toml::table& root) {
        const auto* version = root.get("version");
        if (!version || !version->is_integer() || version->as_integer()->get() != 2)
            return fail(version ? version->source().begin : toml::source_position{1, 1}, L"Expected version = 2.");
        for (const auto& [field, node] : root) {
            const auto name = widen(field.str());
            if (name == L"version") continue;
            const auto pos = field.source().begin;
            if (!node.is_table()) return fail(pos, L"Expected a table for " + name);
            if (name == L"profiles") {
                std::vector<Text> seen;
                for (const auto& [key, profile] : *node.as_table()) {
                    const auto label = widen(key.str());
                    if (!profile.is_table() || label.empty() || label.size() > 128 || label.contains(L'\0') ||
                        label.find_first_of(L"[]\r\n") != Text::npos || seen.size() >= 32 ||
                        std::ranges::any_of(seen, [&](const auto& other) { return same(label, other); }))
                        return fail(key.source().begin, L"Invalid, duplicate or excess profile " + label);
                    seen.push_back(label);
                    if (!table(*profile.as_table(), name, label)) return false;
                    const auto* executable = doc.find(L"profile:" + label, L"executable");
                    if ((!executable || executable->value.empty()) && (!doc.section(L"profile:" + label).empty() ||
                        !doc.section(L"environment:" + label).empty()))
                        return fail(key.source().begin, L"Missing executable for " + label);
                }
            } else {
                if (name != L"terminal" && name != L"appearance" && name != L"window" &&
                    name != L"font" && name != L"keybindings") return fail(pos, L"Unknown table " + name);
                if (!table(*node.as_table(), name)) return false;
            }
        }
        std::ranges::sort(doc.fields, {}, &ConfigDocument::Field::keyStart);
        return true;
    }
};
}

std::optional<ConfigDocument> decodeConfigDocument(std::string bytes, std::wstring& error) {
    error.clear();
    if (bytes.size() > 1024 * 1024 || bytes.contains('\0')) {
        error = L"Expected UTF-8 config.toml up to 1 MiB without null bytes.";
        return {};
    }
    ConfigDocument doc;
    doc.exists = true;
    doc.bytes = std::move(bytes);
    try {
        const auto root = toml::parse(doc.bytes);
        Reader reader{doc, error, Source(doc.bytes)};
        if (!reader.read(root)) return {};
    } catch (const toml::parse_error& ex) {
        error = location(ex.source().begin) + widen(ex.description());
        return {};
    }
    return doc;
}

Text ConfigDocument::Field::location() const {
    return L"config.toml (" + std::to_wstring(line) + L", " + std::to_wstring(column) + L"): ";
}

const ConfigDocument::Field* ConfigDocument::find(View sectionName, View key) const {
    for (const auto& field : fields)
        if (same(field.section, sectionName) && same(field.key, key)) return &field;
    return nullptr;
}

std::optional<Text> ConfigDocument::value(View name, View key) const {
    if (const auto* field = find(name, key)) return field->value;
    return {};
}

Settings ConfigDocument::section(View name) const {
    Settings result;
    for (const auto& field : fields)
        if (same(field.section, name)) result.emplace_back(field.key, field.value);
    return result;
}

ConfigSections ConfigDocument::sections() const {
    ConfigSections result;
    for (const auto& field : fields) {
        auto it = std::ranges::find_if(result, [&](const auto& item) { return same(item.first, field.section); });
        if (it == result.end()) it = result.emplace(result.end(), field.section, Settings{});
        it->second.emplace_back(field.key, field.value);
    }
    return result;
}

std::optional<ConfigDocument> ConfigDocument::edited(const std::vector<ConfigEdit>& edits, Text& error) const {
    struct Change { size_t start, end; std::string text; };
    std::vector<Change> changes;
    std::map<Text, std::string> additions;
    const std::string newline = bytes.contains("\r\n") ? "\r\n" : "\n";
    for (const auto& edit : edits) {
        const auto* previous = find(edit.section, edit.key);
        if (!previous && !edit.after) continue;
        Text table = edit.section;
        Kind kind = Kind::String;
        if (same(table, L"terminal")) {
            const auto spec = schema(edit.key);
            if (!spec) {
                error = L"Unknown setting " + edit.key;
                return {};
            }
            table = spec->table;
            kind = spec->kind;
        } else if (same(table, L"shortcuts")) table = L"keybindings";
        std::string replacement;
        if (edit.after) {
            const auto& value = *edit.after;
            if (kind == Kind::Boolean) {
                if (same(value, L"on")) replacement = "true";
                else if (same(value, L"off")) replacement = "false";
                else { error = L"Expected on or off for " + edit.key; return {}; }
            } else if (kind == Kind::Integer) {
                if (value.empty() || value.find_first_not_of(L"0123456789") != Text::npos) {
                    error = L"Expected an integer for " + edit.key;
                    return {};
                }
                const auto first = value.find_first_not_of(L'0');
                replacement = first == Text::npos ? "0" : narrow(value.substr(first));
            } else replacement = quote(value);
        }
        if (previous) {
            changes.push_back({edit.after ? previous->valueStart : previous->keyStart, previous->end, replacement});
        } else {
            const auto key = edit.key.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")
                == Text::npos ? narrow(edit.key) : quote(edit.key);
            additions[table] += key + " = " + replacement + newline;
        }
    }
    std::string result = exists ? bytes : "version = 2" + newline;
    for (auto& [name, body] : additions) {
        const auto it = std::ranges::find_if(tables, [&](const auto& table) { return same(table.first, name); });
        if (it != tables.end()) {
            if (it->second && bytes[it->second - 1] != '\n') body.insert(0, newline);
            changes.push_back({it->second, it->second, body});
        } else {
            std::string header = narrow(name);
            if (const auto colon = name.find(L':'); colon != Text::npos) {
                const auto profile = name.substr(colon + 1);
                const bool env = same(name.substr(0, colon), L"environment");
                header = "profiles." + quote(profile) + (env ? ".environment" : "");
            }
            result += newline + "[" + header + "]" + newline + body;
        }
    }
    std::ranges::sort(changes, [](const auto& a, const auto& b) {
        return std::tie(a.start, a.end) > std::tie(b.start, b.end);
    });
    size_t limit = bytes.size();
    for (const auto& change : changes) {
        if (change.end > limit || change.start > change.end) {
            error = L"Overlapping configuration edits.";
            return {};
        }
        result.replace(change.start, change.end - change.start, change.text);
        limit = change.start;
    }
    return decodeConfigDocument(std::move(result), error);
}

std::optional<ConfigImport> previewConfigImport(const Text& path, Text& error) {
    ConfigImport plan;
    plan.source = path;
    const auto ini = plan.readSource(error);
    if (!ini) return {};
    auto disk = readConfigDocument(configPath(), error);
    if (!disk) return {};
    plan.original = std::move(*disk);
    const auto sections = ini->readSections(error);
    if (!error.empty()) return {};
    Text mapped, skipped, conflicts;
    bool duplicate = false;
    size_t count = 0;
    for (const auto& [name, entries] : sections) {
        for (const auto& [key, raw] : entries) {
            if (++count > 4096) {
                error = L"The INI contains more than 4096 entries.";
                return {};
            }
            const auto label = L"[" + name + L"] " + key;
            ConfigEdit edit{name, still::resourceKey(key), {}, raw};
            Text target;
            if (same(name, L"terminal")) {
                edit.section = L"terminal";
                if (const auto spec = schema(edit.key)) {
                    target = L"[" + Text(spec->table) + L"] " + edit.key;
                    if (spec->kind == Kind::Boolean) edit.after = still::resourceKey(raw);
                }
            } else if (same(name, L"shortcuts")) {
                auto* command = still::findLegacyCommand(key);
                if (!command) command = still::findCommand(key);
                if (command && command->context != still::CommandContext::Menu) {
                    edit.section = L"shortcuts";
                    edit.key = command->id;
                    target = L"[keybindings] " + edit.key;
                }
            } else if (same(View(name).substr(0, 8), L"profile:") && name.size() > 8 && profileKey(edit.key)) {
                edit.section = L"profile:" + name.substr(8);
                target = L"[profiles." + name.substr(8) + L"] " + edit.key;
            } else if (same(View(name).substr(0, 12), L"environment:") && name.size() > 12) {
                edit.section = L"environment:" + name.substr(12);
                edit.key = key;
                target = L"[profiles." + name.substr(12) + L".environment] " + key;
            }
            if (target.empty()) {
                skipped += label + L"\r\n";
                continue;
            }
            if (std::ranges::any_of(plan.edits, [&](const auto& other) {
                    return same(edit.key, other.key) && same(edit.section, other.section);
                })) {
                conflicts += label + L" (duplicate in source)\r\n";
                duplicate = true;
                continue;
            }
            edit.before = plan.original.value(edit.section, edit.key);
            if (edit.before && edit.before != edit.after) conflicts += target + L" (will replace)\r\n";
            mapped += label + L"  →  " + target;
            if (!edit.section.starts_with(L"environment:"))
                mapped += L" = " + raw;
            mapped += L"\r\n";
            plan.edits.push_back(std::move(edit));
        }
    }
    if (mapped.size() + conflicts.size() + skipped.size() > 256 * 1024) {
        error = L"Import preview exceeds 256 Ki characters. Select a smaller INI file.";
        return {};
    }
    const auto list = [](const Text& entries) { return entries.empty() ? Text(L"None\r\n") : entries; };
    plan.report = path + L"\r\n\r\nMapped\r\n" + list(mapped) + L"\r\nUnsupported (skipped)\r\n" +
                  list(skipped) + L"\r\nConflicts\r\n" + list(conflicts);
    if (duplicate) error = L"Resolve duplicate entries in the source before importing.";
    else if (plan.edits.empty()) error = L"No supported settings found.";
    else if (const auto candidate = plan.original.edited(plan.edits, error)) {
        plan.ready = parseConfig(*candidate, error, true, configPaths().root).has_value();
    }
    if (!plan.ready) plan.report += L"\r\nCannot import. " + error;
    else plan.report += L"\r\nImport these settings into config.toml? Existing settings will be backed up. "
                        L"Custom preset files stay in their original folders.";
    return plan;
}
