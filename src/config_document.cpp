#include "config.h"
#include "terminal_runtime.h"

#include <bcrypt.h>
#include <algorithm>
#include <filesystem>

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

struct ConfigMutex {
    HANDLE handle = nullptr;
    bool owned = false;
    ~ConfigMutex() { if (owned) ReleaseMutex(handle); if (handle) CloseHandle(handle); }
};
}

Settings ConfigDocument::section(std::wstring_view name) const {
    Settings values;
    for (const auto& line : lines(text))
        if (!line.key.empty() && equals(line.section, name)) values.emplace_back(line.key, line.value);
    return values;
}

std::wstring ConfigDocument::syntaxError() const {
    size_t number = 0;
    for (const auto& line : lines(text)) {
        ++number;
        if (line.malformed) return L"Malformed setting in config.ini at line " + std::to_wstring(number) + L".";
    }
    return {};
}

std::vector<std::wstring> ConfigDocument::sections() const {
    std::vector<std::wstring> names;
    for (const auto& line : lines(text))
        if (line.header && std::ranges::none_of(names, [&](const auto& name) { return equals(name, line.section); }))
            names.emplace_back(line.section);
    return names;
}

std::optional<std::wstring> ConfigDocument::value(std::wstring_view name, std::wstring_view key) const {
    for (const auto& line : lines(text))
        if (equals(line.section, name) && equals(line.key, key)) return std::wstring(line.value);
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
    // Edit the effective occurrence and remove duplicates when resetting a key.
    std::vector<std::pair<size_t, size_t>> removals;
    for (const auto& line : entries) {
        if (!equals(line.section, edit.section) || !equals(line.key, edit.key)) continue;
        if (edit.after) {
            text.replace(line.valueStart, line.valueEnd - line.valueStart, replacement);
            return;
        }
        removals.emplace_back(line.start, line.end - line.start);
    }
    for (auto it = removals.rbegin(); it != removals.rend(); ++it) text.erase(it->first, it->second);
    if (!edit.after) return;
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
    ConfigDocument document;
    still::Win32Handle file;
    file.value = CreateFileW(configFilePath(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                  OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file.value == INVALID_HANDLE_VALUE) {
        const auto code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return document;
        error = L"Could not read config.ini (Windows error " + std::to_wstring(code) + L").";
        return std::nullopt;
    }
    LARGE_INTEGER size{};
    DWORD count = 0;
    const bool sized = GetFileSizeEx(file.value, &size) && size.QuadPart >= 0 && size.QuadPart <= MaxConfigBytes;
    if (sized) document.bytes.resize(static_cast<size_t>(size.QuadPart));
    const bool read = sized && ReadFile(file.value, document.bytes.data(), static_cast<DWORD>(document.bytes.size()),
                                        &count, nullptr) && count == document.bytes.size();
    file.reset();
    if (!read) {
        error = L"Could not read a complete configuration file (limit 1 MiB).";
        return std::nullopt;
    }
    document.exists = true;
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

bool saveConfigEdits(const std::vector<ConfigEdit>& edits, std::wstring& error, ConfigSave mode,
                     ConfigConflict* conflict) {
    error.clear();
    if (edits.empty()) return true;
    const auto path = configFilePath(configPath());
    ConfigMutex lock;
    lock.handle = CreateMutexW(nullptr, FALSE, L"Local\\StillTerminal.ConfigWrite");
    const auto result = lock.handle ? WaitForSingleObject(lock.handle, 1000) : WAIT_FAILED;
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
    for (size_t index = 0; index < edits.size(); ++index) {
        const auto& edit = edits[index];
        if (edit.section.empty() || edit.key.empty() || edit.section.find_first_of(L"\r\n[]") != edit.section.npos ||
            edit.key.find_first_of(L"\r\n=") != edit.key.npos ||
            (edit.after && edit.after->find_first_of(L"\r\n") != edit.after->npos)) {
            error = L"Invalid setting name or value.";
            return false;
        }
        const auto current = original->value(edit.section, edit.key);
        if (mode == ConfigSave::CheckConflicts && current != edit.before && current != edit.after) {
            error = L"Config conflict in [" + edit.section + L"] " + edit.key + L".";
            if (conflict) *conflict = {index, current};
            return false;
        }
        document.set(edit);
    }
    if (mode != ConfigSave::Legacy && !parseConfig(document, error)) return false;
    const auto bytes = encode(document);
    if (bytes.empty() || bytes.size() > MaxConfigBytes) {
        error = L"Could not encode the new configuration. Use UTF-16 LE or UTF-8 with a BOM for Unicode settings.";
        return false;
    }
    if (bytes == original->bytes) return true;
    ULONGLONG nonce{};
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&nonce), sizeof(nonce), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        error = L"Could not prepare a temporary configuration file.";
        return false;
    }
    const auto temporary = path + L"." + std::to_wstring(nonce) + L".tmp";
    const auto file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = L"Could not open a temporary configuration file.";
        return false;
    }
    DWORD written = 0;
    const bool ready = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
                       written == bytes.size() && FlushFileBuffers(file);
    CloseHandle(file);
    const auto latest = ready ? readConfigDocument(path, error) : std::nullopt;
    const bool current = latest && latest->exists == original->exists && latest->bytes == original->bytes;
    if (current && (original->exists ? ReplaceFileW(path.c_str(), temporary.c_str(), nullptr, 0, nullptr, nullptr) :
                                      MoveFileW(temporary.c_str(), path.c_str()))) return true;
    DeleteFileW(temporary.c_str());
    if (error.empty()) error = ready && !current ? L"Config.ini changed during save. Try again." :
                                                   L"Could not replace config.ini.";
    return false;
}
