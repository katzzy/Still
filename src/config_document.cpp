#include "config.h"
#include "win32_resource.h"

#include <bcrypt.h>
#include <algorithm>
#include <filesystem>
#include <map>

namespace {
constexpr DWORD MaxConfigBytes = 1024 * 1024;

std::wstring_view trim(std::wstring_view text) {
    const auto first = text.find_first_not_of(L" \t");
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(L" \t") - first + 1);
}

bool equals(std::wstring_view a, std::wstring_view b) {
    return a.size() == b.size() && (a.empty() || CompareStringOrdinal(a.data(), static_cast<int>(a.size()),
               b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL);
}

bool profileSection(std::wstring_view section) {
    return equals(section.substr(0, 8), L"profile:");
}

bool environmentSection(std::wstring_view section) {
    return equals(section.substr(0, 12), L"environment:");
}

bool lastWins(std::wstring_view section) {
    return profileSection(section) || environmentSection(section);
}

bool keyMatches(std::wstring_view a, std::wstring_view b, bool environment) {
    if (!environment) return equals(a, b);
    return a.size() == b.size() && (a.empty() || _wcsnicmp(a.data(), b.data(), a.size()) == 0);
}

struct ConfigNameLess {
    bool environment = false;

    bool operator()(std::wstring_view a, std::wstring_view b) const {
        if (a.empty() || b.empty()) return a.size() < b.size();
        if (environment) {
            const auto comparison = _wcsnicmp(a.data(), b.data(), std::min(a.size(), b.size()));
            return comparison ? comparison < 0 : a.size() < b.size();
        }
        return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()),
                                    TRUE) == CSTR_LESS_THAN;
    }
};

struct Line {
    size_t start, end, valueStart = 0, valueEnd = 0;
    std::wstring_view section, key, value;
    bool header = false, malformed = false;
};

std::vector<Line> lines(std::wstring_view text) {
    std::vector<Line> result;
    std::wstring_view section;
    for (size_t start = 0; start < text.size();) {
        const auto separator = text.find_first_of(L"\r\n", start);
        const auto limit = separator == text.npos ? text.size() : separator;
        auto end = limit;
        if (end < text.size() && text[end] == L'\r') ++end;
        if (end < text.size() && text[end] == L'\n') ++end;
        const auto content = trim(text.substr(start, limit - start));
        Line line{start, end};
        if (content.starts_with(L'[') && content.find(L']') != content.npos) {
            section = trim(content.substr(1, content.find(L']') - 1));
            line.header = true;
            line.malformed = section.empty();
        } else if (!content.empty() && !content.starts_with(L';') && !content.starts_with(L'#')) {
            if (const auto equal = content.find(L'='); equal != content.npos) {
                line.key = trim(content.substr(0, equal));
                auto raw = trim(content.substr(equal + 1));
                line.valueStart = raw.empty() ? static_cast<size_t>(content.data() - text.data()) + equal + 1 :
                                                static_cast<size_t>(raw.data() - text.data());
                line.valueEnd = line.valueStart + raw.size();
                // The old scalar API unquoted [terminal] values. Section reads kept literal quotes.
                if (equals(section, L"terminal") && raw.size() >= 2 &&
                    (raw.front() == L'"' || raw.front() == L'\'') && raw.front() == raw.back())
                    raw = raw.substr(1, raw.size() - 2);
                line.value = raw;
            }
            line.malformed = content.starts_with(L'[') || line.key.empty();
        }
        line.section = section;
        result.push_back(line);
        start = end;
    }
    return result;
}

const Line* effectiveLine(const std::vector<Line>& entries, std::wstring_view section, std::wstring_view key) {
    const bool last = lastWins(section);
    const bool environment = environmentSection(section);
    const Line* match = nullptr;
    for (const auto& line : entries) {
        if (line.key.empty() || !equals(line.section, section) || !keyMatches(line.key, key, environment)) continue;
        if (!last) return &line;
        match = &line;
    }
    return match;
}

void keepEffective(Settings& values, std::wstring_view section) {
    const bool environment = environmentSection(section);
    const bool last = profileSection(section) || environment;
    std::map<std::wstring_view, size_t, ConfigNameLess> positions{ConfigNameLess{environment}};
    std::vector<bool> keep(values.size(), true);
    for (size_t i = 0; i < values.size(); ++i) {
        const auto [it, inserted] = positions.try_emplace(values[i].first, i);
        if (inserted) continue;
        keep[last ? it->second : i] = false;
        if (last) it->second = i;
    }
    size_t i = 0;
    std::erase_if(values, [&](const auto&) { return !keep[i++]; });
}

std::string encode(const ConfigDocument& document) {
    if (!document.exists || document.bytes.starts_with("\xff\xfe")) {
        std::string bytes = "\xff\xfe";
        bytes.append(reinterpret_cast<const char*>(document.text.data()), document.text.size() * sizeof(wchar_t));
        return bytes;
    }
    if (document.bytes.starts_with("\xef\xbb\xbf")) return "\xef\xbb\xbf" + narrow(document.text);
    if (document.text.empty()) return {};
    BOOL replaced = FALSE;
    const int length = static_cast<int>(document.text.size());
    const auto size = WideCharToMultiByte(CP_ACP, 0, document.text.data(), length, nullptr, 0, nullptr,
                                          GetACP() == CP_UTF8 ? nullptr : &replaced);
    if (!size || replaced) return {};
    std::string bytes(size, '\0');
    WideCharToMultiByte(CP_ACP, 0, document.text.data(), length, bytes.data(), size, nullptr, nullptr);
    return bytes;
}

bool fileExists(const std::wstring& path) {
    const auto attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

std::optional<std::wstring> temporaryConfigPath(const std::wstring& path, std::wstring_view extension = L".tmp") {
    ULONGLONG nonce{};
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&nonce), sizeof(nonce),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) return std::nullopt;
    return configFilePath((path + L"." + std::to_wstring(nonce)).append(extension));
}

#ifdef STILL_WINDOW_TESTS
thread_local void (*beforeConfigReplace)(const std::wstring&) = nullptr;
#endif

struct ConfigMutex {
    still::Win32Handle handle{CreateMutexW(nullptr, FALSE, L"Local\\StillTerminal.ConfigWrite")};
    bool owned = false;
    ~ConfigMutex() { if (owned) ReleaseMutex(handle.get()); }
};
}

Settings ConfigDocument::section(std::wstring_view name) const {
    Settings values;
    for (const auto& line : lines(text))
        if (!line.key.empty() && equals(line.section, name)) values.emplace_back(line.key, line.value);
    if (lastWins(name)) keepEffective(values, name);
    return values;
}

std::vector<std::pair<std::wstring, Settings>> ConfigDocument::readSections(std::wstring& error, bool strict) const {
    std::vector<std::pair<std::wstring, Settings>> sections;
    std::map<std::wstring_view, size_t, ConfigNameLess> positions;
    size_t number = 0;
    for (const auto& line : lines(text)) {
        ++number;
        if (strict && line.malformed) {
            error = L"Malformed setting in config.ini at line " + std::to_wstring(number) + L".";
            return {};
        }
        if (line.section.empty() || (!line.header && line.key.empty())) continue;
        const auto [it, inserted] = positions.try_emplace(line.section, sections.size());
        if (inserted) sections.emplace_back(line.section, Settings{});
        if (!line.key.empty()) sections[it->second].second.emplace_back(line.key, line.value);
    }
    for (auto& [name, values] : sections) {
        if (lastWins(name) || equals(name, L"terminal"))
            keepEffective(values, name);
    }
    return sections;
}

std::optional<std::wstring> ConfigDocument::value(std::wstring_view name, std::wstring_view key) const {
    const auto entries = lines(text);
    if (const auto* line = effectiveLine(entries, name, key)) return std::wstring(line->value);
    return std::nullopt;
}

void ConfigDocument::set(const ConfigEdit& edit) {
    auto entries = lines(text);
    const std::wstring_view newline = text.find(L"\r\n") != text.npos || text.find(L'\n') == text.npos ?
                                         L"\r\n" : L"\n";
    std::wstring replacement;
    if (edit.after) {
        replacement = *edit.after;
        if (equals(edit.section, L"terminal") && !replacement.empty() && (trim(replacement) != replacement ||
            (replacement.front() == replacement.back() &&
             (replacement.front() == L'"' || replacement.front() == L'\''))))
            replacement = L'"' + replacement + L'"';
    }
    const auto* effective = edit.after ? effectiveLine(entries, edit.section, edit.key) : nullptr;
    const bool environment = environmentSection(edit.section);
    std::vector<const Line*> matches;
    for (const auto& line : entries)
        if (!line.key.empty() && equals(line.section, edit.section) && keyMatches(line.key, edit.key, environment))
            matches.push_back(&line);
    for (auto it = matches.rbegin(); it != matches.rend(); ++it) {
        const auto& line = **it;
        if (&line == effective) text.replace(line.valueStart, line.valueEnd - line.valueStart, replacement);
        else text.erase(line.start, line.end - line.start);
    }
    if (effective || !edit.after) return;
    auto insertAt = text.size();
    bool inSection = false;
    for (const auto& line : entries) {
        if (!line.header) continue;
        if (inSection) { insertAt = line.start; break; }
        inSection = equals(line.section, edit.section);
    }
    std::wstring addition;
    if (insertAt && text[insertAt - 1] != L'\n' && text[insertAt - 1] != L'\r') addition.append(newline);
    if (!inSection) addition.append(L"[" + edit.section + L"]").append(newline);
    addition.append(edit.key + L"=" + replacement).append(newline);
    text.insert(insertAt, addition);
}

std::optional<ConfigDocument> readConfigDocument(const std::wstring& path, std::wstring& error) {
    error.clear();
    std::string contents;
    still::Win32Handle file(CreateFileW(configFilePath(path).c_str(), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file) {
        const auto code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return ConfigDocument{};
        error = L"Could not read config.ini (Windows error " + std::to_wstring(code) + L").";
        return std::nullopt;
    }
    LARGE_INTEGER size{};
    DWORD count = 0;
    const bool sized = GetFileSizeEx(file.get(), &size) && size.QuadPart >= 0 && size.QuadPart <= MaxConfigBytes;
    if (sized) contents.resize(static_cast<size_t>(size.QuadPart));
    const bool read = sized && ReadFile(file.get(), contents.data(), static_cast<DWORD>(contents.size()),
                                        &count, nullptr) && count == contents.size();
    file.reset();
    if (!read) {
        error = L"Could not read a complete configuration file (limit 1 MiB).";
        return std::nullopt;
    }
    return decodeConfigDocument(std::move(contents), error);
}

std::optional<ConfigDocument> decodeConfigDocument(std::string contents, std::wstring& error) {
    error.clear();
    if (contents.size() > MaxConfigBytes) {
        error = L"Could not read a complete configuration file (limit 1 MiB).";
        return std::nullopt;
    }
    ConfigDocument document;
    document.exists = true;
    document.bytes = std::move(contents);
    std::string_view bytes = document.bytes;
    if (bytes.starts_with("\xff\xfe")) {
        bytes.remove_prefix(2);
        if (bytes.size() % sizeof(wchar_t)) {
            error = L"The UTF-16 configuration file is incomplete.";
            return std::nullopt;
        }
        document.text.resize(bytes.size() / sizeof(wchar_t));
        std::copy(bytes.begin(), bytes.end(), reinterpret_cast<char*>(document.text.data()));
    } else {
        const bool utf8 = bytes.starts_with("\xef\xbb\xbf");
        if (utf8) bytes.remove_prefix(3);
        if (!bytes.empty()) {
            const auto length = static_cast<int>(bytes.size());
            const auto cp = utf8 ? CP_UTF8 : CP_ACP;
            const auto characters = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, bytes.data(), length, nullptr, 0);
            if (!characters) {
                error = L"Could not decode config.ini.";
                return std::nullopt;
            }
            document.text.resize(characters);
            MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, bytes.data(), length, document.text.data(), characters);
        }
    }
    if (document.text.find(L'\0') != document.text.npos) {
        error = L"Unexpected null character in config.ini.";
        return std::nullopt;
    }
    return document;
}

bool ensureConfigFile(const std::wstring& requestedPath) {
    const auto path = configFilePath(requestedPath);
    if (fileExists(path)) return true;
    const auto defaults = defaultConfigText();
    if (!defaults) return false;
    const auto contents = L"\uFEFF" + *defaults;

    std::error_code error;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), error);
    if (error) return false;

    for (int attempt = 0; attempt < 4; ++attempt) {
        const auto temporary = temporaryConfigPath(path);
        if (!temporary) return false;
        still::StagedFile staged(*temporary);
        const auto result = staged.write(std::as_bytes(std::span(contents)));
        if (result == HRESULT_FROM_WIN32(ERROR_FILE_EXISTS)) continue;
        // Publish the complete file without replacing a config created by another process.
        if (SUCCEEDED(result) && MoveFileW(temporary->c_str(), path.c_str())) {
            staged.committed();
            return true;
        }
        break;
    }
    return fileExists(path);
}

bool saveConfigEdits(const std::vector<ConfigEdit>& edits, std::wstring& error, ConfigSave mode,
                     ConfigConflict* conflict, std::wstring (*validate)(const Config&)) {
    error.clear();
    if (edits.empty()) return true;
    const auto path = configFilePath(configPath());
    ConfigMutex lock;
    const auto result = lock.handle ? WaitForSingleObject(lock.handle.get(), 1000) : WAIT_FAILED;
    lock.owned = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
    if (!lock.owned) {
        error = L"Another instance is saving settings. Try again.";
        return false;
    }
    const auto original = readConfigDocument(path, error);
    if (!original) return false;
    auto document = *original;
    if (!original->exists) {
        if (const auto defaults = defaultConfigText()) document.text = *defaults;
        std::error_code createError;
        std::filesystem::create_directories(std::filesystem::path(path).parent_path(), createError);
        if (createError) {
            error = L"Could not create the configuration folder.";
            return false;
        }
    }
    // Shell recovery and installer choices can update their own keys in older configurations.
    const bool checkConflicts = mode == ConfigSave::CheckConflicts;
    const auto originalLines = checkConflicts ? lines(original->text) : std::vector<Line>{};
    for (size_t index = 0; index < edits.size(); ++index) {
        const auto& edit = edits[index];
        if (edit.section.empty() || edit.key.empty() || edit.section.find_first_of(L"\r\n[]") != edit.section.npos ||
            edit.key.find_first_of(L"\r\n=") != edit.key.npos ||
            (edit.after && edit.after->find_first_of(L"\r\n") != edit.after->npos)) {
            error = L"Invalid setting name or value.";
            return false;
        }
        const auto* line = effectiveLine(originalLines, edit.section, edit.key);
        const auto current = line ? std::optional(std::wstring(line->value)) : std::nullopt;
        if (checkConflicts && current != edit.before && current != edit.after) {
            error = L"Config conflict in [" + edit.section + L"] " + edit.key + L".";
            if (conflict) *conflict = {index, current};
            return false;
        }
        document.set(edit);
    }
    if (checkConflicts) {
        const auto config = parseConfig(document, error, true, std::filesystem::path(configPath()).parent_path());
        if (!config) return false;
        if (validate && !(error = validate(*config)).empty()) return false;
    }
    const auto bytes = encode(document);
    if (bytes.empty() || bytes.size() > MaxConfigBytes) {
        error = L"Could not encode the new configuration. Use UTF-16 LE or UTF-8 with a BOM for Unicode settings.";
        return false;
    }
    if (bytes == original->bytes) return true;
    const auto temporary = temporaryConfigPath(path);
    if (!temporary) {
        error = L"Could not prepare a temporary configuration file.";
        return false;
    }
    still::StagedFile staged(*temporary);
    const bool ready = SUCCEEDED(staged.write(std::as_bytes(std::span(bytes))));
    if (!staged.created()) {
        error = L"Could not open a temporary configuration file.";
        return false;
    }
    const auto latest = ready ? readConfigDocument(path, error) : std::nullopt;
    const bool current = latest && latest->exists == original->exists && latest->bytes == original->bytes;
    if (current) {
        if (!original->exists && MoveFileW(temporary->c_str(), path.c_str())) {
            staged.committed();
            return true;
        }
        if (original->exists) {
            const auto backup = temporaryConfigPath(path, L".conflict.bak");
            if (!backup) {
                error = L"Could not prepare a configuration recovery file.";
                return false;
            }
#ifdef STILL_WINDOW_TESTS
            if (const auto hook = std::exchange(beforeConfigReplace, nullptr)) hook(path);
#endif
            if (!ReplaceFileW(path.c_str(), temporary->c_str(), backup->c_str(), 0, nullptr, nullptr)) {
                if (fileExists(*backup)) error = L"Could not replace config.ini. The prior file is at:\r\n" + *backup;
                else error = L"Could not replace config.ini.";
                return false;
            }
            staged.committed();
            const auto displaced = readConfigDocument(*backup, error);
            if (displaced && displaced->exists && displaced->bytes == original->bytes) {
                DeleteFileW(backup->c_str());
                error.clear();
            } else {
                error = L"Still saved your settings. Review the previous file for changes made by another editor:\r\n" +
                        *backup;
            }
            return true;
        }
    }
    if (error.empty()) error = ready && !current ? L"Config.ini changed during save. Try again." :
                                                   L"Could not replace config.ini.";
    return false;
}

#ifdef STILL_WINDOW_TESTS
void setConfigReplaceTestHook(void (*hook)(const std::wstring&)) {
    beforeConfigReplace = hook;
}
#endif
