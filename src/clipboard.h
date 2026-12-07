#pragma once

#include <windows.h>
#include <atomic>
#include <memory>
#include <string>
#include <string_view>

namespace still {
enum class ClipboardRead { Success, Image, Denied, Unavailable, Busy, TooLarge };
ClipboardRead readClipboardText(HWND window, size_t limit, std::wstring& text, bool allowImage = false);
struct ClipboardReadRequest {
    std::wstring text;
    ClipboardRead result = ClipboardRead::Unavailable;
    DWORD sequence = 0;
    std::atomic<ULONGLONG> completedAt{0};
};
std::shared_ptr<ClipboardReadRequest> readClipboardAsync(size_t limit);
bool writeClipboard(HWND window, std::wstring_view text, std::string_view html = {});
}
