#include "kitty_image.h"
#include "config.h"
#include "png.h"
#include "terminal_runtime.h"

#include <algorithm>
#include <mutex>

extern "C" {
#include "puff.h"
}

namespace still {
namespace {

bool localPath(std::wstring_view path) {
    if (path.size() < 4 || !((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) ||
        path[1] != L':' || path[2] != L'\\' || path.find_first_of(L":<>\"|?*", 2) != path.npos) return false;
    const wchar_t root[]{path[0], L':', L'\\', L'\0'};
    const auto drive = GetDriveTypeW(root);
    if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE && drive != DRIVE_RAMDISK) return false;
    path.remove_prefix(3);
    while (!path.empty()) {
        const auto component = path.substr(0, path.find(L'\\'));
        if (component.empty() || component.back() == L' ' || component.back() == L'.') return false;
        auto stem = component.substr(0, component.find(L'.'));
        while (!stem.empty() && stem.back() == L' ') stem.remove_suffix(1);
        const auto equals = [&](std::wstring_view needle) {
            return CompareStringOrdinal(stem.data(), static_cast<int>(stem.size()),
                                        needle.data(), static_cast<int>(needle.size()), TRUE) == CSTR_EQUAL;
        };
        if (equals(L"CON") || equals(L"PRN") || equals(L"AUX") || equals(L"NUL") ||
            equals(L"CONIN$") || equals(L"CONOUT$")) return false;
        if (stem.size() == 4 && std::wstring_view(L"123456789\u00b9\u00b2\u00b3").find(stem.back()) != stem.npos) {
            stem.remove_suffix(1);
            if (equals(L"COM") || equals(L"LPT")) return false;
        }
        path.remove_prefix(std::min(path.size(), component.size() + 1));
    }
    return true;
}

bool tempFile(std::wstring_view path) {
    std::wstring directory(32768, L'\0');
    const auto length = GetTempPathW(static_cast<DWORD>(directory.size()), directory.data());
    if (!length || length >= directory.size() || path.size() <= length) return false;
    directory.resize(length);
    return CompareStringOrdinal(directory.data(), static_cast<int>(directory.size()), path.data(),
                                static_cast<int>(directory.size()), TRUE) == CSTR_EQUAL &&
           path.find(L"tty-graphics-protocol", length) != path.npos;
}

}

std::vector<uint8_t> inflateKittyImage(std::span<const uint8_t> input, size_t expected) {
    if (input.size() < 6 || input.size() > ImageBytesPerSession ||
        !expected || expected > ImageBytesPerSession) return {};
    const unsigned header = unsigned{input[0]} * 256 + input[1];
    if ((input[0] & 15) != 8 || (input[0] >> 4) > 7 || header % 31 || (input[1] & 32)) return {};
    auto raw = input.subspan(2, input.size() - 6);
    auto inSize = static_cast<unsigned long>(raw.size());
    auto outSize = static_cast<unsigned long>(expected);
    std::vector<uint8_t> output(expected);
    {
        // The upstream decoder initializes its fixed Huffman table on first use.
        static std::mutex inflateMutex;
        std::lock_guard lock(inflateMutex);
        if (puff(output.data(), &outSize, raw.data(), &inSize) || outSize != expected ||
            inSize != raw.size()) return {};
    }
    unsigned a = 1, b = 0;
    for (const auto byte : output) {
        a = (a + byte) % 65521;
        b = (b + a) % 65521;
    }
    unsigned checksum = 0;
    for (const auto byte : input.subspan(2 + inSize, 4)) checksum = (checksum << 8) | byte;
    return checksum == ((b << 16) | a) ? std::move(output) : std::vector<uint8_t>{};
}

std::vector<uint8_t> readKittyImage(std::string_view utf8Path, unsigned offset, unsigned size, bool temporary,
                                    const std::atomic_bool& cancelled) {
    if (cancelled || utf8Path.empty() || utf8Path.size() > 32767 || utf8Path.find('\0') != utf8Path.npos) return {};
    auto local = widen(utf8Path);
    std::replace(local.begin(), local.end(), L'/', L'\\');
    if (!localPath(local) || (temporary && !tempFile(local))) return {};
    Win32Handle file;
    file.value = CreateFileW(local.c_str(), GENERIC_READ | (temporary ? DELETE : 0), FILE_SHARE_READ,
                             nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file.value == INVALID_HANDLE_VALUE) {
        file.value = nullptr;
        return {};
    }
    if (cancelled || GetFileType(file.value) != FILE_TYPE_DISK) return {};
    std::wstring resolved(32768, L'\0');
    const auto count = GetFinalPathNameByHandleW(file.value, resolved.data(), static_cast<DWORD>(resolved.size()),
                                                FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (count < 4 || count >= resolved.size()) return {};
    auto path = std::wstring_view(resolved.data() + 4, count - 4);
    if (!localPath(path) || (temporary && !tempFile(path))) return {};
    LARGE_INTEGER length{}, position{};
    position.QuadPart = offset;
    if (!GetFileSizeEx(file.value, &length) || length.QuadPart <= position.QuadPart ||
        !SetFilePointerEx(file.value, position, nullptr, FILE_BEGIN)) return {};
    const auto available = static_cast<uint64_t>(length.QuadPart - position.QuadPart);
    const auto toRead = size ? size : available;
    if (toRead > available || toRead > ImageBytesPerSession) return {};
    if (cancelled) return {};
    std::vector<uint8_t> result(static_cast<size_t>(toRead));
    DWORD read = 0;
    if (!ReadFile(file.value, result.data(), static_cast<DWORD>(toRead), &read, nullptr) || read != toRead) return {};
    if (cancelled) return {};
    if (temporary) {
        FILE_DISPOSITION_INFO remove{TRUE};
        SetFileInformationByHandle(file.value, FileDispositionInfo, &remove, sizeof(remove));
    }
    return result;
}

}
