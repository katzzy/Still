#include "terminal.h"
#include "terminal_vt.h"
#include "terminal_graphics.h"
#include "terminal_graphics_util.h"
#include "png.h"
#include "diagnostics.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cwctype>
#include <memory>
#include <shlwapi.h>
#include <utility>

namespace {
using still::rgb;
using still::view;

constexpr size_t InputCapacity = InputQueue::Capacity;

GhosttyString vtString(std::string_view value) {
    return {reinterpret_cast<const uint8_t*>(value.data()), value.size()};
}

GhosttyColorRgb rgb(uint32_t value) {
    return {static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 8),
            static_cast<uint8_t>(value)};
}

void inlineHtmlPalette(GhosttyTerminal terminal, std::string& html) {
    constexpr std::string_view paletteStyle = "<style>:root{--vt-palette-";
    if (!html.starts_with(paletteStyle)) return;
    std::array<GhosttyColorRgb, 256> palette{};
    if (ghostty_terminal_get(terminal, GHOSTTY_TERMINAL_DATA_COLOR_PALETTE, palette.data()) != GHOSTTY_SUCCESS)
        return;
    const auto styleEnd = html.find("</style>");
    if (styleEnd == html.npos) return;
    html.erase(0, styleEnd + std::string_view("</style>").size());

    // Some clipboard consumers only preserve inline colors.
    constexpr std::string_view variable = "var(--vt-palette-";
    for (size_t tag = 0; (tag = html.find(" style=\"", tag)) != html.npos;) {
        tag += std::string_view(" style=\"").size();
        auto end = html.find('"', tag);
        if (end == html.npos) break;
        auto color = tag;
        while ((color = html.find(variable, color)) < end) {
            const auto start = color + variable.size();
            const auto close = html.find(')', start);
            if (close >= end) break;
            unsigned index = 0;
            const auto parsed = std::from_chars(html.data() + start, html.data() + close, index);
            if (parsed.ec != std::errc{} || parsed.ptr != html.data() + close || index >= palette.size()) {
                color = close + 1;
                continue;
            }
            char value[8];
            std::snprintf(value, sizeof(value), "#%06x", rgb(palette[index]));
            const auto length = close + 1 - color;
            html.replace(color, length, value);
            end -= length - 7;
            color += 7;
        }
        tag = end + 1;
    }
}

GhosttyPoint viewportPoint(int x, int y) {
    GhosttyPoint point{};
    point.tag = GHOSTTY_POINT_TAG_VIEWPORT;
    point.value.coordinate = {static_cast<uint16_t>(x), static_cast<uint32_t>(y)};
    return point;
}

std::wstring webLink(std::wstring url) {
    size_t start = 0;
    if (_wcsnicmp(url.c_str(), L"https://", 8) == 0) start = 8;
    else if (_wcsnicmp(url.c_str(), L"http://", 7) == 0) start = 7;
    if (!start || start == url.size() || url.find_first_of(L"/?#", start) == start ||
        std::any_of(url.begin(), url.end(), [](wchar_t c) {
            return c < L' ' || c == 0x7f || std::iswspace(c) || c == L'\\' || c == L'"';
        })) return {};
    return url;
}

std::wstring linkTarget(std::wstring target) {
    if (localFileLink(target)) return target;
    return webLink(std::move(target));
}

bool hasMode(GhosttyTerminal terminal, GhosttyMode mode) {
    GhosttyTerminalModeConfig config{};
    config.mode = mode;
    return ghostty_terminal_get(terminal, GHOSTTY_TERMINAL_DATA_MODE, &config) == GHOSTTY_SUCCESS &&
           config.value;
}

bool colorScheme(GhosttyTerminal terminal, GhosttyColorScheme& scheme) {
    GhosttyColorRgb background{};
    if (ghostty_terminal_get(terminal, GHOSTTY_TERMINAL_DATA_COLOR_BACKGROUND, &background) != GHOSTTY_SUCCESS)
        return false;
    scheme = ghostty_color_luminance(&background) >= 0.179
        ? GHOSTTY_COLOR_SCHEME_LIGHT : GHOSTTY_COLOR_SCHEME_DARK;
    return true;
}

std::string formatOutput(GhosttyTerminal terminal, const GhosttySelection& selection, GhosttyFormatterFormat emit) {
    GhosttyFormatter formatter{};
    if (ghostty_formatter_terminal_new(nullptr, &formatter, terminal) != GHOSTTY_SUCCESS) return {};
    const std::unique_ptr<std::remove_pointer_t<GhosttyFormatter>, decltype(&ghostty_formatter_free)>
        ownedFormatter(formatter, ghostty_formatter_free);
    const bool unwrap = true;
    if (ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_SELECTION, &selection) != GHOSTTY_SUCCESS ||
        ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_UNWRAP, &unwrap) != GHOSTTY_SUCCESS ||
        ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_EMIT, &emit) != GHOSTTY_SUCCESS) return {};
    uint8_t* output = nullptr;
    size_t size = 0;
    const auto result = ghostty_formatter_format_alloc(formatter, nullptr, &output, &size);
    const auto freeOutput = [size](uint8_t* bytes) { ghostty_free(nullptr, bytes, size); };
    const std::unique_ptr<uint8_t, decltype(freeOutput)> owned(output, freeOutput);
    return result == GHOSTTY_SUCCESS ? std::string(view({output, size})) : std::string{};
}

bool reportsMouse(GhosttyTerminal terminal) {
    return hasMode(terminal, GHOSTTY_MODE_MOUSE_EVENT_X10) ||
           hasMode(terminal, GHOSTTY_MODE_MOUSE_EVENT_NORMAL) ||
           hasMode(terminal, GHOSTTY_MODE_MOUSE_EVENT_BUTTON) ||
           hasMode(terminal, GHOSTTY_MODE_MOUSE_EVENT_ANY);
}

}

std::optional<LocalFileLink> localFileLink(std::wstring_view target) {
    constexpr std::wstring_view filePrefix = L"file:///", editorPrefix = L"vscode://file/";
    const auto startsWith = [&](std::wstring_view prefix) {
        return target.size() >= prefix.size() && _wcsnicmp(target.data(), prefix.data(), prefix.size()) == 0;
    };
    const bool uri = startsWith(filePrefix) || startsWith(editorPrefix);
    if (uri) target.remove_prefix(startsWith(filePrefix) ? filePrefix.size() : editorPrefix.size());
    const auto drivePath = [](std::wstring_view path) {
        return path.size() > 3 && ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) &&
               path[1] == L':' && (path[2] == L'/' || path[2] == L'\\') && path[3] != L'/' && path[3] != L'\\';
    };
    const bool absolute = drivePath(target);
    if (target.empty() || (!absolute && (uri || target.front() == L'/' || target.front() == L'\\')))
        return std::nullopt;

    LocalFileLink link;
    if (const auto location = target.find_first_of(uri ? L"#:" : L":", absolute ? 2 : 0); location != target.npos) {
        const bool fragment = target[location] == L'#';
        auto suffix = target.substr(location + 1);
        target = target.substr(0, location);
        if (fragment) {
            if (!suffix.starts_with(L'L')) return std::nullopt;
            suffix.remove_prefix(1);
        }
        const auto separator = suffix.find(fragment ? L'C' : L':');
        const auto validPosition = [](std::wstring_view value) {
            return !value.empty() && value.size() <= 9 && value.find_first_not_of(L"0123456789") == value.npos &&
                   value.find_first_not_of(L'0') != value.npos;
        };
        const auto line = suffix.substr(0, separator);
        if (!validPosition(line)) return std::nullopt;
        link.location = L':' + std::wstring(line);
        if (separator != suffix.npos) {
            const auto column = suffix.substr(separator + 1);
            if (!validPosition(column)) return std::nullopt;
            link.location += L':' + std::wstring(column);
        }
    }
    if (uri) {
        if (target.find_first_of(L"?\\") != target.npos || target.find(L"%00") != target.npos) return std::nullopt;
        std::wstring encoded(target);
        link.path.resize(encoded.size() + 1);
        auto length = static_cast<DWORD>(link.path.size());
        if (UrlUnescapeW(encoded.data(), link.path.data(), &length, URL_UNESCAPE_AS_UTF8) != S_OK) return std::nullopt;
        link.path.resize(length);
    } else {
        link.path = target;
    }
    if (link.path.empty() || (absolute && !drivePath(link.path)) ||
        link.path.find_first_of(L":<>\"|?*", absolute ? 2 : 0) != link.path.npos ||
        std::any_of(link.path.begin(), link.path.end(), [](wchar_t ch) { return ch < L' ' || ch == 0x7f; }))
        return std::nullopt;
    if (!absolute) {
        const auto separator = link.path.find_last_of(L"/\\");
        const auto filename = std::wstring_view(link.path).substr(separator == link.path.npos ? 0 : separator + 1);
        if (filename.empty() || filename == L"." || filename == L".." || filename.find(L'.') == filename.npos ||
            (separator == link.path.npos && link.location.empty())) return std::nullopt;
    }
    std::replace(link.path.begin(), link.path.end(), L'/', L'\\');
    return link;
}

Terminal::Terminal(HWND window, UINT_PTR id, const Config& config, StartingDirectory directory,
                   std::optional<Shell> shell, const LaunchProfile* profile, std::optional<std::wstring> executable)
    : window_(window), dpi_(window ? GetDpiForWindow(window) : 96), id_(id), config_(config), executable_(std::move(executable)),
      initialDirectory_(std::move(directory)),
      shell_(profile && profile->shell ? *profile->shell : shell.value_or(config.shell)),
      profile_(profile ? std::optional(*profile) : std::nullopt),
      runtime_(id, *this, inputQueue_, profile_ ? profile_->name : std::wstring(shellName(shell_))) {
    const bool initialized = core_.initialize(*this, id_, runtime_.stopping(), runtime_.abortOutput());
    ready_ = runtime_.valid() && initialized && frames_.initialize() && input_.initialize();
    if (!ready_) {
        runtime_.markFinished();
        ++instances_;
        return;
    }
    if (frames_.enableImages()) {
        const uint64_t imageBudget = still::ImageBytesPerSession;
        ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_KITTY_IMAGE_STORAGE_LIMIT, &imageBudget);
        const size_t apcLimit = (still::ImageBytesPerSession + 2) / 3 * 4 + 4096;
        ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_APC_MAX_BYTES_KITTY, &apcLimit);
    }
    ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_TITLE_REPORT, &config.titleReport);
    applyTerminalColors(config, true);
    core_.configureScrollback(config);
    const bool defaultCursorBlink = true;
    ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_DEFAULT_CURSOR_BLINK, &defaultCursorBlink);
    const GhosttyTerminalModeConfig initialCursorBlink{GHOSTTY_MODE_CURSOR_BLINKING, true};
    ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_MODE_DEFAULT, &initialCursorBlink);
    // ConPTY can't repaint rows visible only in our scrollback.
    const bool pullScrollbackOnResize = false;
    ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_RESIZE_PULL_SCROLLBACK, &pullScrollbackOnResize);
    // Honor DECKPAM by default. Applications can still enable DEC mode 1035 to request numeric keys.
    GhosttyTerminalModeConfig keypad{};
    keypad.mode = GHOSTTY_MODE_IGNORE_KEYPAD_WITH_NUMLOCK;
    ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_MODE_DEFAULT, &keypad);
    GhosttyTerminalModeConfig graphemes{};
    graphemes.mode = GHOSTTY_MODE_GRAPHEME_CLUSTER;
    graphemes.value = true;
    ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_MODE_DEFAULT, &graphemes);
    ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_USERDATA, this);
    GhosttyTerminalProgramStatusFn programStatus = [](GhosttyTerminal, void* data,
                                                       const GhosttyTerminalProgramStatus* report) noexcept {
        auto& self = *static_cast<Terminal*>(data);
        try { if (self.programs_.update(*report)) self.notify(); }
        catch (...) { diagnoseException(DiagnosticOperation::ReadOutput, self.id_); }
    };
    ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_PROGRAM_STATUS, reinterpret_cast<const void*>(programStatus));
    GhosttyTerminalSemanticPromptFn semanticPrompt = [](GhosttyTerminal, void* data,
                                                         const GhosttyTerminalSemanticPrompt* event) {
        auto& self = *static_cast<Terminal*>(data);
        if (self.programs_.updateCommand(*event)) self.notify();
    };
    ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_SEMANTIC_PROMPT, reinterpret_cast<const void*>(semanticPrompt));
    GhosttyTerminalResetFn reset = [](GhosttyTerminal, void* data) {
        auto& self = *static_cast<Terminal*>(data);
        self.windowResizeRequest_.reset();
        if (self.programs_.reset()) self.notify();
    };
    ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_RESET, reinterpret_cast<const void*>(reset));
    GhosttyTerminalColorSchemeFn scheme = [](GhosttyTerminal term, void*, GhosttyColorScheme* reply) {
        return colorScheme(term, *reply);
    };
    ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_COLOR_SCHEME, reinterpret_cast<const void*>(scheme));
    GhosttyTerminalXtversionFn version = [](GhosttyTerminal, void*) {
        return vtString("Still Terminal " STILL_VERSION_UTF8);
    };
    ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_XTVERSION, reinterpret_cast<const void*>(version));
    if (!config.answerback.empty()) {
        GhosttyTerminalEnquiryFn enquiry = [](GhosttyTerminal, void* data) {
            return vtString(static_cast<Terminal*>(data)->config_.answerback);
        };
        ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_ENQUIRY, reinterpret_cast<const void*>(enquiry));
    }
    if (config.allowWindowResize) {
        GhosttyTerminalResizeWindowFn resize = [](GhosttyTerminal, void* data, const GhosttyTerminalResizeWindow* request) {
            auto& self = *static_cast<Terminal*>(data);
            if (!self.input_.focused() || request->tag != GHOSTTY_TERMINAL_RESIZE_WINDOW_GRID) return;
            self.windowResizeRequest_ = request->value.grid;
            self.notify();
        };
        ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_RESIZE_WINDOW, reinterpret_cast<const void*>(resize));
    }
    GhosttyTerminalTitleChangedFn titleChanged = [](GhosttyTerminal, void* data) noexcept {
        auto& self = *static_cast<Terminal*>(data);
        self.notices_.titleChanged();
        self.notify();
    };
    ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_TITLE_CHANGED, reinterpret_cast<const void*>(titleChanged));
    GhosttyTerminalDeviceAttributesFn attributes = [](GhosttyTerminal, void*, GhosttyDeviceAttributes* reply) {
        *reply = {};
        reply->primary.conformance_level = GHOSTTY_DA_CONFORMANCE_VT220;
        reply->primary.features[0] = GHOSTTY_DA_FEATURE_SIXEL;
        reply->primary.features[1] = GHOSTTY_DA_FEATURE_ANSI_COLOR;
        reply->primary.num_features = 2;
        reply->secondary.device_type = GHOSTTY_DA_DEVICE_TYPE_VT220;
        return true;
    };
    ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_DEVICE_ATTRIBUTES, reinterpret_cast<const void*>(attributes));
    GhosttyTerminalSizeFn size = [](GhosttyTerminal terminal, void*, GhosttySizeReportSize* reply) {
        ghostty_terminal_get(terminal, GHOSTTY_TERMINAL_DATA_ROWS, &reply->rows);
        ghostty_terminal_get(terminal, GHOSTTY_TERMINAL_DATA_COLS, &reply->columns);
        if (!reply->rows || !reply->columns) return false;
        uint32_t width = 0, height = 0;
        ghostty_terminal_get(terminal, GHOSTTY_TERMINAL_DATA_WIDTH_PX, &width);
        ghostty_terminal_get(terminal, GHOSTTY_TERMINAL_DATA_HEIGHT_PX, &height);
        reply->cell_width = width / reply->columns;
        reply->cell_height = height / reply->rows;
        return reply->cell_width && reply->cell_height;
    };
    ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_SIZE, reinterpret_cast<const void*>(size));
    GhosttyTerminalWritePtyFn write = [](GhosttyTerminal, void* data, const uint8_t* bytes, size_t size) noexcept {
        auto& self = *static_cast<Terminal*>(data);
        try {
            if (self.core_.graphics().captureReply(view({bytes, size}))) return;
            if (self.input_.capturePaste(view({bytes, size}))) return;
        } catch (...) {
            diagnoseException(DiagnosticOperation::WriteInput, self.id_);
            return;
        }
        if (self.send(view({bytes, size}), InputPriority::Reply) == PasteResult::QueueFull &&
            self.replyWarningUntil_ <= GetTickCount64()) {
            self.replyWarningUntil_ = GetTickCount64() + 3000;
            diagnose(DiagnosticOperation::WriteInput, DiagnosticDomain::Win32, ERROR_NOT_ENOUGH_QUOTA, self.id_,
                     L"A terminal protocol reply could not be queued.");
            self.notify();
        }
    };
    ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_WRITE_PTY, reinterpret_cast<const void*>(write));
    GhosttyTerminalProgressReportFn progress = [](GhosttyTerminal, void* data,
                                                  const GhosttyTerminalProgressReport* report) noexcept {
        auto& self = *static_cast<Terminal*>(data);
        if (self.programs_.updateProgress(*report)) self.notify();
    };
    ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_PROGRESS_REPORT, reinterpret_cast<const void*>(progress));
    bellEnabled_ = config.bell;
    {
        GhosttyTerminalBellFn bell = [](GhosttyTerminal, void* data) noexcept {
            auto& self = *static_cast<Terminal*>(data);
            if (self.bellEnabled_ && self.notices_.ring()) self.notify();
        };
        ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_BELL, reinterpret_cast<const void*>(bell));
    }
    {
        GhosttyTerminalDesktopNotificationFn notification = [](GhosttyTerminal, void* data,
            const GhosttyTerminalDesktopNotification* request) noexcept {
            auto& self = *static_cast<Terminal*>(data);
            try {
                const auto decode = [](GhosttyString value) {
                    auto bytes = view(value);
                    bytes = bytes.substr(0, bytes.find('\0'));
                    constexpr size_t maxBytes = 1024;
                    if (bytes.size() > maxBytes) {
                        size_t end = maxBytes;
                        while (end && (static_cast<unsigned char>(bytes[end]) & 0xc0) == 0x80) --end;
                        bytes = bytes.substr(0, end);
                    }
                    return widen(bytes);
                };
                DesktopNotification notice{decode(request->title), decode(request->body)};
                if (notice.title.empty() && notice.body.empty()) return;
                self.notices_.publish(std::move(notice));
                self.notify();
            } catch (...) { diagnoseException(DiagnosticOperation::WindowMessage, self.id_); }
        };
        ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_DESKTOP_NOTIFICATION,
                             reinterpret_cast<const void*>(notification));
    }
    {
        GhosttyTerminalClipboardWriteFn clipboard = [](GhosttyTerminal, void* data,
                                                       const GhosttyClipboardWrite* request) noexcept {
            auto& self = *static_cast<Terminal*>(data);
            const auto policy = self.clipboardWritePolicy();
            if (!self.core_.graphics().writingClipboard() || policy == ClipboardPolicy::Deny ||
                (policy == ClipboardPolicy::Ask && !self.input_.focused()) ||
                request->location != GHOSTTY_CLIPBOARD_LOCATION_STANDARD) return;
            try {
                std::optional<std::wstring> text;
                if (!request->contents_len) text.emplace();
                for (size_t i = 0; i < request->contents_len; ++i) {
                    const auto& content = request->contents[i];
                    if (view(content.mime) != "text/plain") continue;
                    const auto bytes = view(content.data);
                    if (bytes.size() > still::OscClipboardTextLimit || bytes.find('\0') != bytes.npos) return;
                    text = widen(bytes);
                    if (text->empty() && !bytes.empty()) return;
                    break;
                }
                if (!text) return;
                const bool queued = self.clipboard_.queueWrite(std::move(*text), policy);
                // OSC 52 does not acknowledge writes.
                const GhosttyClipboardWriteReply reply{sizeof(reply), queued
                    ? GHOSTTY_CLIPBOARD_WRITE_RESULT_UNSUPPORTED : GHOSTTY_CLIPBOARD_WRITE_RESULT_BUSY, false};
                request->reply(request, &reply);
                if (queued) self.notify();
            } catch (...) { diagnoseException(DiagnosticOperation::WindowMessage, self.id_); }
        };
        ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_CLIPBOARD_WRITE,
                             reinterpret_cast<const void*>(clipboard));
    }
    GhosttyTerminalClipboardReadFn clipboardRead = [](GhosttyTerminal, void* data,
                                                        const GhosttyClipboardRead* request) noexcept {
        auto& self = *static_cast<Terminal*>(data);
        try { self.replyKittyClipboardRead(*request); }
        catch (...) { diagnoseException(DiagnosticOperation::WriteInput, self.id_); }
    };
    ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_CLIPBOARD_READ,
                         reinterpret_cast<const void*>(clipboardRead));
    GhosttyTerminalRenderHoldFn hold = [](GhosttyTerminal term, void* data, bool active) noexcept {
        auto& self = *static_cast<Terminal*>(data);
        self.frames_.setHold(active, {term, self.core_.size()}, self.core_.graphics(), self.terminalColors_, self.id_);
    };
    ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_RENDER_HOLD, reinterpret_cast<const void*>(hold));
    ++instances_;
}


bool Terminal::hasCapacity() {
    if (instances_ < SessionLimit) return true;
    diagnose(DiagnosticOperation::SessionCapacity, DiagnosticDomain::Win32, ERROR_TOO_MANY_SESS, 0,
             L"Process session limit reached. Sessions still closing retain their slots.");
    return false;
}

Terminal::~Terminal() {
    stop();
    runtime_.join();
    frames_.release();
    snapshots_.stopDecoding();
    core_.close();
    --instances_;
}

std::optional<Terminal::ClipboardWrite> Terminal::takeClipboardWrite() {
    return clipboard_.takeWrite();
}

ClipboardPolicy Terminal::clipboardReadPolicy() const {
    return profile_ ? profile_->clipboardRead.value_or(config_.clipboardRead) : config_.clipboardRead;
}

ClipboardPolicy Terminal::clipboardWritePolicy() const {
    return profile_ ? profile_->clipboardWrite.value_or(config_.clipboardWrite) : config_.clipboardWrite;
}

void Terminal::requestClipboardRead() {
    if (clipboard_.request(clipboardReadPolicy(), input_.focused(), [&](std::wstring_view text) {
        sendClipboardRead(text);
    })) notify();
}

std::optional<ClipboardPolicy> Terminal::takeClipboardRead() {
    return clipboard_.takeRead();
}

void Terminal::replyClipboardRead(std::wstring_view text) {
    clipboard_.complete([&] { sendClipboardRead(text); });
}

void Terminal::sendClipboardRead(std::wstring_view text) {
    std::string response = "\x1b]52;c;";
    const auto bytes = narrow(text);
    if (bytes.size() <= still::OscClipboardTextLimit) {
        response += still::graphics_protocol::encodeBase64(
            {reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()});
    }
    response += '\a';
    sendOwned(std::move(response), InputPriority::Reply);
}

void Terminal::replyKittyClipboardRead(const GhosttyClipboardRead& request) {
    clipboard_.replyKitty(request, input_.focused() && clipboardReadPolicy() != ClipboardPolicy::Deny);
}

void ClipboardProtocol::replyKitty(const GhosttyClipboardRead& request, bool permitted) {
    GhosttyClipboardReadReply reply{};
    reply.size = sizeof(reply);
    reply.result = GHOSTTY_CLIPBOARD_READ_RESULT_DENIED;
    if (request.location != GHOSTTY_CLIPBOARD_LOCATION_STANDARD) {
        reply.result = GHOSTTY_CLIPBOARD_READ_RESULT_UNSUPPORTED;
    } else if (permitted && request.granted && kittyPaste_) {
        const auto& snapshot = *kittyPaste_;
        if (snapshot.sequence == GetClipboardSequenceNumber()) {
            std::array<GhosttyString, 2> available{};
            std::array<GhosttyClipboardContent, 2> contents{};
            const auto add = [&](std::string_view mime, const std::string& bytes) {
                if (bytes.empty()) return;
                if (request.list) available[reply.available_len++] = vtString(mime);
                const auto requested = std::span(request.mimes, request.mimes_len);
                if (std::ranges::any_of(requested, [mime](GhosttyString value) { return view(value) == mime; }))
                    contents[reply.contents_len++] = {vtString(mime), vtString(bytes)};
            };
            add("text/plain", snapshot.text);
            add("image/png", snapshot.png);
            reply.result = GHOSTTY_CLIPBOARD_READ_RESULT_SUCCESS;
            if (reply.contents_len) reply.contents = contents.data();
            if (reply.available_len) reply.available = available.data();
            request.reply(&request, &reply);
            return;
        }
        kittyPaste_.reset();
    }
    request.reply(&request, &reply);
}

void Terminal::notifyPendingDownload() {
    std::lock_guard lock(core_.mutex());
    if (core_.graphics().hasDownload()) notify();
}

std::optional<Terminal::Download> Terminal::takeDownload() {
    std::lock_guard lock(core_.mutex());
    return core_.graphics().takeDownload();
}

bool Terminal::needsCloseConfirmation(ConfirmCloseSurface mode) {
    if (mode == ConfirmCloseSurface::Never || finished()) return false;
    if (mode == ConfirmCloseSurface::Always) return true;
    return !atShellPrompt();
}

bool Terminal::atShellPrompt() {
    if (readOnly() || finished()) return false;
    std::lock_guard lock(core_.mutex());
    bool atPrompt = false;
    return core_.vt() &&
           ghostty_terminal_get(core_.vt(), GHOSTTY_TERMINAL_DATA_CURSOR_AT_PROMPT, &atPrompt) == GHOSTTY_SUCCESS &&
           atPrompt;
}

void Terminal::settlePrograms() {
    std::lock_guard lock(core_.mutex());
    if (programs_.settle()) notify();
}

PasteResult Terminal::send(std::string_view bytes, InputPriority priority, bool motion) noexcept {
    try {
        if (bytes.size() <= InputCapacity) return sendOwned(std::string(bytes), priority, motion);
    } catch (...) { diagnoseException(DiagnosticOperation::WriteInput, id_); }
    return warnInputFull();
}

PasteResult Terminal::sendOwned(std::string bytes, InputPriority priority, bool motion) noexcept {
    try {
        const auto result = queueInput(std::move(bytes), priority, motion);
        if (result != PasteResult::QueueFull) return result;
    } catch (...) { diagnoseException(DiagnosticOperation::WriteInput, id_); }
    return warnInputFull();
}

PasteResult Terminal::warnInputFull() noexcept {
    const auto now = GetTickCount64();
    if (inputWarningUntil_ <= now) {
        inputWarningUntil_ = now + 3000;
        notify();
    }
    return PasteResult::QueueFull;
}

const wchar_t* Terminal::warning() const {
    if (runtime_.ioFailed()) return L"Session I/O failed. Restart the shell.";
    if (runtime_.resizeFailed()) return L"Terminal resize failed. Resize again to retry.";
    if (replyWarningUntil_ > GetTickCount64()) return L"Input queue full. A terminal reply was rejected.";
    if (inputWarningUntil_ > GetTickCount64()) return L"Input queue full. Some input was rejected.";
    return nullptr;
}

void Terminal::consumeOutput(const uint8_t* bytes, size_t size) {
    std::unique_lock lock(core_.mutex());
#ifdef STILL_SMOKE_TESTS
    if (outputFixture_) outputFixture_->append(view({bytes, size}));
#endif
    core_.write(view({bytes, size}), lock);
    frames_.recordOutput(size);
    const bool reporting = hasMode(core_.vt(), GHOSTTY_MODE_FOCUS_EVENT);
    if (input_.setReporting(reporting)) sendFocusReport(true);
    reportColorSchemeLocked();
    wakeScrollbackCompressionLocked();
}

void Terminal::reportColorSchemeLocked() {
    if (!hasMode(core_.vt(), GHOSTTY_MODE_REPORT_COLOR_SCHEME)) {
        lastColorScheme_.reset();
        return;
    }
    GhosttyColorScheme scheme{};
    if (!colorScheme(core_.vt(), scheme) || lastColorScheme_ == scheme) return;
    if (!lastColorScheme_) {
        lastColorScheme_ = scheme;
        return;
    }
    uint8_t buffer[32]{};
    size_t length = 0;
    if (ghostty_color_scheme_report_encode(scheme, buffer, sizeof(buffer), &length) == GHOSTTY_SUCCESS &&
        send(view({buffer, length}), InputPriority::Reply) == PasteResult::Queued)
        lastColorScheme_ = scheme;
}

std::optional<GhosttyTerminalResizeWindowGrid> Terminal::takeWindowResizeRequest() {
    if (!config_.allowWindowResize) return {};
    std::lock_guard lock(core_.mutex());
    return std::exchange(windowResizeRequest_, std::nullopt);
}

Terminal::ProgramSummary Terminal::programSummary() {
    std::lock_guard lock(core_.mutex());
    return programs_.summary(runtime_.finished());
}

std::wstring Terminal::title() {
    std::lock_guard lock(core_.mutex());
    if (readOnly()) return snapshots_.title();
    GhosttyString title{};
    if (core_.vt()) ghostty_terminal_get(core_.vt(), GHOSTTY_TERMINAL_DATA_TITLE, &title);
    auto result = widen(view(title).substr(0, 256));
    for (auto& character : result) if (character < L' ') character = L' ';
    if (profile_) return result.empty() ? profile_->name : result;
    const auto slash = result.find_last_of(L"/\\");
    const auto* executable = shellExecutableName(shell_);
    if (result.empty() || _wcsicmp(result.c_str() + (slash == result.npos ? 0 : slash + 1), executable) == 0)
        return shellName(shell_);
    return result;
}

StartingDirectory Terminal::inheritedDirectory(bool retry) {
    if (readOnly()) return config_.directory;
    std::string pwd;
    {
        std::lock_guard lock(core_.mutex());
        GhosttyString value{};
        if (core_.vt()) ghostty_terminal_get(core_.vt(), GHOSTTY_TERMINAL_DATA_PWD, &value);
        pwd = view(value);
    }
    StartingDirectory directory(parseLocalDirectory(pwd));
    directory.fallback = config_.directory;
    if (retry) directory.previous = runtime_.startingDirectory(initialDirectory_.path);
    return directory;
}

std::wstring Terminal::tabDirectory() {
    // Header layout must never probe the filesystem or wait for a network share.
    auto directory = inheritedDirectory(true);
    if (!directory.path.empty()) return directory.path;
    return directory.previous.empty() ? config_.directory : directory.previous;
}

std::wstring Terminal::directory() {
    auto resolved = inheritedDirectory().resolve();
    return resolved.empty() ? config_.directory : resolved;
}

std::wstring Terminal::status() {
    if (!ready_) return L"Could not initialize the terminal.";
    return runtime_.status();
}

void Terminal::applyLiveConfig(const Config& config, bool colorsChanged) noexcept {
    std::lock_guard lock(core_.mutex());
    config_.scrollOnInput = config.scrollOnInput;
    if (core_.vt()) ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_TITLE_REPORT, &config.titleReport);
    bellEnabled_ = config.bell;
    if (!bellEnabled_) notices_.takeBell();
    if (core_.vt() && colorsChanged) applyTerminalColors(config);
}

void Terminal::applyTerminalColors(const TerminalPalette& colors, bool initial) noexcept {
    const auto set = [&](GhosttyTerminalOption option, uint32_t color, uint32_t previous) {
        if (!initial && color == previous) return;
        const auto value = rgb(color);
        ghostty_terminal_set(core_.vt(), option, color == DefaultThemeColor ? nullptr : &value);
    };
    set(GHOSTTY_TERMINAL_OPT_COLOR_FOREGROUND, colors.foreground, terminalColors_.foreground);
    set(GHOSTTY_TERMINAL_OPT_COLOR_BACKGROUND, colors.background, terminalColors_.background);
    set(GHOSTTY_TERMINAL_OPT_COLOR_CURSOR, colors.cursor, terminalColors_.cursor);
    if (initial || colors.ansi != terminalColors_.ansi) {
        std::array<GhosttyColorRgb, 256> palette{};
        ghostty_color_palette_default(palette.data());
        for (size_t index = 0; index < colors.ansi.size(); ++index)
            if (colors.ansi[index] != DefaultThemeColor) palette[index] = rgb(colors.ansi[index]);
        ghostty_terminal_set(core_.vt(), GHOSTTY_TERMINAL_OPT_COLOR_PALETTE, palette.data());
    }
    const bool schemeChanged = colors.background != terminalColors_.background;
    themeRedraw_ |= !initial && colors != terminalColors_;
    terminalColors_ = colors;
    if (!initial && schemeChanged) reportColorSchemeLocked();
}

PasteResult Terminal::key(GhosttyKey key, GhosttyMods mods, GhosttyKeyAction action, std::string_view text,
                          uint32_t baseCodepoint, unsigned repeat, GhosttyKeyEventWin32 win32, bool interactive) {
    if (!ready_ || runtime_.finished()) return PasteResult::Unavailable;
    std::lock_guard lock(core_.mutex());
    TerminalInput::KeyBytes output;
    const auto result = input_.key(core_.vt(), key, mods, action, text, baseCodepoint, repeat, win32, output);
    if (result != PasteResult::Queued || (output.single.empty() && output.repeated.empty())) return result;
    const auto queued = output.repeated.empty() ? send(output.single, output.priority)
                                                 : sendOwned(std::move(output.repeated), output.priority);
    if (action != GHOSTTY_KEY_ACTION_RELEASE) followInput(queued, interactive);
    return queued;
}

PasteResult Terminal::commitText(std::string_view text) {
    if (!ready_ || runtime_.finished() || text.empty()) return PasteResult::Unavailable;
    std::lock_guard lock(core_.mutex());
    const auto result = send(text);
    followInput(result, true);
    return result;
}

void Terminal::followInput(PasteResult result, bool interactive) {
    if (result != PasteResult::Queued) return;
    if (interactive) updates_.prioritizeEcho();
    if (config_.scrollOnInput) {
        GhosttyTerminalScrollViewport bottom{};
        bottom.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM;
        ghostty_terminal_scroll_viewport(core_.vt(), bottom);
    }
}

bool Terminal::mouse(GhosttyMouseAction action, GhosttyMouseButton button, GhosttyMods mods,
                     float x, float y, bool held) {
    if (!ready_ || runtime_.finished() || (mods & GHOSTTY_MODS_SHIFT)) return false;
    std::lock_guard lock(core_.mutex());
    if (!reportsMouse(core_.vt())) return false;
    if (auto bytes = input_.mouse(core_.vt(), core_.size(), action, button, mods, x, y, held))
        send(*bytes, action == GHOSTTY_MOUSE_ACTION_RELEASE ? InputPriority::Control : InputPriority::Normal,
             action == GHOSTTY_MOUSE_ACTION_MOTION);
    return true;
}

bool Terminal::mouseReporting() {
    if (!ready_ || runtime_.finished()) return false;
    std::lock_guard lock(core_.mutex());
    return reportsMouse(core_.vt());
}

void Terminal::wheel(bool positive, GhosttyMods mods, float x, float y, bool held, bool horizontal) {
    const auto button = horizontal ? (positive ? GHOSTTY_MOUSE_BUTTON_SEVEN : GHOSTTY_MOUSE_BUTTON_SIX)
                                   : (positive ? GHOSTTY_MOUSE_BUTTON_FOUR : GHOSTTY_MOUSE_BUTTON_FIVE);
    if (mouse(GHOSTTY_MOUSE_ACTION_PRESS, button, mods, x, y, held) || horizontal) return;
    bool alternateScroll = false;
    if (ready_ && !runtime_.finished() && !(mods & GHOSTTY_MODS_SHIFT)) {
        std::lock_guard lock(core_.mutex());
        GhosttyTerminalScreen screen{};
        alternateScroll = hasMode(core_.vt(), GHOSTTY_MODE_MOUSE_ALTERNATE_SCROLL) &&
            ghostty_terminal_get(core_.vt(), GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen) == GHOSTTY_SUCCESS &&
            screen == GHOSTTY_TERMINAL_SCREEN_ALTERNATE;
    }
    if (alternateScroll) {
        key(positive ? GHOSTTY_KEY_ARROW_UP : GHOSTTY_KEY_ARROW_DOWN, mods, GHOSTTY_KEY_ACTION_PRESS);
    } else {
        scroll(positive ? -3 : 3);
    }
}

void Terminal::focus(bool focused) {
    if (!ready_ || runtime_.finished()) return;
    std::lock_guard lock(core_.mutex());
    if (!input_.setFocus(focused)) return;
    if (!focused) clipboard_.blur([&] { sendClipboardRead({}); });
    if (input_.reportsFocus()) sendFocusReport(focused);
}

void Terminal::sendFocusReport(bool focused) {
    std::array<uint8_t, 8> bytes{};
    size_t length = 0;
    if (ghostty_focus_encode(focused ? GHOSTTY_FOCUS_GAINED : GHOSTTY_FOCUS_LOST,
                             bytes.data(), bytes.size(), &length) == GHOSTTY_SUCCESS)
        send(view({bytes.data(), length}), InputPriority::Control);
}

bool Terminal::applicationKeypad() {
    if (!ready_ || runtime_.finished()) return false;
    std::lock_guard lock(core_.mutex());
    return hasMode(core_.vt(), GHOSTTY_MODE_KEYPAD_KEYS) &&
           !hasMode(core_.vt(), GHOSTTY_MODE_IGNORE_KEYPAD_WITH_NUMLOCK);
}

void Terminal::scroll(int direction, bool byPrompt) {
    if (!ready_) return;
    std::lock_guard lock(core_.mutex());
    GhosttyTerminalScrollViewport scroll{};
    if (byPrompt) {
        scroll.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA_PROMPT;
        scroll.value.delta_prompt = direction;
    } else {
        scroll.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA;
        scroll.value.delta = direction;
    }
    ghostty_terminal_scroll_viewport(core_.vt(), scroll);
}

void Terminal::scrollPage(int direction) {
    if (!ready_) return;
    std::lock_guard lock(core_.mutex());
    GhosttyTerminalScrollbar range{};
    if (ghostty_terminal_get(core_.vt(), GHOSTTY_TERMINAL_DATA_SCROLLBAR, &range) != GHOSTTY_SUCCESS ||
        range.total <= range.len) return;
    GhosttyTerminalScrollViewport scroll{};
    scroll.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA;
    scroll.value.delta = static_cast<intptr_t>(range.len) * direction;
    ghostty_terminal_scroll_viewport(core_.vt(), scroll);
}

void Terminal::scrollTo(double fraction) {
    if (!ready_) return;
    std::lock_guard lock(core_.mutex());
    GhosttyTerminalScrollbar range{};
    if (ghostty_terminal_get(core_.vt(), GHOSTTY_TERMINAL_DATA_SCROLLBAR, &range) != GHOSTTY_SUCCESS ||
        range.total <= range.len) return;
    GhosttyTerminalScrollViewport scroll{};
    if (fraction >= 1) {
        scroll.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM;
    } else {
        scroll.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_ROW;
        scroll.value.row = static_cast<uint64_t>(std::max(0., fraction) * (range.total - range.len) + .5);
    }
    ghostty_terminal_scroll_viewport(core_.vt(), scroll);
}
namespace {
bool copyToken(std::wstring_view token) {
    if (token.size() >= 7 && token.size() <= 40 &&
        token.find_first_not_of(L"0123456789abcdefABCDEF") == token.npos &&
        token.find_first_of(L"abcdefABCDEF") != token.npos) return true;
    for (int i = 0; i < 4; ++i) {
        const auto dot = token.find(L'.');
        if ((dot == token.npos) != (i == 3)) return false;
        const auto part = token.substr(0, dot);
        if (part.empty() || part.size() > 3 || part.find_first_not_of(L"0123456789") != part.npos ||
            (part.size() == 3 && part > L"255")) return false;
        if (dot != token.npos) token.remove_prefix(dot + 1);
    }
    return true;
}
}

std::vector<Terminal::Hint> Terminal::visibleHints() {
    std::vector<Hint> hints;
    if (!ready_) return hints;
    std::lock_guard lock(core_.mutex());
    const auto vt = core_.vt();
    const int columns = core_.size().columns;
    // OSC 8 can begin inside a word. Only expand plain links at token boundaries.
    std::wstring token;
    int start = 0;
    const auto flush = [&](int row) {
        if (hints.size() < 26 && copyToken(token)) hints.push_back({{start, row}, token, true});
        token.clear();
    };
    size_t skip = 0;
    for (int y = 0; y < core_.size().rows && hints.size() < 26; ++y) {
        for (int x = 0; x < columns && hints.size() < 26; ++x) {
            const size_t index = static_cast<size_t>(y) * columns + x;
            if (index < skip) continue;
            GhosttyGridRef ref{};
            if (ghostty_terminal_grid_ref(vt, viewportPoint(x, y), &ref) != GHOSTTY_SUCCESS) continue;
            uint32_t cp{};
            size_t count{};
            const bool explicitLink = ghostty_grid_ref_hyperlink_uri(&ref, nullptr, 0, &count) == GHOSTTY_OUT_OF_SPACE;
            const bool boundary = ghostty_grid_ref_graphemes(&ref, &cp, 1, &count) != GHOSTTY_SUCCESS ||
                count != 1 || cp <= 32 || cp > 126 ||
                std::wstring_view(L"<>\"'()[]{},;").find(static_cast<wchar_t>(cp)) != std::wstring_view::npos;
            if (boundary || explicitLink) flush(y);
            if (hints.size() == 26) break;
            if (boundary && !explicitLink) continue;
            if (token.empty()) {
                LinkRange range{};
                auto target = linkAtLocked(x, y, &range);
                if (!target.empty()) {
                    hints.push_back({{x, y}, std::move(target), false});
                    skip = range.last + 1;
                    continue;
                }
                start = x;
            }
            if (!explicitLink) token.push_back(static_cast<wchar_t>(cp));
        }
        flush(y);
    }
    return hints;
}

std::wstring Terminal::linkAt(int column, int row) {
    if (!ready_ || column < 0 || row < 0) return {};
    std::lock_guard lock(core_.mutex());
    return linkAtLocked(column, row);
}

std::wstring Terminal::linkAtLocked(int column, int row, LinkRange* range) {
    const int columns = core_.size().columns, rows = core_.size().rows;
    if (column < 0 || column >= columns || row < 0 || row >= rows) return {};
    const auto index = static_cast<ptrdiff_t>(row) * columns + column;
    const auto cellCount = static_cast<ptrdiff_t>(rows) * columns;
    GhosttyGridRef ref{};
    if (ghostty_terminal_grid_ref(core_.vt(), viewportPoint(column, row), &ref) != GHOSTTY_SUCCESS) return {};

    const auto linkCell = [&](GhosttyGridRef& cell, int x, int y) {
        GhosttyCell raw{};
        GhosttyCellWide wide{};
        if (x > 0 && ghostty_grid_ref_cell(&cell, &raw) == GHOSTTY_SUCCESS &&
            ghostty_cell_get(raw, GHOSTTY_CELL_DATA_WIDE, &wide) == GHOSTTY_SUCCESS &&
            wide == GHOSTTY_CELL_WIDE_SPACER_TAIL)
            ghostty_terminal_grid_ref(core_.vt(), viewportPoint(x - 1, y), &cell);
    };
    auto linked = ref;
    linkCell(linked, column, row);
    constexpr size_t maxUrlLength = 8192;
    size_t size = 0;
    const auto result = ghostty_grid_ref_hyperlink_uri(&linked, nullptr, 0, &size);
    if (result == GHOSTTY_OUT_OF_SPACE) {
        if (size > maxUrlLength) return {};
        std::string uri(size, '\0');
        if (ghostty_grid_ref_hyperlink_uri(&linked, reinterpret_cast<uint8_t*>(uri.data()), uri.size(), &size)
                != GHOSTTY_SUCCESS) return {};
        auto url = linkTarget(widen(std::string_view(uri.data(), size)));
        if (range && !url.empty()) {
            std::string neighborUri(uri.size(), '\0');
            const auto edge = [&](int step) {
                auto at = index;
                const auto limit = std::clamp(index + step * static_cast<ptrdiff_t>(maxUrlLength),
                                              ptrdiff_t{-1}, cellCount);
                for (auto next = at + step; next != limit; next += step) {
                    const int x = static_cast<int>(next % columns), y = static_cast<int>(next / columns);
                    GhosttyGridRef neighbor{};
                    if (ghostty_terminal_grid_ref(core_.vt(), viewportPoint(x, y), &neighbor)
                            != GHOSTTY_SUCCESS) break;
                    if (next / columns != at / columns) {
                        GhosttyRow line{};
                        bool wrapped = false;
                        if (ghostty_grid_ref_row(&neighbor, &line) != GHOSTTY_SUCCESS ||
                            ghostty_row_get(line, step < 0 ? GHOSTTY_ROW_DATA_WRAP : GHOSTTY_ROW_DATA_WRAP_CONTINUATION,
                                           &wrapped) != GHOSTTY_SUCCESS || !wrapped) break;
                    }
                    linkCell(neighbor, x, y);
                    size_t length = 0;
                    if (ghostty_grid_ref_hyperlink_uri(&neighbor, reinterpret_cast<uint8_t*>(neighborUri.data()),
                        neighborUri.size(), &length) != GHOSTTY_SUCCESS || length != size || neighborUri != uri) break;
                    at = next;
                }
                return static_cast<size_t>(at);
            };
            *range = {edge(-1), edge(1)};
        }
        return url;
    }
    if (result != GHOSTTY_SUCCESS) return {};

    // Screen coordinates let a soft-wrapped link extend past the viewport edge.
    GhosttyPoint point{GHOSTTY_POINT_TAG_SCREEN, {}};
    if (ghostty_terminal_point_from_grid_ref(core_.vt(), &ref, point.tag, &point.value.coordinate)
            != GHOSTTY_SUCCESS) return {};
    const auto character = [&](const GhosttyGridRef& cell) -> wchar_t {
        uint32_t codepoint = 0;
        size_t count = 0;
        if (ghostty_grid_ref_graphemes(&cell, &codepoint, 1, &count) != GHOSTTY_SUCCESS || count != 1 ||
            codepoint <= ' ' || codepoint >= 0x7f ||
            std::wstring_view(L"\"'<>`").find(static_cast<wchar_t>(codepoint)) != std::wstring_view::npos) return 0;
        return static_cast<wchar_t>(codepoint);
    };
    const auto readNeighbor = [&](GhosttyPoint& cellPoint, int step) -> wchar_t {
        auto& [x, y] = cellPoint.value.coordinate;
        const int next = x + step;
        if (next < 0 || next >= core_.size().columns) {
            GhosttyGridRef edge{};
            GhosttyRow line{};
            bool wrapped = false;
            if ((step < 0 && y == 0) ||
                ghostty_terminal_grid_ref(core_.vt(), cellPoint, &edge) != GHOSTTY_SUCCESS ||
                ghostty_grid_ref_row(&edge, &line) != GHOSTTY_SUCCESS ||
                ghostty_row_get(line, step < 0 ? GHOSTTY_ROW_DATA_WRAP_CONTINUATION : GHOSTTY_ROW_DATA_WRAP,
                               &wrapped) != GHOSTTY_SUCCESS || !wrapped) return 0;
            x = step < 0 ? core_.size().columns - 1 : 0;
            y = step < 0 ? y - 1 : y + 1;
        } else x = static_cast<uint16_t>(next);
        GhosttyGridRef neighbor{};
        if (ghostty_terminal_grid_ref(core_.vt(), cellPoint, &neighbor) != GHOSTTY_SUCCESS) return 0;
        return character(neighbor);
    };

    const auto clicked = character(ref);
    if (!clicked) return {};
    std::wstring token;
    auto left = point;
    while (const auto c = readNeighbor(left, -1)) {
        if (token.size() == maxUrlLength) return {};
        token.push_back(c);
    }
    const size_t hit = token.size();
    std::reverse(token.begin(), token.end());
    token.push_back(clicked);
    while (const auto c = readNeighbor(point, 1)) {
        if (token.size() >= maxUrlLength) return {};
        token.push_back(c);
    }
    const auto first = token.find_first_not_of(L"([{");
    if (first == token.npos || hit < first) return {};
    constexpr std::wstring_view closing = L")]}", opening = L"([{";
    std::array<ptrdiff_t, closing.size()> unmatched{};
    for (size_t i = 0; i < closing.size(); ++i)
        unmatched[i] = std::count(token.begin() + first, token.end(), closing[i]) -
                       std::count(token.begin() + first, token.end(), opening[i]);
    while (token.size() > hit) {
        const auto pair = closing.find(token.back());
        if (pair != token.npos && unmatched[pair] > 0) --unmatched[pair];
        else if (std::wstring_view(L".,;:!?").find(token.back()) == token.npos) break;
        token.pop_back();
    }
    if (hit >= token.size()) return {};
    auto url = linkTarget(token.substr(first));
    if (range && !url.empty()) {
        range->first = static_cast<size_t>(std::max<ptrdiff_t>(0, index - static_cast<ptrdiff_t>(hit - first)));
        range->last = static_cast<size_t>(std::min(cellCount - 1,
            index + static_cast<ptrdiff_t>(token.size() - hit - 1)));
    }
    return url;
}

void Terminal::select(int x, int y, bool begin, bool word, int scrollDirection, bool line, bool rectangle) {
    if (!ready_) return;
    std::lock_guard lock(core_.mutex());
    core_.selection().select(core_.vt(), core_.size(), x, y, begin, word, scrollDirection, line, rectangle);
}

void Terminal::selectAll() {
    if (!ready_) return;
    std::lock_guard lock(core_.mutex());
    core_.selection().selectAll(core_.vt());
}

bool Terminal::keyboardSelection(POINT cell, CopyShape shape, bool start) {
    if (!ready_) return false;
    std::lock_guard lock(core_.mutex());
    return core_.selection().keyboard(core_.vt(), core_.size(), cell, shape, start);
}

bool Terminal::lastOutput(bool select) {
    if (!ready_) return false;
    std::lock_guard lock(core_.mutex());
    return core_.selection().lastOutput(core_.vt(), select);
}

bool Terminal::trackCommandOutput(POINT cell) {
    if (!ready_) return false;
    std::lock_guard lock(core_.mutex());
    return core_.selection().track(core_.vt(), core_.size(), cell);
}

std::wstring Terminal::commandInput() {
    if (!ready_) return {};
    std::lock_guard lock(core_.mutex());
    GhosttySelection output{}, input{};
    GhosttyPoint point{GHOSTTY_POINT_TAG_SCREEN, {}};
    if (!core_.selection().command(core_.vt(), output) ||
        ghostty_terminal_point_from_grid_ref(core_.vt(), &output.start, point.tag, &point.value.coordinate)
            != GHOSTTY_SUCCESS) return {};
    // Walk back from the selected output, keeping only cells tagged as shell
    // input. Never infer commands from prompt text or arbitrary output.
    auto& [x, y] = point.value.coordinate;
    bool found = false;
    for (size_t i = 0; i < 65536; ++i) {
        if (!x) {
            if (!y) break;
            --y;
            x = core_.size().columns;
        }
        --x;
        GhosttyGridRef ref{};
        GhosttyCell cell{};
        GhosttyCellSemanticContent kind{};
        if (ghostty_terminal_grid_ref(core_.vt(), point, &ref) != GHOSTTY_SUCCESS ||
            ghostty_grid_ref_cell(&ref, &cell) != GHOSTTY_SUCCESS ||
            ghostty_cell_get(cell, GHOSTTY_CELL_DATA_SEMANTIC_CONTENT, &kind) != GHOSTTY_SUCCESS) return {};
        if (kind == GHOSTTY_CELL_SEMANTIC_PROMPT) break;
        if (kind != GHOSTTY_CELL_SEMANTIC_INPUT) {
            if (!x && !found) break;
            continue;
        }
        if (!found) input.end = ref;
        input.start = ref;
        found = true;
        if (i == 65535) return {};
    }
    return found ? widen(formatOutput(core_.vt(), input, GHOSTTY_FORMATTER_FORMAT_PLAIN)) : std::wstring{};
}

std::string Terminal::exportOutput(OutputRange range, GhosttyFormatterFormat format) {
    if (!ready_) return {};
    std::lock_guard lock(core_.mutex());
    GhosttySelection selection{};
    switch (range) {
    case OutputRange::Viewport:
        if (ghostty_terminal_grid_ref(core_.vt(), viewportPoint(0, 0), &selection.start) != GHOSTTY_SUCCESS ||
            ghostty_terminal_grid_ref(core_.vt(), viewportPoint(core_.size().columns - 1, core_.size().rows - 1),
                                      &selection.end) != GHOSTTY_SUCCESS) return {};
        break;
    case OutputRange::Selection:
        if (ghostty_terminal_get(core_.vt(), GHOSTTY_TERMINAL_DATA_SELECTION, &selection) != GHOSTTY_SUCCESS) return {};
        break;
    case OutputRange::History:
        if (ghostty_terminal_select_all(core_.vt(), &selection) != GHOSTTY_SUCCESS) return {};
        break;
    }
    return formatOutput(core_.vt(), selection, format);
}

void Terminal::endSelectionGesture() {
    if (!ready_) return;
    std::lock_guard lock(core_.mutex());
    core_.selection().end(core_.vt());
}

void Terminal::clearSearch() {
    if (!ready_) return;
    std::lock_guard lock(core_.mutex());
    core_.clearSearch();
}

void Terminal::clearScreen() {
    if (!ready_ || readOnly()) return;
    std::lock_guard lock(core_.mutex());
    core_.graphics().requestClear(core_.surface());
}

void Terminal::clearScreenLocked() {
    core_.selection().clear(core_.vt());
    core_.graphics().clearScreen(core_.vt());
    constexpr std::string_view erase = "\x1b[H\x1b[2J";
    ghostty_terminal_vt_write(core_.vt(), reinterpret_cast<const uint8_t*>(erase.data()), erase.size());
    GhosttyTerminalScrollViewport bottom{};
    bottom.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM;
    ghostty_terminal_scroll_viewport(core_.vt(), bottom);
}

bool Terminal::hasSelection() {
    if (!ready_) return false;
    std::lock_guard lock(core_.mutex());
    GhosttySelection selection{};
    return ghostty_terminal_get(core_.vt(), GHOSTTY_TERMINAL_DATA_SELECTION, &selection) == GHOSTTY_SUCCESS;
}

std::wstring Terminal::copy(std::string* html, bool commandOutput) {
    if (html) html->clear();
    if (!ready_) return {};
    std::lock_guard lock(core_.mutex());
    GhosttySelection selection{};
    if (commandOutput) {
        if (!core_.selection().command(core_.vt(), selection)) return {};
    } else if (ghostty_terminal_get(core_.vt(), GHOSTTY_TERMINAL_DATA_SELECTION, &selection) != GHOSTTY_SUCCESS)
        return {};
    auto text = widen(formatOutput(core_.vt(), selection, GHOSTTY_FORMATTER_FORMAT_PLAIN));
    if (html && !text.empty()) {
        *html = formatOutput(core_.vt(), selection, GHOSTTY_FORMATTER_FORMAT_HTML);
        inlineHtmlPalette(core_.vt(), *html);
    }
    return text;
}

bool Terminal::usesKittyPasteEvents() {
    if (!ready_ || runtime_.finished()) return false;
    std::lock_guard lock(core_.mutex());
    return input_.focused() && clipboardReadPolicy() != ClipboardPolicy::Deny &&
           hasMode(core_.vt(), GHOSTTY_MODE_KITTY_PASTE_EVENTS);
}

PasteResult Terminal::pasteClipboard(const still::ClipboardReadRequest& clipboard) {
    if (!ready_ || runtime_.finished()) return PasteResult::Unavailable;
    if (clipboard.result == still::ClipboardRead::Success ||
        clipboard.result == still::ClipboardRead::Image ||
        clipboard.result == still::ClipboardRead::TooLarge) {
        std::lock_guard lock(core_.mutex());
        if (input_.focused() && clipboardReadPolicy() != ClipboardPolicy::Deny &&
            hasMode(core_.vt(), GHOSTTY_MODE_KITTY_PASTE_EVENTS)) {
            if (clipboard.sequence != GetClipboardSequenceNumber()) return PasteResult::ClipboardUnavailable;
            KittyPaste snapshot{narrow(clipboard.text), {}, clipboard.sequence};
            if (snapshot.text.size() > still::KittyClipboardPayloadLimit) snapshot.text.clear();
            if (clipboard.png.size() <= still::KittyClipboardPayloadLimit - snapshot.text.size())
                snapshot.png = clipboard.png;
            const std::array mimes{vtString("text/plain"), vtString("image/png")};
            const bool hasText = !snapshot.text.empty();
            const bool hasPng = !snapshot.png.empty();
            if (hasText || hasPng) {
                GhosttyPaste paste{};
                paste.size = sizeof(paste);
                paste.source = GHOSTTY_PASTE_SOURCE_CLIPBOARD;
                paste.location = GHOSTTY_CLIPBOARD_LOCATION_STANDARD;
                paste.mimes = hasText ? mimes.data() : &mimes.back();
                paste.mimes_len = hasText && hasPng ? mimes.size() : 1;
                paste.reader = {[](void* data, GhosttyString mime, GhosttyWriter writer) {
                    const auto& source = *static_cast<const KittyPaste*>(data);
                    const auto& bytes = view(mime) == "text/plain" ? source.text : source.png;
                    return writer.write(writer.userdata, reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
                }, &snapshot};
                clipboard_.revoke();
                const auto result = encodePaste(paste);
                if (result == PasteResult::Queued) clipboard_.authorize(std::move(snapshot));
                return result;
            }
        }
    }
    switch (clipboard.result) {
    case still::ClipboardRead::Success:
        return paste(clipboard.text, false);
    case still::ClipboardRead::Image: {
        constexpr auto mods = GHOSTTY_MODS_CTRL | GHOSTTY_MODS_ALT;
        const auto result = key(GHOSTTY_KEY_V, mods, GHOSTTY_KEY_ACTION_PRESS);
        if (result == PasteResult::Queued) key(GHOSTTY_KEY_V, mods, GHOSTTY_KEY_ACTION_RELEASE);
        return result;
    }
    case still::ClipboardRead::TooLarge:
        return PasteResult::ClipboardTooLarge;
    case still::ClipboardRead::Busy:
        return PasteResult::ClipboardBusy;
    case still::ClipboardRead::Unavailable:
        return PasteResult::ClipboardUnavailable;
    }
    return PasteResult::ClipboardUnavailable;
}

PasteResult Terminal::paste(std::wstring_view text, bool allowUnsafe) {
    if (!ready_ || runtime_.finished()) return PasteResult::Unavailable;
    if (text.size() > InputCapacity) return PasteResult::QueueFull;
    if (!allowUnsafe && text.find_first_of(L"\r\n") != text.npos) {
        const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                             nullptr, 0, nullptr, nullptr);
        if (!size) return PasteResult::Unavailable;
        // Keep the capacity check ahead of confirmation without materializing UTF-8.
        return static_cast<size_t>(size) > InputCapacity ? PasteResult::QueueFull : PasteResult::NeedsConfirmation;
    }
    auto bytes = narrow(text);
    if (bytes.size() > InputCapacity) return PasteResult::QueueFull;
    auto lineBreak = bytes.find_first_of("\r\n");
    if (lineBreak != std::string::npos) {
        // ConPTY can drop the paste markers even when the terminal reports bracketed paste mode.
        // Leave only one break per Windows clipboard newline before libghostty encodes it.
        auto output = bytes.begin() + lineBreak;
        for (auto input = output; input != bytes.end(); ++input) {
            if (*input == '\r' && input + 1 != bytes.end() && input[1] == '\n') continue;
            *output++ = *input;
        }
        bytes.erase(output, bytes.end());
    }
    std::lock_guard lock(core_.mutex());
    auto mime = vtString("text/plain");
    GhosttyPaste paste{};
    paste.size = sizeof(paste);
    paste.source = GHOSTTY_PASTE_SOURCE_TEXT;
    paste.location = GHOSTTY_CLIPBOARD_LOCATION_STANDARD;
    paste.mimes = &mime;
    paste.mimes_len = 1;
    paste.reader = {[](void* userdata, GhosttyString, GhosttyWriter writer) {
        auto& value = *static_cast<const std::string*>(userdata);
        return writer.write(writer.userdata, reinterpret_cast<const uint8_t*>(value.data()), value.size());
    }, &bytes};
    paste.allow_unsafe = allowUnsafe;
    return encodePaste(paste);
}

PasteResult Terminal::encodePaste(const GhosttyPaste& paste) {
    std::string encoded;
    const auto result = input_.paste(core_.vt(), paste, encoded);
    if (result != PasteResult::Queued) return result;
    const auto queued = queueInput(std::move(encoded), InputPriority::Bulk);
    followInput(queued);
    return queued;
}

std::optional<std::wstring> Terminal::find(std::wstring_view text, bool backward) {
    if (!ready_) return L"Search unavailable";
    if (text.empty()) {
        clearSearch();
        return std::wstring{};
    }
    auto query = narrow(text);
    {
        std::lock_guard lock(core_.mutex());
        if (!core_.startSearch(std::move(query), backward)) return L"Search unavailable";
    }
    return advanceSearch();
}

std::optional<std::wstring> Terminal::advanceSearch() {
    return core_.advanceSearch();
}
