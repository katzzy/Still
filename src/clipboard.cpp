#include "clipboard.h"
#include "diagnostics.h"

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

std::string readPng(UINT format) {
    const auto memory = GetClipboardData(format);
    if (!memory) return {};
    const auto size = std::min<size_t>(GlobalSize(memory), KittyClipboardPayloadLimit);
    const auto* data = static_cast<const char*>(GlobalLock(memory));
    if (!data) return {};
    GlobalUnlocker unlock{memory};
    const std::string_view bytes(data, size);
    constexpr std::string_view signature = "\x89PNG\r\n\x1a\n";
    if (!bytes.starts_with(signature)) return {};
    size_t offset = signature.size();
    // GlobalSize includes allocator padding. Copy only through the PNG end chunk.
    while (size - offset >= 12) {
        size_t length = 0;
        for (const char byte : bytes.substr(offset, 4))
            length = (length << 8) | static_cast<unsigned char>(byte);
        if (length > size - offset - 12) break;
        const auto type = bytes.substr(offset + 4, 4);
        offset += length + 12;
        if (type == "IEND") return length == 0 ? std::string(bytes.substr(0, offset)) : std::string{};
    }
    return {};
}

ClipboardRead readClipboardData(size_t limit, bool includePng, ClipboardReadRequest& request) {
    auto& sequence = request.sequence;
    if (!OpenClipboard(nullptr)) return ClipboardRead::Busy;
    ClipboardScope clipboard;
    if (sequence != GetClipboardSequenceNumber()) return ClipboardRead::Unavailable;
    struct SaveSequence {
        DWORD& value;
        ~SaveSequence() { value = GetClipboardSequenceNumber(); }
    } saveSequence{sequence};
    const UINT pngFormat = RegisterClipboardFormatW(L"PNG");
    if (includePng && pngFormat && IsClipboardFormatAvailable(pngFormat)) request.png = readPng(pngFormat);
    const auto noText = [pngFormat] {
        if (IsClipboardFormatAvailable(CF_DIBV5) || IsClipboardFormatAvailable(CF_DIB) ||
            IsClipboardFormatAvailable(CF_BITMAP) || (pngFormat && IsClipboardFormatAvailable(pngFormat)))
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
    if (end == buffer) return noText();
    request.text.assign(buffer, end);
    return ClipboardRead::Success;
}
}

std::shared_ptr<ClipboardReadRequest> readClipboardAsync(size_t limit, bool includePng,
                                                        std::optional<DWORD> expectedSequence) {
    // Windows may wait for a delayed clipboard owner. Bound both UI wait and worker count.
    static constinit std::atomic_flag busy{};
    if (busy.test_and_set()) return {};
    try {
        auto request = std::make_shared<ClipboardReadRequest>();
        request->sequence = expectedSequence ? *expectedSequence : GetClipboardSequenceNumber();
        std::thread([request, limit, includePng, started = GetTickCount64()] {
            try {
                request->result = readClipboardData(limit, includePng, *request);
            } catch (...) {
                request->result = ClipboardRead::Unavailable;
            }
            const auto completed = GetTickCount64();
            request->completedAt = completed;
            busy.clear();
            if (completed - started >= ClipboardReadTimeoutMs) {
                wchar_t detail[96]{};
                swprintf_s(detail, L"Clipboard worker released after %llu ms", completed - started);
                diagnose(DiagnosticOperation::WindowMessage, DiagnosticDomain::Win32, ERROR_SUCCESS, 0, detail);
            }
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
