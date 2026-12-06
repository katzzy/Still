#pragma once

#include <windows.h>
#include <string>
#include <string_view>

namespace still {
enum class ClipboardRead { Success, Image, Denied, Unavailable, Busy, TooLarge };
ClipboardRead readClipboardText(HWND window, size_t limit, std::wstring& text, bool allowImage = false);
bool writeClipboard(HWND window, std::wstring_view text, std::string_view html = {});
}
