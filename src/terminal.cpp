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

constexpr size_t InputCapacity = 8 * 1024 * 1024;
constexpr size_t InputItems = 8192;
constexpr size_t MinimumScrollback = 1024 * 1024;
constexpr size_t ExtraScrollbackBudget = (512 - 32) * MinimumScrollback;
std::atomic_size_t extraScrollbackUsed{0};
constexpr size_t InputReserveBytes = 32 * 1024;
constexpr size_t InputReserveItems = 128;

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

std::wstring statusText(GhosttyString value) {
    auto bytes = view(value);
    if (bytes.size() > 384) {
        size_t length = 384;
        while ((static_cast<unsigned char>(bytes[length]) & 0xc0) == 0x80) --length;
        bytes = bytes.substr(0, length);
    }
    auto text = widen(bytes);
    std::erase_if(text, [](wchar_t ch) {
        return ch < 32 || (ch >= 0x7f && ch <= 0x9f) || ch == 0x061c || ch == 0xfeff ||
            (ch >= 0x200b && ch <= 0x200f) || (ch >= 0x2028 && ch <= 0x202e) || (ch >= 0x2060 && ch <= 0x206f);
    });
    return text;
}

unsigned programPriority(GhosttyProgramStatusState state) {
    switch (state) {
    case GHOSTTY_PROGRAM_STATUS_STATE_ERROR: return 6;
    case GHOSTTY_PROGRAM_STATUS_STATE_BLOCKED: return 5;
    case GHOSTTY_PROGRAM_STATUS_STATE_WORKING: return 3;
    case GHOSTTY_PROGRAM_STATUS_STATE_DONE: return 2;
    default: return 0;
    }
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

Terminal::Terminal(HWND window, UINT_PTR id, const Config& config, std::wstring directory,
                   std::optional<Shell> shell, const LaunchProfile* profile, std::optional<std::wstring> executable)
    : window_(window), id_(id), config_(config), executable_(std::move(executable)),
      initialDirectory_(std::move(directory)),
      shell_(shell.value_or(config.shell)), profile_(profile ? std::optional(*profile) : std::nullopt),
      status_(L"Starting " + (profile_ ? profile_->name : std::wstring(shellName(shell_))) + L"…") {
    // Allocate before acquiring the native resources below.
    terminalGraphics_ = std::make_unique<TerminalGraphics>();
    control_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ready_ = control_ &&
        ghostty_terminal_new(nullptr, &terminal_, appliedSize_.columns, appliedSize_.rows) == GHOSTTY_SUCCESS &&
        ghostty_terminal_resize(terminal_, appliedSize_.columns, appliedSize_.rows,
                                appliedSize_.width, appliedSize_.height) == GHOSTTY_SUCCESS &&
        ghostty_render_state_new(nullptr, &snapshot_) == GHOSTTY_SUCCESS &&
        ghostty_render_state_row_iterator_new(nullptr, &rows_) == GHOSTTY_SUCCESS &&
        ghostty_render_state_row_cells_new(nullptr, &cells_) == GHOSTTY_SUCCESS &&
        keyboard_.initialize() &&
        ghostty_mouse_encoder_new(nullptr, &mouseEncoder_) == GHOSTTY_SUCCESS &&
        ghostty_mouse_event_new(nullptr, &mouseEvent_) == GHOSTTY_SUCCESS &&
        ghostty_selection_gesture_new(nullptr, &selectionGesture_) == GHOSTTY_SUCCESS &&
        ghostty_selection_gesture_event_new(nullptr, &selectionPress_, GHOSTTY_SELECTION_GESTURE_EVENT_TYPE_PRESS)
            == GHOSTTY_SUCCESS &&
        ghostty_selection_gesture_event_new(nullptr, &selectionDrag_, GHOSTTY_SELECTION_GESTURE_EVENT_TYPE_DRAG)
            == GHOSTTY_SUCCESS &&
        ghostty_selection_gesture_event_new(nullptr, &selectionScroll_, GHOSTTY_SELECTION_GESTURE_EVENT_TYPE_AUTOSCROLL_TICK)
            == GHOSTTY_SUCCESS;
    if (!ready_) {
        done_ = true;
        ++instances_;
        return;
    }
    if (ghostty_render_state_image_iterator_new(nullptr, &images_) == GHOSTTY_SUCCESS) {
        const uint64_t imageBudget = still::ImageBytesPerSession;
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_KITTY_IMAGE_STORAGE_LIMIT, &imageBudget);
        const size_t apcLimit = (still::ImageBytesPerSession + 2) / 3 * 4 + 4096;
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_APC_MAX_BYTES_KITTY, &apcLimit);
    }
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_TITLE_REPORT, &config.titleReport);
    applyTerminalColors(config, true);
    auto available = extraScrollbackUsed.load();
    const auto requested = std::max(config.scrollback, MinimumScrollback) - MinimumScrollback;
    do {
        extraScrollback_ = std::min(requested, ExtraScrollbackBudget - available);
    } while (!extraScrollbackUsed.compare_exchange_weak(available, available + extraScrollback_));
    const auto scrollback = MinimumScrollback + extraScrollback_;
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_BYTES, &scrollback);
    if (config.scrollbackLines)
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_LINES, &config.scrollbackLines);
    const bool defaultCursorBlink = true;
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_DEFAULT_CURSOR_BLINK, &defaultCursorBlink);
    const GhosttyTerminalModeConfig initialCursorBlink{GHOSTTY_MODE_CURSOR_BLINKING, true};
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_MODE_DEFAULT, &initialCursorBlink);
    // ConPTY can't repaint rows visible only in our scrollback.
    const bool pullScrollbackOnResize = false;
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_RESIZE_PULL_SCROLLBACK, &pullScrollbackOnResize);
    // Honor DECKPAM by default. Applications can still enable DEC mode 1035 to request numeric keys.
    GhosttyTerminalModeConfig keypad{};
    keypad.mode = GHOSTTY_MODE_IGNORE_KEYPAD_WITH_NUMLOCK;
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_MODE_DEFAULT, &keypad);
    GhosttyTerminalModeConfig graphemes{};
    graphemes.mode = GHOSTTY_MODE_GRAPHEME_CLUSTER;
    graphemes.value = true;
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_MODE_DEFAULT, &graphemes);
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_USERDATA, this);
    GhosttyTerminalProgramStatusFn programStatus = [](GhosttyTerminal, void* data,
                                                       const GhosttyTerminalProgramStatus* report) noexcept {
        auto& self = *static_cast<Terminal*>(data);
        try { self.updateProgramStatus(*report); }
        catch (...) { diagnoseException(DiagnosticOperation::ReadOutput, self.id_); }
    };
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_PROGRAM_STATUS, reinterpret_cast<const void*>(programStatus));
    GhosttyTerminalSemanticPromptFn semanticPrompt = [](GhosttyTerminal, void* data,
                                                         const GhosttyTerminalSemanticPrompt* event) {
        static_cast<Terminal*>(data)->updateCommandStatus(*event);
    };
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SEMANTIC_PROMPT, reinterpret_cast<const void*>(semanticPrompt));
    GhosttyTerminalResetFn reset = [](GhosttyTerminal, void* data) {
        auto& self = *static_cast<Terminal*>(data);
        self.programRecords_.clear();
        self.commandStage_ = GHOSTTY_SEMANTIC_PROMPT_INVALID;
        self.commandExitCode_.reset();
        self.windowResizeRequest_.reset();
        self.programStatusChanged();
    };
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_RESET, reinterpret_cast<const void*>(reset));
    GhosttyTerminalColorSchemeFn scheme = [](GhosttyTerminal term, void*, GhosttyColorScheme* reply) {
        return colorScheme(term, *reply);
    };
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_COLOR_SCHEME, reinterpret_cast<const void*>(scheme));
    GhosttyTerminalXtversionFn version = [](GhosttyTerminal, void*) {
        return vtString("Still Terminal " STILL_VERSION_UTF8);
    };
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_XTVERSION, reinterpret_cast<const void*>(version));
    if (!config.answerback.empty()) {
        GhosttyTerminalEnquiryFn enquiry = [](GhosttyTerminal, void* data) {
            return vtString(static_cast<Terminal*>(data)->config_.answerback);
        };
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_ENQUIRY, reinterpret_cast<const void*>(enquiry));
    }
    if (config.allowWindowResize) {
        GhosttyTerminalResizeWindowFn resize = [](GhosttyTerminal, void* data, const GhosttyTerminalResizeWindow* request) {
            auto& self = *static_cast<Terminal*>(data);
            if (!self.focused_ || request->tag != GHOSTTY_TERMINAL_RESIZE_WINDOW_GRID) return;
            self.windowResizeRequest_ = request->value.grid;
            self.notify();
        };
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_RESIZE_WINDOW, reinterpret_cast<const void*>(resize));
    }
    GhosttyTerminalTitleChangedFn titleChanged = [](GhosttyTerminal, void* data) noexcept {
        auto& self = *static_cast<Terminal*>(data);
        self.titleChanged_ = true;
        self.notify();
    };
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_TITLE_CHANGED, reinterpret_cast<const void*>(titleChanged));
    GhosttyTerminalDeviceAttributesFn attributes = [](GhosttyTerminal, void*, GhosttyDeviceAttributes* reply) {
        *reply = {};
        reply->primary.conformance_level = GHOSTTY_DA_CONFORMANCE_VT220;
        reply->primary.features[0] = GHOSTTY_DA_FEATURE_SIXEL;
        reply->primary.features[1] = GHOSTTY_DA_FEATURE_ANSI_COLOR;
        reply->primary.num_features = 2;
        reply->secondary.device_type = GHOSTTY_DA_DEVICE_TYPE_VT220;
        return true;
    };
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_DEVICE_ATTRIBUTES, reinterpret_cast<const void*>(attributes));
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
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SIZE, reinterpret_cast<const void*>(size));
    GhosttyTerminalWritePtyFn write = [](GhosttyTerminal, void* data, const uint8_t* bytes, size_t size) noexcept {
        auto& self = *static_cast<Terminal*>(data);
        if (self.kittyReply_) {
            try { self.kittyReply_->append(view({bytes, size})); }
            catch (...) { diagnoseException(DiagnosticOperation::WriteInput, self.id_); }
            return;
        }
        if (!self.pasteBuffer_) {
            if (self.send(view({bytes, size}), InputPriority::Reply) == PasteResult::QueueFull &&
                self.replyWarningUntil_ <= GetTickCount64()) {
                self.replyWarningUntil_ = GetTickCount64() + 3000;
                diagnose(DiagnosticOperation::WriteInput, DiagnosticDomain::Win32, ERROR_NOT_ENOUGH_QUOTA, self.id_,
                         L"A terminal protocol reply could not be queued.");
                self.notify();
            }
        } else if (!self.pasteOverflow_) {
            // libghostty may emit the opening marker, text and closing marker separately.
            if (size > InputCapacity - self.pasteBuffer_->size()) {
                self.pasteOverflow_ = true;
                return;
            }
            try { self.pasteBuffer_->append(view({bytes, size})); }
            catch (...) {
                diagnoseException(DiagnosticOperation::WriteInput, self.id_);
                self.pasteOverflow_ = true;
            }
        }
    };
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_WRITE_PTY, reinterpret_cast<const void*>(write));
    GhosttyTerminalProgressReportFn progress = [](GhosttyTerminal, void* data,
                                                  const GhosttyTerminalProgressReport* report) noexcept {
        auto& self = *static_cast<Terminal*>(data);
        const auto previous = self.progress_.load();
        TerminalProgress next;
        switch (report->state) {
        case GHOSTTY_TERMINAL_PROGRESS_STATE_REMOVE: break;
        case GHOSTTY_TERMINAL_PROGRESS_STATE_SET: next.state = TerminalProgress::Normal; break;
        case GHOSTTY_TERMINAL_PROGRESS_STATE_ERROR: next.state = TerminalProgress::Error; break;
        case GHOSTTY_TERMINAL_PROGRESS_STATE_INDETERMINATE: next.state = TerminalProgress::Indeterminate; break;
        case GHOSTTY_TERMINAL_PROGRESS_STATE_PAUSE: next.state = TerminalProgress::Paused; break;
        default: return;
        }
        if (next.state != TerminalProgress::None) {
            next.percent = previous.percent;
            const bool blocked = next.state == TerminalProgress::Error || next.state == TerminalProgress::Paused;
            if ((blocked && report->progress > 0) || (next.state == TerminalProgress::Normal && report->progress >= 0)) {
                next.percent = static_cast<uint8_t>(std::min<int>(report->progress, 100));
            } else if (blocked && !next.percent) {
                // Match Windows Terminal's visible minimum for an error or pause with no progress yet.
                next.percent = 10;
            }
        }
        if (previous != next) {
            self.progress_ = next;
            self.notify();
        }
    };
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_PROGRESS_REPORT, reinterpret_cast<const void*>(progress));
    bellEnabled_ = config.bell;
    {
        GhosttyTerminalBellFn bell = [](GhosttyTerminal, void* data) noexcept {
            auto& self = *static_cast<Terminal*>(data);
            if (self.bellEnabled_ && !self.bellPending_.exchange(true)) self.notify();
        };
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_BELL, reinterpret_cast<const void*>(bell));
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
                {
                    std::lock_guard lock(self.desktopNotificationsMutex_);
                    constexpr size_t maxPending = 16;
                    if (self.desktopNotifications_.size() == maxPending) self.desktopNotifications_.pop_front();
                    self.desktopNotifications_.push_back(std::move(notice));
                }
                self.notify();
            } catch (...) { diagnoseException(DiagnosticOperation::WindowMessage, self.id_); }
        };
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_DESKTOP_NOTIFICATION,
                             reinterpret_cast<const void*>(notification));
    }
    {
        GhosttyTerminalClipboardWriteFn clipboard = [](GhosttyTerminal, void* data,
                                                       const GhosttyClipboardWrite* request) noexcept {
            auto& self = *static_cast<Terminal*>(data);
            const auto policy = self.clipboardWritePolicy();
            if (!self.osc52Write_ || policy == ClipboardPolicy::Deny ||
                (policy == ClipboardPolicy::Ask && !self.focused_) ||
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
                bool queued = false;
                {
                    std::lock_guard lock(self.clipboardMutex_);
                    if (!self.clipboardWrite_ || policy == ClipboardPolicy::Allow) {
                        self.clipboardWrite_ = ClipboardWrite{std::move(*text), policy};
                        queued = true;
                    }
                }
                // OSC 52 does not acknowledge writes.
                const GhosttyClipboardWriteReply reply{sizeof(reply), queued
                    ? GHOSTTY_CLIPBOARD_WRITE_RESULT_UNSUPPORTED : GHOSTTY_CLIPBOARD_WRITE_RESULT_BUSY, false};
                request->reply(request, &reply);
                if (queued) self.notify();
            } catch (...) { diagnoseException(DiagnosticOperation::WindowMessage, self.id_); }
        };
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_CLIPBOARD_WRITE,
                             reinterpret_cast<const void*>(clipboard));
    }
    GhosttyTerminalClipboardReadFn clipboardRead = [](GhosttyTerminal, void* data,
                                                        const GhosttyClipboardRead* request) noexcept {
        auto& self = *static_cast<Terminal*>(data);
        try { self.replyKittyClipboardRead(*request); }
        catch (...) { diagnoseException(DiagnosticOperation::WriteInput, self.id_); }
    };
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_CLIPBOARD_READ,
                         reinterpret_cast<const void*>(clipboardRead));
    GhosttyTerminalRenderHoldFn hold = [](GhosttyTerminal term, void* data, bool active) noexcept {
        auto& self = *static_cast<Terminal*>(data);
        if (active && !self.holdDeadline_) try {
            std::lock_guard lock(self.snapshotMutex_);
            if (ghostty_render_state_update(self.snapshot_, term) != GHOSTTY_SUCCESS)
                self.snapshotBlocked_ = true;
            else {
                GhosttyKittyGraphics graphics{};
                uint64_t storageGeneration = 0;
                ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS, &graphics);
                if (graphics)
                    ghostty_kitty_graphics_get(graphics, GHOSTTY_KITTY_GRAPHICS_DATA_GENERATION, &storageGeneration);
                std::vector<ImageDecode> decodes;
                auto images = self.captureImages(graphics, storageGeneration, decodes);
                convertImages(decodes);
                if (images) self.snapshotImages_ = std::move(images);
            }
        } catch (...) {
            diagnoseException(DiagnosticOperation::Snapshot, self.id_);
            self.snapshotBlocked_ = true;
        }
        if (!active) {
            self.holdDeadline_ = 0;
            self.snapshotBlocked_ = false;
        } else if (!self.holdDeadline_) {
            self.holdDeadline_ = GetTickCount64() + 1000;
        }
    };
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_RENDER_HOLD, reinterpret_cast<const void*>(hold));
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
    if (worker_.joinable()) worker_.join();
    if (control_) CloseHandle(control_);
    ghostty_selection_gesture_event_free(selectionScroll_);
    ghostty_selection_gesture_event_free(selectionDrag_);
    ghostty_selection_gesture_event_free(selectionPress_);
    if (selectionGesture_) ghostty_selection_gesture_free(selectionGesture_, terminal_);
    if (search_) ghostty_search_free(search_);
    if (mouseEvent_) ghostty_mouse_event_free(mouseEvent_);
    if (mouseEncoder_) ghostty_mouse_encoder_free(mouseEncoder_);
    if (cells_) ghostty_render_state_row_cells_free(cells_);
    if (images_) ghostty_render_state_image_iterator_free(images_);
    if (rows_) ghostty_render_state_row_iterator_free(rows_);
    if (snapshot_) ghostty_render_state_free(snapshot_);
    if (snapshotRestore_) snapshotRestore_->decoder.reset();
    terminalGraphics_.reset();
    if (commandCell_) ghostty_tracked_grid_ref_free(commandCell_);
    if (terminal_) ghostty_terminal_free(terminal_);
    releaseScrollbackReservation();
    --instances_;
}

void Terminal::releaseScrollbackReservation() {
    if (const auto reservation = std::exchange(extraScrollback_, 0)) extraScrollbackUsed -= reservation;
}

std::deque<Terminal::DesktopNotification> Terminal::takeDesktopNotifications() {
    std::deque<DesktopNotification> pending;
    std::lock_guard lock(desktopNotificationsMutex_);
    pending.swap(desktopNotifications_);
    return pending;
}

std::optional<Terminal::ClipboardWrite> Terminal::takeClipboardWrite() {
    std::lock_guard lock(clipboardMutex_);
    return std::exchange(clipboardWrite_, std::nullopt);
}

ClipboardPolicy Terminal::clipboardReadPolicy() const {
    return profile_ ? profile_->clipboardRead.value_or(config_.clipboardRead) : config_.clipboardRead;
}

ClipboardPolicy Terminal::clipboardWritePolicy() const {
    return profile_ ? profile_->clipboardWrite.value_or(config_.clipboardWrite) : config_.clipboardWrite;
}

void Terminal::requestClipboardRead() {
    const auto policy = clipboardReadPolicy();
    std::lock_guard lock(clipboardMutex_);
    if (clipboardReadInFlight_) return;
    if (policy == ClipboardPolicy::Deny || (policy == ClipboardPolicy::Ask && !focused_)) {
        sendClipboardRead({});
        return;
    }
#ifdef STILL_SMOKE_TESTS
    if (policy == ClipboardPolicy::Allow && clipboardReadFixture_) {
        sendClipboardRead(*clipboardReadFixture_);
        return;
    }
#endif
    clipboardReadRequested_ = policy;
    clipboardReadInFlight_ = true;
    notify();
}

std::optional<ClipboardPolicy> Terminal::takeClipboardRead() {
    std::lock_guard lock(clipboardMutex_);
    return std::exchange(clipboardReadRequested_, std::nullopt);
}

void Terminal::replyClipboardRead(std::wstring_view text) {
    std::lock_guard lock(clipboardMutex_);
    if (!std::exchange(clipboardReadInFlight_, false)) return;
    clipboardReadRequested_.reset();
    sendClipboardRead(text);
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
    GhosttyClipboardReadReply reply{};
    reply.size = sizeof(reply);
    reply.result = GHOSTTY_CLIPBOARD_READ_RESULT_DENIED;
    if (request.location != GHOSTTY_CLIPBOARD_LOCATION_STANDARD) {
        reply.result = GHOSTTY_CLIPBOARD_READ_RESULT_UNSUPPORTED;
    } else if (focused_ && clipboardReadPolicy() != ClipboardPolicy::Deny &&
               request.granted && kittyPaste_) {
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
    std::lock_guard lock(terminalMutex_);
    if (download_) notify();
}

std::optional<Terminal::Download> Terminal::takeDownload() {
    std::lock_guard lock(terminalMutex_);
    return std::exchange(download_, std::nullopt);
}

bool Terminal::needsCloseConfirmation(ConfirmCloseSurface mode) {
    if (mode == ConfirmCloseSurface::Never || finished()) return false;
    if (mode == ConfirmCloseSurface::Always) return true;
    std::lock_guard lock(terminalMutex_);
    bool atPrompt = false;
    return !terminal_ ||
           ghostty_terminal_get(terminal_, GHOSTTY_TERMINAL_DATA_CURSOR_AT_PROMPT, &atPrompt) != GHOSTTY_SUCCESS ||
           !atPrompt;
}

void Terminal::finish(std::wstring status, RecoveryAction recovery) {
    {
        std::lock_guard lock(terminalMutex_);
        {
            std::lock_guard statusLock(statusMutex_);
            status_ = std::move(status);
        }
        recovery_ = recovery;
        settleProgramStatusLocked();
    }
    stopWriter();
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
    if (ioFailed_) return L"Session I/O failed. Restart the shell.";
    if (resizeFailed_) return L"Terminal resize failed. Resize again to retry.";
    if (replyWarningUntil_ > GetTickCount64()) return L"Input queue full. A terminal reply was rejected.";
    if (inputWarningUntil_ > GetTickCount64()) return L"Input queue full. Some input was rejected.";
    return nullptr;
}

PasteResult Terminal::queueInput(std::string bytes, InputPriority priority, bool motion) {
    if (bytes.empty()) return PasteResult::Queued;
    const auto reserve = static_cast<size_t>(priority);
    const auto byteLimit = InputCapacity + reserve * InputReserveBytes;
    const auto itemLimit = InputItems + reserve * InputReserveItems;
    {
        std::lock_guard lock(queueMutex_);
        if (writerStopped_ || stopping_) return PasteResult::Unavailable;
        if (motion && !input_.empty() && input_.back().motion) {
            const auto next = inputBytes_ - input_.back().bytes.size() + bytes.size();
            if (next + writingBytes_ > byteLimit) return PasteResult::QueueFull;
            input_.back().bytes = std::move(bytes);
            inputBytes_ = next;
            return PasteResult::Queued;
        }
        if (input_.size() >= itemLimit || inputBytes_ + writingBytes_ + bytes.size() > byteLimit)
            return PasteResult::QueueFull;
        const auto size = bytes.size();
        // A reply can pass queued paste, but the writer never injects bytes
        // into a paste that has already started.
        if (priority == InputPriority::Reply) {
            const auto paste = std::ranges::find(input_, InputPriority::Bulk, &Input::priority);
            input_.insert(paste, Input{std::move(bytes), priority, motion});
        } else input_.push_back({std::move(bytes), priority, motion});
        inputBytes_ += size;
        if (priority == InputPriority::Interrupt) {
            ++pasteInterrupt_;
            std::erase_if(input_, [&](const Input& input) {
                if (input.priority != InputPriority::Bulk) return false;
                inputBytes_ -= input.bytes.size();
                return true;
            });
        }
    }
    queued_.notify_one();
    return PasteResult::Queued;
}

void Terminal::stopWriter() {
    {
        std::lock_guard lock(queueMutex_);
        writerStopped_ = true;
        input_.clear();
        inputBytes_ = 0;
    }
    queued_.notify_all();
}

std::optional<unsigned> Terminal::reportReady(std::string_view bytes, bool trace) {
    if (!benchmarkEnabled() || stressFinished_) return {};
    constexpr std::string_view ready = "STILL:[READY]";
    constexpr std::string_view start = "STILL:[STRESS-BEGIN]";
    constexpr std::string_view end = "STILL:[STRESS-END]";
    const auto retained = benchmarkTail_.size();
    benchmarkTail_.append(bytes);
    if (!readyReported_ && benchmarkTail_.find(ready) != std::string::npos) {
        readyReported_ = true;
        benchmarkEvent(L"shell-ready");
    }
    if (!stressStarted_ && benchmarkTail_.find(start) != std::string::npos) {
        stressStarted_ = true;
        benchmarkStress_ = true;
        benchmarkEvent(L"stress-begin");
    }
    if (stressStarted_ && benchmarkTail_.find(end) != std::string::npos) {
        stressFinished_ = true;
        benchmarkStress_ = false;
        benchmarkEvent(L"stress-end");
    }
    std::optional<unsigned> update;
    if (trace && benchmarkStress_) {
        constexpr std::string_view prefix = "STILL-FRAME-";
        constexpr size_t digits = 4;
        constexpr size_t overlap = prefix.size() + digits - 1;
        const auto first = retained > overlap ? retained - overlap : 0;
        const auto marker = benchmarkTail_.find(prefix, first);
        if (marker != std::string::npos && marker + prefix.size() + digits <= benchmarkTail_.size()) {
            const auto code = std::string_view(benchmarkTail_).substr(marker + prefix.size(), digits);
            if (std::all_of(code.begin(), code.end(), [](char c) { return c >= '0' && c <= '9'; })) {
                unsigned index = 0;
                for (char c : code) index = index * 10 + static_cast<unsigned>(c - '0');
                update = index;
            }
        }
    }
    if (benchmarkTail_.size() > start.size())
        benchmarkTail_.erase(0, benchmarkTail_.size() - start.size());
    return update;
}

void Terminal::consumeOutput(const uint8_t* bytes, size_t size) {
    std::unique_lock lock(terminalMutex_);
#ifdef STILL_SMOKE_TESTS
    if (outputFixture_) outputFixture_->append(view({bytes, size}));
#endif
    terminalGraphics_->write(*this, view({bytes, size}), lock);
    bytesSinceFrame_ += size;
    const bool reporting = hasMode(terminal_, GHOSTTY_MODE_FOCUS_EVENT);
    if (reporting && !focusReporting_ && focused_) sendFocusReport(true);
    focusReporting_ = reporting;
    reportColorSchemeLocked();
    wakeScrollbackCompressionLocked();
}

void Terminal::reportColorSchemeLocked() {
    if (!hasMode(terminal_, GHOSTTY_MODE_REPORT_COLOR_SCHEME)) {
        lastColorScheme_.reset();
        return;
    }
    GhosttyColorScheme scheme{};
    if (!colorScheme(terminal_, scheme) || lastColorScheme_ == scheme) return;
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
    std::lock_guard lock(terminalMutex_);
    return std::exchange(windowResizeRequest_, std::nullopt);
}

void Terminal::programStatusChanged() {
    if (!programStatusChanged_.exchange(true)) notify();
}

void Terminal::updateProgramStatus(const GhosttyTerminalProgramStatus& report) {
    constexpr size_t maxRecords = 128;
    const auto id = view(report.id);
    if (report.state == GHOSTTY_PROGRAM_STATUS_STATE_CLEAR) {
        const auto count = std::erase_if(programRecords_, [&](const ProgramRecord& record) {
            return id.empty() || record.id == id ||
                (record.id.starts_with(id) && record.id.size() > id.size() && record.id[id.size()] == '/');
        });
        if (count) programStatusChanged();
        return;
    }
    ProgramRecord record{std::string(id), report.state, report.kind, report.progress,
                         statusText(report.title), statusText(report.message)};
    std::erase_if(programRecords_, [&](const ProgramRecord& old) { return old.id == record.id; });
    if (programRecords_.size() == maxRecords) programRecords_.pop_front();
    programRecords_.push_back(std::move(record));
    programStatusChanged();
}

void Terminal::settleProgramStatusLocked() {
    const auto count = std::erase_if(programRecords_, [](const ProgramRecord& record) {
        return record.state != GHOSTTY_PROGRAM_STATUS_STATE_DONE && record.state != GHOSTTY_PROGRAM_STATUS_STATE_ERROR;
    });
    if (count) programStatusChanged();
}

void Terminal::updateCommandStatus(const GhosttyTerminalSemanticPrompt& event) {
    if (event.kind == GHOSTTY_SEMANTIC_PROMPT_PROMPT_START) {
        if (event.prompt_kind != GHOSTTY_SEMANTIC_PROMPT_PROMPT_PRIMARY) return;
        settleProgramStatusLocked();
    }
    if (event.kind == GHOSTTY_SEMANTIC_PROMPT_OUTPUT_START) commandExitCode_.reset();
    if (event.kind == GHOSTTY_SEMANTIC_PROMPT_COMMAND_END)
        commandExitCode_ = event.has_exit_code ? std::optional<int32_t>(event.exit_code) : std::nullopt;
    if (commandStage_ != event.kind || event.kind == GHOSTTY_SEMANTIC_PROMPT_COMMAND_END) {
        commandStage_ = event.kind;
        programStatusChanged();
    }
}

Terminal::ProgramSummary Terminal::programSummary() {
    std::lock_guard lock(terminalMutex_);
    ProgramSummary summary;
    if (commandExitCode_ && *commandExitCode_ != 0)
        summary = {4, L"Command exited " + std::to_wstring(*commandExitCode_)};
    else if (commandExitCode_)
        summary = {1, L"Command completed"};
    else if (!done_ && commandStage_ == GHOSTTY_SEMANTIC_PROMPT_OUTPUT_START)
        summary = {1, L"Command running"};
    const ProgramRecord* best = nullptr;
    auto priority = summary.priority;
    for (auto iter = programRecords_.rbegin(); iter != programRecords_.rend(); ++iter) {
        const auto candidate = programPriority(iter->state);
        if (candidate > priority) {
            priority = candidate;
            best = &*iter;
        }
    }
    if (!best) return summary;
    std::wstring label;
    switch (best->state) {
    case GHOSTTY_PROGRAM_STATUS_STATE_ERROR: label = L"Program error"; break;
    case GHOSTTY_PROGRAM_STATUS_STATE_BLOCKED:
        switch (best->kind) {
        case GHOSTTY_PROGRAM_STATUS_KIND_PERMISSION: label = L"Permission requested"; break;
        case GHOSTTY_PROGRAM_STATUS_KIND_QUESTION: label = L"Question pending"; break;
        case GHOSTTY_PROGRAM_STATUS_KIND_AUTH: label = L"Authentication requested"; break;
        default: label = L"Program waiting"; break;
        }
        break;
    case GHOSTTY_PROGRAM_STATUS_STATE_WORKING: label = L"Program working"; break;
    case GHOSTTY_PROGRAM_STATUS_STATE_DONE: label = L"Program completed"; break;
    default: break;
    }
    if (best->progress >= 0) label += L" " + std::to_wstring(best->progress) + L"%";
    if (!best->title.empty()) label += L" · " + best->title;
    if (!best->message.empty()) label += L" · " + best->message;
    return {priority, std::move(label)};
}

std::wstring Terminal::title() {
    std::lock_guard lock(terminalMutex_);
    if (readOnly_) {
        if (snapshotLoading()) return L"Loading snapshot · " + snapshotName_;
        if (snapshotIncomplete_) return L"Incomplete snapshot · " + snapshotName_;
        return L"Snapshot · " + snapshotName_;
    }
    GhosttyString title{};
    if (terminal_) ghostty_terminal_get(terminal_, GHOSTTY_TERMINAL_DATA_TITLE, &title);
    auto result = widen(view(title).substr(0, 256));
    for (auto& character : result) if (character < L' ') character = L' ';
    if (profile_) return result.empty() ? profile_->name : result;
    const auto slash = result.find_last_of(L"/\\");
    const auto* executable = shellExecutableName(shell_);
    if (result.empty() || _wcsicmp(result.c_str() + (slash == result.npos ? 0 : slash + 1), executable) == 0)
        return shellName(shell_);
    return result;
}

std::wstring Terminal::reportedDirectory() {
    if (readOnly_) return {};
    std::string pwd;
    {
        std::lock_guard lock(terminalMutex_);
        GhosttyString value{};
        if (terminal_) ghostty_terminal_get(terminal_, GHOSTTY_TERMINAL_DATA_PWD, &value);
        pwd = view(value);
    }
    return localDirectory(pwd);
}

std::wstring Terminal::directory() {
    auto directory = reportedDirectory();
    return directory.empty() ? config_.directory : directory;
}

std::wstring Terminal::retryDirectory() {
    auto directory = reportedDirectory();
    if (!directory.empty()) return directory;
    return directoryExists(initialDirectory_) ? initialDirectory_ : config_.directory;
}

std::wstring Terminal::status() {
    std::lock_guard lock(statusMutex_);
    if (!ready_) return L"Could not initialize the terminal.";
    if (ioFailed_ && done_) {
        if (const auto error = readError_.load())
            return L"Session I/O failed reading output (Windows error " + std::to_wstring(error) + L").";
        if (const auto error = writeError_.load())
            return L"Session I/O failed writing input (Windows error " + std::to_wstring(error) + L").";
        if (const auto error = waitError_.load())
            return L"Session I/O failed waiting for the child (Windows error " + std::to_wstring(error) + L").";
        return L"Session I/O failed.";
    }
    return status_;
}

void Terminal::applyLiveConfig(const Config& config, bool colorsChanged) noexcept {
    std::lock_guard lock(terminalMutex_);
    config_.scrollOnInput = config.scrollOnInput;
    if (terminal_) ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_TITLE_REPORT, &config.titleReport);
    bellEnabled_ = config.bell;
    if (!bellEnabled_) bellPending_ = false;
    if (terminal_ && colorsChanged) applyTerminalColors(config);
}

void Terminal::applyTerminalColors(const ThemeColors& colors, bool initial) noexcept {
    const auto set = [&](GhosttyTerminalOption option, uint32_t color, uint32_t previous) {
        if (!initial && color == previous) return;
        const auto value = rgb(color);
        ghostty_terminal_set(terminal_, option, color == DefaultThemeColor ? nullptr : &value);
    };
    set(GHOSTTY_TERMINAL_OPT_COLOR_FOREGROUND, colors.foreground, terminalColors_.foreground);
    set(GHOSTTY_TERMINAL_OPT_COLOR_BACKGROUND, colors.background, terminalColors_.background);
    set(GHOSTTY_TERMINAL_OPT_COLOR_CURSOR, colors.cursor, terminalColors_.cursor);
    if (initial || colors.ansi != terminalColors_.ansi) {
        std::array<GhosttyColorRgb, 256> palette{};
        ghostty_color_palette_default(palette.data());
        for (size_t index = 0; index < colors.ansi.size(); ++index)
            if (colors.ansi[index] != DefaultThemeColor) palette[index] = rgb(colors.ansi[index]);
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_COLOR_PALETTE, palette.data());
    }
    const bool schemeChanged = colors.background != terminalColors_.background;
    themeRedraw_ |= !initial && (schemeChanged || colors.foreground != terminalColors_.foreground ||
        colors.cursor != terminalColors_.cursor || colors.cursorText != terminalColors_.cursorText ||
        colors.selectionForeground != terminalColors_.selectionForeground ||
        colors.selectionBackground != terminalColors_.selectionBackground || colors.ansi != terminalColors_.ansi);
    terminalColors_ = colors;
    if (!initial && schemeChanged) reportColorSchemeLocked();
}

PasteResult Terminal::key(GhosttyKey key, GhosttyMods mods, GhosttyKeyAction action, std::string_view text,
                          uint32_t baseCodepoint, unsigned repeat, GhosttyKeyEventWin32 win32, bool interactive) {
    if (!ready_ || done_) return PasteResult::Unavailable;
    std::lock_guard lock(terminalMutex_);
    repeat = action == GHOSTTY_KEY_ACTION_RELEASE ? 1 : std::clamp(repeat, 1u, 65535u);
    const auto encoded = keyboard_.encode(terminal_, key, mods, action, text, baseCodepoint, win32);
    if (!encoded) return PasteResult::Unavailable;
    constexpr auto chord = GHOSTTY_MODS_CTRL | GHOSTTY_MODS_SHIFT | GHOSTTY_MODS_ALT | GHOSTTY_MODS_SUPER;
    const bool interrupt = key == GHOSTTY_KEY_C && (mods & chord) == GHOSTTY_MODS_CTRL &&
                           action != GHOSTTY_KEY_ACTION_RELEASE;
    const auto priority = interrupt ? InputPriority::Interrupt :
        action == GHOSTTY_KEY_ACTION_RELEASE ? InputPriority::Control : InputPriority::Normal;
    PasteResult queued;
    if (repeat == 1) {
        if (encoded->empty()) return PasteResult::Queued;
        queued = send(*encoded, priority);
    } else {
        std::string bytes;
        auto repeated = encoded;
        if (action == GHOSTTY_KEY_ACTION_PRESS) {
            bytes = *encoded;
            --repeat;
            repeated = keyboard_.encode(terminal_, key, mods, GHOSTTY_KEY_ACTION_REPEAT, text, baseCodepoint, win32);
            if (!repeated) return PasteResult::Unavailable;
        }
        if (bytes.size() > InputCapacity || repeated->size() > (InputCapacity - bytes.size()) / repeat)
            return PasteResult::QueueFull;
        bytes.reserve(bytes.size() + repeat * repeated->size());
        if (!repeated->empty()) {
            for (unsigned index = 0; index < repeat; ++index) bytes.append(*repeated);
        }
        if (bytes.empty()) return PasteResult::Queued;
        queued = sendOwned(std::move(bytes), priority);
    }
    if (action != GHOSTTY_KEY_ACTION_RELEASE) followInput(queued, interactive);
    return queued;
}

PasteResult Terminal::commitText(std::string_view text) {
    if (!ready_ || done_ || text.empty()) return PasteResult::Unavailable;
    std::lock_guard lock(terminalMutex_);
    const auto result = send(text);
    followInput(result, true);
    return result;
}

void Terminal::followInput(PasteResult result, bool interactive) {
    if (result != PasteResult::Queued) return;
    constexpr ULONGLONG interactiveOutputWindowMs = 32;
    if (interactive) interactiveOutputUntil_ = GetTickCount64() + interactiveOutputWindowMs;
    if (config_.scrollOnInput) {
        GhosttyTerminalScrollViewport bottom{};
        bottom.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM;
        ghostty_terminal_scroll_viewport(terminal_, bottom);
    }
}

bool Terminal::mouse(GhosttyMouseAction action, GhosttyMouseButton button, GhosttyMods mods,
                     float x, float y, bool held) {
    if (!ready_ || done_ || (mods & GHOSTTY_MODS_SHIFT)) return false;
    std::lock_guard lock(terminalMutex_);
    if (!reportsMouse(terminal_)) return false;
    ghostty_mouse_encoder_set_from_terminal(mouseEncoder_, terminal_);
    GhosttyMouseEncoderSize size{};
    size.size = sizeof(size);
    size.screen_width = appliedSize_.columns * appliedSize_.width;
    size.screen_height = appliedSize_.rows * appliedSize_.height;
    size.cell_width = appliedSize_.width;
    size.cell_height = appliedSize_.height;
    ghostty_mouse_encoder_set(mouseEncoder_, GHOSTTY_MOUSE_ENCODER_OPT_SIZE, &size);
    ghostty_mouse_encoder_set(mouseEncoder_, GHOSTTY_MOUSE_ENCODER_OPT_ANY_BUTTON_PRESSED, &held);
    ghostty_mouse_event_set_action(mouseEvent_, action);
    if (button == GHOSTTY_MOUSE_BUTTON_UNKNOWN) ghostty_mouse_event_clear_button(mouseEvent_);
    else ghostty_mouse_event_set_button(mouseEvent_, button);
    ghostty_mouse_event_set_mods(mouseEvent_, mods);
    if (action == GHOSTTY_MOUSE_ACTION_RELEASE || (held && action == GHOSTTY_MOUSE_ACTION_MOTION)) {
        x = std::clamp(x, 0.f, static_cast<float>(size.screen_width - 1));
        y = std::clamp(y, 0.f, static_cast<float>(size.screen_height - 1));
    }
    ghostty_mouse_event_set_position(mouseEvent_, {x, y});
    uint8_t output[128];
    size_t written = 0;
    if (ghostty_mouse_encoder_encode(mouseEncoder_, mouseEvent_, output, sizeof(output), &written) == GHOSTTY_SUCCESS)
        send(view({output, written}),
             action == GHOSTTY_MOUSE_ACTION_RELEASE ? InputPriority::Control : InputPriority::Normal,
             action == GHOSTTY_MOUSE_ACTION_MOTION);
    return true;
}

bool Terminal::mouseReporting() {
    if (!ready_ || done_) return false;
    std::lock_guard lock(terminalMutex_);
    return reportsMouse(terminal_);
}

void Terminal::wheel(bool positive, GhosttyMods mods, float x, float y, bool held, bool horizontal) {
    const auto button = horizontal ? (positive ? GHOSTTY_MOUSE_BUTTON_SEVEN : GHOSTTY_MOUSE_BUTTON_SIX)
                                   : (positive ? GHOSTTY_MOUSE_BUTTON_FOUR : GHOSTTY_MOUSE_BUTTON_FIVE);
    if (mouse(GHOSTTY_MOUSE_ACTION_PRESS, button, mods, x, y, held) || horizontal) return;
    bool alternateScroll = false;
    if (ready_ && !done_ && !(mods & GHOSTTY_MODS_SHIFT)) {
        std::lock_guard lock(terminalMutex_);
        GhosttyTerminalScreen screen{};
        alternateScroll = hasMode(terminal_, GHOSTTY_MODE_MOUSE_ALTERNATE_SCROLL) &&
            ghostty_terminal_get(terminal_, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen) == GHOSTTY_SUCCESS &&
            screen == GHOSTTY_TERMINAL_SCREEN_ALTERNATE;
    }
    if (alternateScroll) {
        key(positive ? GHOSTTY_KEY_ARROW_UP : GHOSTTY_KEY_ARROW_DOWN, mods, GHOSTTY_KEY_ACTION_PRESS);
    } else {
        scroll(positive ? -3 : 3);
    }
}

void Terminal::focus(bool focused) {
    if (!ready_ || done_) return;
    std::lock_guard lock(terminalMutex_);
    if (std::exchange(focused_, focused) == focused) return;
    if (!focused) {
        kittyPaste_.reset();
        std::lock_guard clipboardLock(clipboardMutex_);
        if (clipboardReadRequested_ == ClipboardPolicy::Ask) {
            clipboardReadRequested_.reset();
            clipboardReadInFlight_ = false;
            sendClipboardRead({});
        }
        if (clipboardWrite_ && clipboardWrite_->policy == ClipboardPolicy::Ask) clipboardWrite_.reset();
    }
    if (focusReporting_) sendFocusReport(focused);
}

void Terminal::sendFocusReport(bool focused) {
    std::array<uint8_t, 8> bytes{};
    size_t length = 0;
    if (ghostty_focus_encode(focused ? GHOSTTY_FOCUS_GAINED : GHOSTTY_FOCUS_LOST,
                             bytes.data(), bytes.size(), &length) == GHOSTTY_SUCCESS)
        send(view({bytes.data(), length}), InputPriority::Control);
}

bool Terminal::applicationKeypad() {
    if (!ready_ || done_) return false;
    std::lock_guard lock(terminalMutex_);
    return hasMode(terminal_, GHOSTTY_MODE_KEYPAD_KEYS) &&
           !hasMode(terminal_, GHOSTTY_MODE_IGNORE_KEYPAD_WITH_NUMLOCK);
}

void Terminal::scroll(int direction, bool byPrompt) {
    if (!ready_) return;
    std::lock_guard lock(terminalMutex_);
    GhosttyTerminalScrollViewport scroll{};
    if (byPrompt) {
        scroll.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA_PROMPT;
        scroll.value.delta_prompt = direction;
    } else {
        scroll.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA;
        scroll.value.delta = direction;
    }
    ghostty_terminal_scroll_viewport(terminal_, scroll);
}

void Terminal::scrollPage(int direction) {
    if (!ready_) return;
    std::lock_guard lock(terminalMutex_);
    GhosttyTerminalScrollbar range{};
    if (ghostty_terminal_get(terminal_, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &range) != GHOSTTY_SUCCESS ||
        range.total <= range.len) return;
    GhosttyTerminalScrollViewport scroll{};
    scroll.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA;
    scroll.value.delta = static_cast<intptr_t>(range.len) * direction;
    ghostty_terminal_scroll_viewport(terminal_, scroll);
}

void Terminal::scrollTo(double fraction) {
    if (!ready_) return;
    std::lock_guard lock(terminalMutex_);
    GhosttyTerminalScrollbar range{};
    if (ghostty_terminal_get(terminal_, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &range) != GHOSTTY_SUCCESS ||
        range.total <= range.len) return;
    GhosttyTerminalScrollViewport scroll{};
    if (fraction >= 1) {
        scroll.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM;
    } else {
        scroll.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_ROW;
        scroll.value.row = static_cast<uint64_t>(std::max(0., fraction) * (range.total - range.len) + .5);
    }
    ghostty_terminal_scroll_viewport(terminal_, scroll);
}
std::wstring Terminal::linkAt(int column, int row) {
    if (!ready_ || column < 0 || row < 0) return {};
    std::lock_guard lock(terminalMutex_);
    return linkAtLocked(column, row);
}

std::wstring Terminal::linkAtLocked(int column, int row, LinkRange* range) {
    const int columns = appliedSize_.columns, rows = appliedSize_.rows;
    if (column < 0 || column >= columns || row < 0 || row >= rows) return {};
    const auto index = static_cast<ptrdiff_t>(row) * columns + column;
    const auto cellCount = static_cast<ptrdiff_t>(rows) * columns;
    GhosttyGridRef ref{};
    if (ghostty_terminal_grid_ref(terminal_, viewportPoint(column, row), &ref) != GHOSTTY_SUCCESS) return {};

    const auto linkCell = [&](GhosttyGridRef& cell, int x, int y) {
        GhosttyCell raw{};
        GhosttyCellWide wide{};
        if (x > 0 && ghostty_grid_ref_cell(&cell, &raw) == GHOSTTY_SUCCESS &&
            ghostty_cell_get(raw, GHOSTTY_CELL_DATA_WIDE, &wide) == GHOSTTY_SUCCESS &&
            wide == GHOSTTY_CELL_WIDE_SPACER_TAIL)
            ghostty_terminal_grid_ref(terminal_, viewportPoint(x - 1, y), &cell);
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
                    if (ghostty_terminal_grid_ref(terminal_, viewportPoint(x, y), &neighbor)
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
    if (ghostty_terminal_point_from_grid_ref(terminal_, &ref, point.tag, &point.value.coordinate)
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
        if (next < 0 || next >= appliedSize_.columns) {
            GhosttyGridRef edge{};
            GhosttyRow line{};
            bool wrapped = false;
            if ((step < 0 && y == 0) ||
                ghostty_terminal_grid_ref(terminal_, cellPoint, &edge) != GHOSTTY_SUCCESS ||
                ghostty_grid_ref_row(&edge, &line) != GHOSTTY_SUCCESS ||
                ghostty_row_get(line, step < 0 ? GHOSTTY_ROW_DATA_WRAP_CONTINUATION : GHOSTTY_ROW_DATA_WRAP,
                               &wrapped) != GHOSTTY_SUCCESS || !wrapped) return 0;
            x = step < 0 ? appliedSize_.columns - 1 : 0;
            y = step < 0 ? y - 1 : y + 1;
        } else x = static_cast<uint16_t>(next);
        GhosttyGridRef neighbor{};
        if (ghostty_terminal_grid_ref(terminal_, cellPoint, &neighbor) != GHOSTTY_SUCCESS) return 0;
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
    std::lock_guard lock(terminalMutex_);
    const GhosttySelectionGestureGeometry geometry{appliedSize_.columns, appliedSize_.width, 0,
                                                    appliedSize_.rows * appliedSize_.height};
    const int gridWidth = static_cast<int>(geometry.columns * geometry.cell_width);
    const int gridHeight = static_cast<int>(geometry.screen_height);
    x = std::clamp(x, 0, gridWidth - 1);
    y = std::clamp(y, 0, gridHeight - 1);
    const auto point = viewportPoint(x / static_cast<int>(appliedSize_.width), y / static_cast<int>(appliedSize_.height));
    const GhosttySurfacePosition position{static_cast<double>(x),
        static_cast<double>(scrollDirection < 0 ? -1 : scrollDirection > 0 ? gridHeight : y)};
    if (begin) {
        ghostty_selection_gesture_reset(selectionGesture_, terminal_);
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SELECTION, nullptr);
        searchSelection_ = false;
    }
    GhosttyGridRef ref{};
    if (ghostty_terminal_grid_ref(terminal_, point, &ref) != GHOSTTY_SUCCESS) return;
    const auto event = begin ? selectionPress_ : selectionDrag_;
    if (ghostty_selection_gesture_event_set(event, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_REF, &ref) != GHOSTTY_SUCCESS ||
        ghostty_selection_gesture_event_set(event, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_POSITION, &position)
            != GHOSTTY_SUCCESS) return;
    if (begin) {
        // Win32 has already classified the click. Use an untimed press with its selected granularity.
        auto behavior = GHOSTTY_SELECTION_GESTURE_BEHAVIOR_CELL;
        if (line) behavior = GHOSTTY_SELECTION_GESTURE_BEHAVIOR_LINE;
        else if (word) behavior = GHOSTTY_SELECTION_GESTURE_BEHAVIOR_WORD;
        const GhosttySelectionGestureBehaviors behaviors{behavior, behavior, behavior};
        if (ghostty_selection_gesture_event_set(event, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_BEHAVIORS, &behaviors)
            != GHOSTTY_SUCCESS) return;
    } else {
        if (ghostty_selection_gesture_event_set(event, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_GEOMETRY, &geometry)
                != GHOSTTY_SUCCESS ||
            ghostty_selection_gesture_event_set(event, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_RECTANGLE, &rectangle)
                != GHOSTTY_SUCCESS) return;
    }

    GhosttySelection selection{};
    auto result = ghostty_selection_gesture_event(selectionGesture_, terminal_, event, &selection);
    if (!begin && scrollDirection && (result == GHOSTTY_SUCCESS || result == GHOSTTY_NO_VALUE)) {
        if (ghostty_selection_gesture_event_set(selectionScroll_, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_RECTANGLE,
                                                &rectangle) != GHOSTTY_SUCCESS ||
            ghostty_selection_gesture_event_set(selectionScroll_, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_VIEWPORT,
                                                &point.value.coordinate) != GHOSTTY_SUCCESS ||
            ghostty_selection_gesture_event_set(selectionScroll_, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_GEOMETRY, &geometry)
                != GHOSTTY_SUCCESS ||
            ghostty_selection_gesture_event_set(selectionScroll_, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_POSITION, &position)
                != GHOSTTY_SUCCESS) return;
        result = ghostty_selection_gesture_event(selectionGesture_, terminal_, selectionScroll_, &selection);
    }
    if (result == GHOSTTY_SUCCESS) {
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SELECTION, &selection);
        searchSelection_ = false;
    } else if (!begin && !scrollDirection && result == GHOSTTY_NO_VALUE &&
               ghostty_selection_gesture_get(selectionGesture_, terminal_, GHOSTTY_SELECTION_GESTURE_DATA_ANCHOR, &ref)
                   == GHOSTTY_SUCCESS) {
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SELECTION, nullptr);
        searchSelection_ = false;
    }
}

void Terminal::selectAll() {
    if (!ready_) return;
    std::lock_guard lock(terminalMutex_);
    GhosttySelection selection{};
    if (ghostty_terminal_select_all(terminal_, &selection) == GHOSTTY_SUCCESS &&
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SELECTION, &selection) == GHOSTTY_SUCCESS)
        searchSelection_ = false;
}

bool Terminal::trackCommandOutput(POINT cell) {
    if (!ready_) return false;
    std::lock_guard lock(terminalMutex_);
    if (commandCell_) ghostty_tracked_grid_ref_free(std::exchange(commandCell_, nullptr));
    if (cell.x < 0 || cell.y < 0 || cell.x >= appliedSize_.columns || cell.y >= appliedSize_.rows) return false;
    if (ghostty_terminal_grid_ref_track(terminal_, viewportPoint(cell.x, cell.y), &commandCell_) != GHOSTTY_SUCCESS)
        return false;
    GhosttySelection selection{};
    return commandSelectionLocked(commandCell_, selection);
}

bool Terminal::commandSelectionLocked(GhosttyTrackedGridRef cell, GhosttySelection& selection) {
    GhosttyGridRef ref{};
    return cell && ghostty_tracked_grid_ref_snapshot(cell, &ref) == GHOSTTY_SUCCESS &&
        ghostty_terminal_select_output(terminal_, &ref, &selection) == GHOSTTY_SUCCESS;
}

std::string Terminal::exportOutput(OutputRange range, GhosttyFormatterFormat format) {
    if (!ready_) return {};
    std::lock_guard lock(terminalMutex_);
    GhosttySelection selection{};
    switch (range) {
    case OutputRange::Viewport:
        if (ghostty_terminal_grid_ref(terminal_, viewportPoint(0, 0), &selection.start) != GHOSTTY_SUCCESS ||
            ghostty_terminal_grid_ref(terminal_, viewportPoint(appliedSize_.columns - 1, appliedSize_.rows - 1),
                                      &selection.end) != GHOSTTY_SUCCESS) return {};
        break;
    case OutputRange::Selection:
        if (ghostty_terminal_get(terminal_, GHOSTTY_TERMINAL_DATA_SELECTION, &selection) != GHOSTTY_SUCCESS) return {};
        break;
    case OutputRange::History:
        if (ghostty_terminal_select_all(terminal_, &selection) != GHOSTTY_SUCCESS) return {};
        break;
    }
    return formatOutput(terminal_, selection, format);
}

void Terminal::endSelectionGesture() {
    if (!ready_) return;
    std::lock_guard lock(terminalMutex_);
    ghostty_selection_gesture_reset(selectionGesture_, terminal_);
}

void Terminal::clearSearch() {
    if (!ready_) return;
    std::lock_guard lock(terminalMutex_);
    clearSearchSelectionLocked();
    if (search_) ghostty_search_free(std::exchange(search_, nullptr));
    needle_.clear();
    searchNeedsFeed_ = false;
}

void Terminal::clearSearchSelectionLocked() {
    if (std::exchange(searchSelection_, false))
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SELECTION, nullptr);
}

void Terminal::clearScreen() {
    if (!ready_ || readOnly_) return;
    std::lock_guard lock(terminalMutex_);
    terminalGraphics_->requestClear(*this);
}

void Terminal::clearScreenLocked() {
    ghostty_selection_gesture_reset(selectionGesture_, terminal_);
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SELECTION, nullptr);
    searchSelection_ = false;
    terminalGraphics_->clearScreen(terminal_);
    constexpr std::string_view erase = "\x1b[H\x1b[2J";
    ghostty_terminal_vt_write(terminal_, reinterpret_cast<const uint8_t*>(erase.data()), erase.size());
    GhosttyTerminalScrollViewport bottom{};
    bottom.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM;
    ghostty_terminal_scroll_viewport(terminal_, bottom);
}

bool Terminal::hasSelection() {
    if (!ready_) return false;
    std::lock_guard lock(terminalMutex_);
    GhosttySelection selection{};
    return ghostty_terminal_get(terminal_, GHOSTTY_TERMINAL_DATA_SELECTION, &selection) == GHOSTTY_SUCCESS;
}

std::wstring Terminal::copy(std::string* html, bool commandOutput) {
    if (html) html->clear();
    if (!ready_) return {};
    std::lock_guard lock(terminalMutex_);
    GhosttySelection selection{};
    if (commandOutput) {
        if (!commandSelectionLocked(commandCell_, selection)) return {};
    } else if (ghostty_terminal_get(terminal_, GHOSTTY_TERMINAL_DATA_SELECTION, &selection) != GHOSTTY_SUCCESS)
        return {};
    auto text = widen(formatOutput(terminal_, selection, GHOSTTY_FORMATTER_FORMAT_PLAIN));
    if (html && !text.empty()) {
        *html = formatOutput(terminal_, selection, GHOSTTY_FORMATTER_FORMAT_HTML);
        inlineHtmlPalette(terminal_, *html);
    }
    return text;
}

bool Terminal::usesKittyPasteEvents() {
    if (!ready_ || done_) return false;
    std::lock_guard lock(terminalMutex_);
    return focused_ && clipboardReadPolicy() != ClipboardPolicy::Deny &&
           hasMode(terminal_, GHOSTTY_MODE_KITTY_PASTE_EVENTS);
}

PasteResult Terminal::pasteClipboard(const still::ClipboardReadRequest& clipboard) {
    if (!ready_ || done_) return PasteResult::Unavailable;
    if (clipboard.result == still::ClipboardRead::Success ||
        clipboard.result == still::ClipboardRead::Image ||
        clipboard.result == still::ClipboardRead::TooLarge) {
        std::lock_guard lock(terminalMutex_);
        if (focused_ && clipboardReadPolicy() != ClipboardPolicy::Deny &&
            hasMode(terminal_, GHOSTTY_MODE_KITTY_PASTE_EVENTS)) {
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
                kittyPaste_.reset();
                const auto result = encodePaste(paste);
                if (result == PasteResult::Queued) kittyPaste_.emplace(std::move(snapshot));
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
    case still::ClipboardRead::Denied:
        return PasteResult::ClipboardDenied;
    case still::ClipboardRead::Unavailable:
        return PasteResult::ClipboardUnavailable;
    }
    return PasteResult::ClipboardUnavailable;
}

PasteResult Terminal::paste(std::wstring_view text, bool allowUnsafe) {
    if (!ready_ || done_) return PasteResult::Unavailable;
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
    std::lock_guard lock(terminalMutex_);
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
    pasteOverflow_ = false;
    pasteBuffer_ = &encoded;
    const auto result = ghostty_terminal_paste(terminal_, &paste, nullptr);
    pasteBuffer_ = nullptr;
    if (result == GHOSTTY_REJECTED) return PasteResult::NeedsConfirmation;
    if (result != GHOSTTY_SUCCESS) return PasteResult::Unavailable;
    if (pasteOverflow_) return PasteResult::QueueFull;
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
        std::lock_guard lock(terminalMutex_);
        if (!search_ && ghostty_search_new(nullptr, &search_, terminal_) != GHOSTTY_SUCCESS)
            return L"Search unavailable";
        if (query != needle_) {
            clearSearchSelectionLocked();
            auto value = vtString(query);
            if (ghostty_search_set(search_, GHOSTTY_SEARCH_OPT_NEEDLE, &value) != GHOSTTY_SUCCESS)
                return L"Search unavailable";
            needle_ = std::move(query);
        }
    }
    searchBackward_ = backward;
    searchNeedsFeed_ = true;
    return advanceSearch();
}

std::optional<std::wstring> Terminal::advanceSearch() {
    if (!search_ || needle_.empty()) return std::wstring{};
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::milliseconds(2);
    for (int slice = 0; slice < 8; ++slice) {
        if (std::exchange(searchNeedsFeed_, false)) {
            std::lock_guard lock(terminalMutex_);
            if (ghostty_search_feed(search_) != GHOSTTY_SUCCESS) return L"Search unavailable";
        }
        GhosttySearchStatus status{};
        {
            // The pinned implementation may access terminal-tracked history pins.
            std::lock_guard lock(terminalMutex_);
            if (ghostty_search_tick(search_, &status) != GHOSTTY_SUCCESS) return L"Search unavailable";
        }
        if (status == GHOSTTY_SEARCH_STATUS_COMPLETE) {
            std::lock_guard lock(terminalMutex_);
            const auto result = searchBackward_ ? ghostty_search_select_prev(search_) : ghostty_search_select_next(search_);
            if (result != GHOSTTY_SUCCESS) {
                clearSearchSelectionLocked();
                return result == GHOSTTY_NO_VALUE ? L"No matches" : L"Search unavailable";
            }
            GhosttySelection match{};
            if (ghostty_search_get(search_, GHOSTTY_SEARCH_DATA_SELECTED_MATCH, &match) != GHOSTTY_SUCCESS)
                return L"No matches";
            size_t index = 0, total = 0;
            ghostty_search_get(search_, GHOSTTY_SEARCH_DATA_SELECTED_INDEX, &index);
            ghostty_search_get(search_, GHOSTTY_SEARCH_DATA_TOTAL_MATCHES, &total);
            searchSelection_ = ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SELECTION, &match) == GHOSTTY_SUCCESS;
            return std::to_wstring(index + 1) + L" / " + std::to_wstring(total);
        }
        searchNeedsFeed_ = status == GHOSTTY_SEARCH_STATUS_FEED_REQUIRED;
        if (Clock::now() >= deadline) break;
    }
    return std::nullopt;
}
