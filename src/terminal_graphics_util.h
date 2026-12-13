#pragma once

#include "png.h"
#include <windows.h>
#include <wincrypt.h>
#include <algorithm>
#include <charconv>
#include <string>
#include <string_view>

namespace still::graphics_protocol {

inline constexpr size_t EncodedLimit = (still::ImageBytesPerSession + 2) / 3 * 4;
inline constexpr std::string_view Esc = "\x1b";

inline void feed(GhosttyTerminal terminal, std::string_view text) {
    ghostty_terminal_vt_write(terminal, reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

template<typename T>
T data(GhosttyTerminal terminal, GhosttyTerminalData key) {
    T value{};
    ghostty_terminal_get(terminal, key, &value);
    return value;
}

inline GhosttyTerminalScreen screen(GhosttyTerminal terminal) {
    return data<GhosttyTerminalScreen>(terminal, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN);
}

inline unsigned number(std::string_view value, unsigned fallback = 0) {
    unsigned result = 0;
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, result);
    return parsed.ec == std::errc{} && parsed.ptr == end ? result : fallback;
}

inline std::string_view part(std::string_view& text, char delimiter) {
    const auto result = text.substr(0, text.find(delimiter));
    text.remove_prefix(std::min(result.size() + 1, text.size()));
    return result;
}

inline bool appendBase64(std::vector<uint8_t>& output, std::string_view encoded) {
    if (encoded.empty() || encoded.size() > EncodedLimit) return false;
    constexpr auto flags = CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT;
    DWORD size = 0;
    if (!CryptStringToBinaryA(encoded.data(), static_cast<DWORD>(encoded.size()), flags, nullptr, &size, nullptr, nullptr) ||
        !size || size > still::ImageBytesPerSession - output.size()) return false;
    const auto offset = output.size();
    output.resize(offset + size);
    if (!CryptStringToBinaryA(encoded.data(), static_cast<DWORD>(encoded.size()), flags,
                             output.data() + offset, &size, nullptr, nullptr)) {
        output.resize(offset);
        return false;
    }
    output.resize(offset + size);
    return true;
}

inline std::vector<uint8_t> base64(std::string_view encoded) {
    std::vector<uint8_t> output;
    appendBase64(output, encoded);
    return output;
}

inline std::string encodeBase64(std::span<const uint8_t> bytes) {
    if (bytes.empty()) return {};
    DWORD length = 0;
    constexpr auto flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    if (!CryptBinaryToStringA(bytes.data(), static_cast<DWORD>(bytes.size()), flags, nullptr, &length)) return {};
    std::string result(length, '\0');
    if (!CryptBinaryToStringA(bytes.data(), static_cast<DWORD>(bytes.size()), flags, result.data(), &length)) return {};
    result.resize(length);
    return result;
}

}
