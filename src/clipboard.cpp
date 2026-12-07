#include "clipboard.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>

namespace still {
namespace {
struct ClipboardScope {
    ~ClipboardScope() { CloseClipboard(); }
};

struct GlobalUnlocker {
    HGLOBAL memory;
    ~GlobalUnlocker() { GlobalUnlock(memory); }
};

struct GlobalDeleter {
    void operator()(void* memory) const { GlobalFree(memory); }
};
using ClipboardMemory = std::unique_ptr<void, GlobalDeleter>;

ClipboardMemory clipboardMemory(const void* bytes, size_t size, size_t terminator) {
    ClipboardMemory memory(GlobalAlloc(GMEM_MOVEABLE, size + terminator));
    if (!memory) return {};
    auto* buffer = static_cast<char*>(GlobalLock(memory.get()));
    if (!buffer) return {};
    if (size) std::memcpy(buffer, bytes, size);
    std::memset(buffer + size, 0, terminator);
    GlobalUnlock(memory.get());
    return memory;
}

std::string clipboardHtml(std::string_view html) {
    constexpr std::string_view prefix = "<html><body><!--StartFragment-->";
    constexpr std::string_view suffix = "<!--EndFragment--></body></html>";
    constexpr char format[] = "Version:1.0\r\nStartHTML:%010zu\r\nEndHTML:%010zu\r\n"
                              "StartFragment:%010zu\r\nEndFragment:%010zu\r\n";
    char header[128];
    const int length = std::snprintf(header, sizeof(header), format, size_t{}, size_t{}, size_t{}, size_t{});
    const auto startFragment = static_cast<size_t>(length) + prefix.size();
    const auto endFragment = startFragment + html.size();
    const int written = std::snprintf(header, sizeof(header), format,
                                      static_cast<size_t>(length), endFragment + suffix.size(),
                                      startFragment, endFragment);
    if (written != length) return {};
    std::string result(header, length);
    result.append(prefix).append(html).append(suffix);
    return result;
}
}

static ClipboardRead readText(HWND window, size_t limit, std::wstring& text, bool allowImage,
                              DWORD* sequence = nullptr) {
    if (!OpenClipboard(window)) return ClipboardRead::Busy;
    ClipboardScope clipboard;
    if (sequence && *sequence != GetClipboardSequenceNumber()) return ClipboardRead::Unavailable;
    struct SaveSequence {
        DWORD* value;
        ~SaveSequence() { if (value) *value = GetClipboardSequenceNumber(); }
    } saveSequence{sequence};
    const auto noText = [allowImage] {
        if (allowImage && (IsClipboardFormatAvailable(CF_DIBV5) || IsClipboardFormatAvailable(CF_DIB) ||
                           IsClipboardFormatAvailable(CF_BITMAP) || IsClipboardFormatAvailable(RegisterClipboardFormatW(L"PNG"))))
            return ClipboardRead::Image;
        return ClipboardRead::Unavailable;
    };
    const auto memory = GetClipboardData(CF_UNICODETEXT);
    if (!memory) return noText();
    const auto* buffer = static_cast<const wchar_t*>(GlobalLock(memory));
    if (!buffer) return ClipboardRead::Unavailable;
    GlobalUnlocker unlock{memory};
    const auto size = std::min(GlobalSize(memory) / sizeof(wchar_t), limit + 1);
    const auto* end = std::find(buffer, buffer + size, L'\0');
    if (end == buffer + size) return ClipboardRead::TooLarge;
    if (end == buffer && allowImage) return noText();
    text.assign(buffer, end);
    return ClipboardRead::Success;
}

ClipboardRead readClipboardText(HWND window, size_t limit, std::wstring& text, bool allowImage) {
    return readText(window, limit, text, allowImage);
}

std::shared_ptr<ClipboardReadRequest> readClipboardAsync(size_t limit) {
    // Windows may wait for a delayed clipboard owner. Bound both UI wait and worker count.
    static constinit std::atomic_flag busy{};
    if (busy.test_and_set()) return {};
    try {
        auto request = std::make_shared<ClipboardReadRequest>();
        request->sequence = GetClipboardSequenceNumber();
        std::thread([request, limit] {
            try {
                request->result = readText(nullptr, limit, request->text, true, &request->sequence);
            } catch (...) {
                request->result = ClipboardRead::Unavailable;
            }
            request->completedAt = GetTickCount64();
            busy.clear();
        }).detach();
        return request;
    } catch (...) {
        busy.clear();
        throw;
    }
}

bool writeClipboard(HWND window, std::wstring_view text, std::string_view html) {
    auto plain = clipboardMemory(text.data(), text.size() * sizeof(wchar_t), sizeof(wchar_t));
    if (!plain) return false;
    ClipboardMemory rich;
    UINT htmlFormat = 0;
    if (!html.empty()) {
        htmlFormat = RegisterClipboardFormatW(L"HTML Format");
        const auto fragment = clipboardHtml(html);
        if (htmlFormat && !fragment.empty()) rich = clipboardMemory(fragment.data(), fragment.size(), 1);
    }
    if (!OpenClipboard(window)) return false;
    ClipboardScope clipboard;
    if (!EmptyClipboard() || !SetClipboardData(CF_UNICODETEXT, plain.get())) return false;
    plain.release();
    if (rich && SetClipboardData(htmlFormat, rich.get())) rich.release();
    return true;
}
}
