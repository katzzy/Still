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
        Line line;
        if (content.starts_with(L'[') && content.find(L']') != content.npos) {
            section = trim(content.substr(1, content.find(L']') - 1));
            line.header = true;
            line.malformed = section.empty();
        } else if (!content.empty() && !content.starts_with(L';') && !content.starts_with(L'#')) {
            if (const auto equal = content.find(L'='); equal != content.npos) {
                line.key = trim(content.substr(0, equal));
                auto raw = trim(content.substr(equal + 1));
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

ConfigSections IniDocument::readSections(std::wstring& error, bool strict, bool collapse) const {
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
    if (!collapse) return sections;
    for (auto& [name, values] : sections) {
        if (lastWins(name) || equals(name, L"terminal"))
            keepEffective(values, name);
    }
    return sections;
}

static std::optional<std::string> readConfigBytes(const std::wstring& path, std::wstring& error) {
    error.clear();
    std::string contents;
    still::Win32Handle file(CreateFileW(configFilePath(path).c_str(), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file) {
        const auto code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return {};
        error = L"Could not read configuration (Windows error " + std::to_wstring(code) + L").";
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
    return contents;
}

std::optional<ConfigDocument> readConfigDocument(const std::wstring& path, std::wstring& error) {
    auto bytes = readConfigBytes(path, error);
    if (bytes) return decodeConfigDocument(std::move(*bytes), error);
    if (error.empty()) return ConfigDocument{};
    return {};
}

std::optional<IniDocument> ConfigImport::readSource(std::wstring& error) {
    std::error_code ec;
    if (std::filesystem::equivalent(configFilePath(source), configFilePath(configPath()), ec)) {
        error = L"Select the original INI file, not the current configuration.";
        return {};
    }
    auto bytes = readConfigBytes(source, error);
    if (!bytes || bytes->empty()) {
        if (error.empty()) error = L"Select a non-empty INI file.";
        return {};
    }
    sourceBytes = *bytes;
    return decodeIniDocument(std::move(*bytes), error);
}

std::optional<IniDocument> decodeIniDocument(std::string contents, std::wstring& error) {
    error.clear();
    if (contents.size() > MaxConfigBytes) {
        error = L"Could not read a complete configuration file (limit 1 MiB).";
        return std::nullopt;
    }
    IniDocument document;
    std::string_view bytes = contents;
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
            const auto cp = utf8 || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), length, nullptr, 0)
                ? CP_UTF8 : CP_ACP;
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
    const auto contents = narrow(*defaults);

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

static bool saveEdits(const std::vector<ConfigEdit>& edits, std::wstring& error, ConfigSave mode,
                     ConfigConflict* conflict, std::wstring (*validate)(const Config&), const ConfigImport* plan) {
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
    if (plan) {
        const auto source = readConfigBytes(plan->source, error);
        if (!source || *source != plan->sourceBytes || plan->original.exists != original->exists ||
            plan->original.bytes != original->bytes) {
            error = L"Files changed since preview. Review the import again.";
            return false;
        }
    }
    auto document = *original;
    if (!original->exists) {
        if (const auto defaults = defaultConfigText(); !plan && defaults) {
            auto initial = decodeConfigDocument(narrow(*defaults), error);
            if (!initial) return false;
            document = std::move(*initial);
        }
        std::error_code createError;
        std::filesystem::create_directories(std::filesystem::path(path).parent_path(), createError);
        if (createError) {
            error = L"Could not create the configuration folder.";
            return false;
        }
    }
    // Explicit installer and shell choices have no settings draft to compare against.
    const bool checkConflicts = mode == ConfigSave::CheckConflicts;
    for (size_t index = 0; index < edits.size(); ++index) {
        const auto& edit = edits[index];
        if (edit.section.empty() || edit.key.empty() || edit.section.find_first_of(L"\r\n[]") != edit.section.npos ||
            edit.key.find_first_of(L"\r\n=") != edit.key.npos ||
            (edit.after && edit.after->find_first_of(L"\r\n") != edit.after->npos)) {
            error = L"Invalid setting name or value.";
            return false;
        }
        const auto current = original->value(edit.section, edit.key);
        if (checkConflicts && current != edit.before && current != edit.after) {
            error = L"Config conflict in [" + edit.section + L"] " + edit.key + L".";
            if (const auto* field = original->find(edit.section, edit.key))
                error += L" Line " + std::to_wstring(field->line) + L", column " + std::to_wstring(field->column) + L".";
            if (conflict) *conflict = {index, current};
            return false;
        }
    }
    auto updated = document.edited(edits, error);
    if (!updated) return false;
    document = std::move(*updated);
    // Setup validates its own choices before the delay-loaded terminal DLLs are installed.
    if (checkConflicts) {
        const auto config = parseConfig(document, error, true, configPaths().root);
        if (!config) return false;
        if (validate && !(error = validate(*config)).empty()) return false;
    }
    const auto& bytes = document.bytes;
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
#ifdef STILL_WINDOW_TESTS
    if (plan && ready) {
        if (const auto hook = std::exchange(beforeConfigReplace, nullptr)) hook(path);
    }
#endif
    const auto latest = ready ? readConfigDocument(path, error) : std::nullopt;
    const bool current = latest && latest->exists == original->exists && latest->bytes == original->bytes;
    if (current) {
        if (!original->exists && MoveFileW(temporary->c_str(), path.c_str())) {
            staged.committed();
            return true;
        }
        if (original->exists) {
            const auto backup = temporaryConfigPath(path, plan ? L".import.bak" : L".conflict.bak");
            if (!backup) {
                error = L"Could not prepare a configuration recovery file.";
                return false;
            }
#ifdef STILL_WINDOW_TESTS
            if (const auto hook = std::exchange(beforeConfigReplace, nullptr)) hook(path);
#endif
            if (!ReplaceFileW(path.c_str(), temporary->c_str(), backup->c_str(), 0, nullptr, nullptr)) {
                if (!fileExists(path) && fileExists(*backup)) MoveFileW(backup->c_str(), path.c_str());
                if (fileExists(*backup)) error = L"Could not replace config.toml. The prior file is at:\r\n" + *backup;
                else error = L"Could not replace config.toml.";
                return false;
            }
            staged.committed();
            const auto displaced = readConfigDocument(*backup, error);
            if (displaced && displaced->exists && displaced->bytes == original->bytes) {
                // Never replace a selected INI, even if it was named config.toml.bak.
                if (plan) {
                    error = L"Imported settings. Backup: " + *backup;
                    return true;
                }
                const auto last = path + L".bak";
                if (!MoveFileExW(backup->c_str(), last.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                    error = L"Previous settings retained at " + *backup;
                    return true;
                }
                error.clear();
            } else {
                error = L"Still saved your settings. Review the previous file for changes made by another editor:\r\n" +
                        *backup;
            }
            return true;
        }
    }
    if (error.empty()) error = ready && !current ? L"config.toml changed during save. Try again." :
                                                   L"Could not replace config.toml.";
    return false;
}

bool saveConfigEdits(const std::vector<ConfigEdit>& edits, std::wstring& error, ConfigSave mode,
                     ConfigConflict* conflict, std::wstring (*validate)(const Config&)) {
    return saveEdits(edits, error, mode, conflict, validate, nullptr);
}

bool confirmConfigImport(const ConfigImport& plan, std::wstring& error, std::wstring (*validate)(const Config&)) {
    if (!plan.ready || plan.edits.empty()) {
        error = L"No valid settings to import.";
        return false;
    }
    return saveEdits(plan.edits, error, ConfigSave::CheckConflicts, nullptr, validate, &plan);
}

#ifdef STILL_WINDOW_TESTS
void setConfigReplaceTestHook(void (*hook)(const std::wstring&)) {
    beforeConfigReplace = hook;
}
#endif
