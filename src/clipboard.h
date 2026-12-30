#pragma once

#include <windows.h>
#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace still {
inline constexpr size_t OscClipboardTextLimit = 1024 * 1024;
inline constexpr size_t KittyClipboardPayloadLimit = 4 * 1024 * 1024;
inline constexpr ULONGLONG ClipboardReadTimeoutMs = 1000;
enum class ClipboardRead { Success, Image, Unavailable, Busy, TooLarge };
struct ClipboardReadRequest {
    std::wstring text;
    std::string png;
    ClipboardRead result = ClipboardRead::Unavailable;
    DWORD sequence = 0;
    std::atomic<ULONGLONG> completedAt{0};
};
std::shared_ptr<ClipboardReadRequest> readClipboardAsync(size_t limit, bool includePng = false,
                                                        std::optional<DWORD> expectedSequence = std::nullopt);
bool writeClipboard(HWND window, std::wstring_view text, std::string_view html = {});
}
