#include "terminal.h"
#include "diagnostics.h"
#include "png.h"
#include "shell_integration.h"
#include <bcrypt.h>
#include <delayimp.h>
#include <wincrypt.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <memory>
#include <unordered_map>
#include <utility>

namespace {
constexpr size_t InputCapacity = 8 * 1024 * 1024;
constexpr size_t InteractiveReserve = 64 * 1024;
// PSEUDOCONSOLE_GLYPH_WIDTH_GRAPHEMES from the pinned Microsoft ConPTY header.
constexpr DWORD ConptyGraphemeWidth = 0x08;
class Handle {
public:
    HANDLE value = nullptr;
    ~Handle() { reset(); }
    void reset() {
        if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
        value = nullptr;
    }
};

struct ConptyApi {
    decltype(&CreatePseudoConsole) create = nullptr;
    decltype(&ResizePseudoConsole) resize = nullptr;
    decltype(&ClosePseudoConsole) close = nullptr;
    explicit operator bool() const { return create && resize && close; }
};

const ConptyApi& conptyApi();

struct Pseudoconsole {
    HPCON value = nullptr;
    ~Pseudoconsole() { close(); }
    void close() {
        if (value) conptyApi().close(std::exchange(value, nullptr));
    }
};

void cancelIoAndJoin(std::thread& thread) {
    while (WaitForSingleObject(thread.native_handle(), 0) == WAIT_TIMEOUT) {
        CancelSynchronousIo(thread.native_handle());
        if (WaitForSingleObject(thread.native_handle(), 20) != WAIT_TIMEOUT) break;
    }
    thread.join();
}

struct Attributes {
    std::vector<std::byte> memory;
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;
    bool init(HPCON console) {
        SIZE_T bytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        if (!bytes) return false;
        memory.resize(bytes);
        auto data = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(memory.data());
        if (!InitializeProcThreadAttributeList(data, 1, 0, &bytes)) return false;
        list = data;
        return UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                         console, sizeof(console), nullptr, nullptr) != FALSE;
    }
    ~Attributes() { if (list) DeleteProcThreadAttributeList(list); }
};

// Older Windows builds can pass redirected standard handles to a ConPTY child
// even with handle inheritance disabled. Serialize the short spawn window.
struct ConsoleHandles {
    static inline std::mutex spawnMutex;
    static constexpr DWORD ids[]{STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    std::lock_guard<std::mutex> lock{spawnMutex};
    HANDLE existing[std::size(ids)]{};
    bool changed[std::size(ids)]{};
    bool ready = true;
    ConsoleHandles() {
        for (size_t index = 0; index < std::size(ids); ++index) {
            existing[index] = GetStdHandle(ids[index]);
            if (existing[index] == INVALID_HANDLE_VALUE) {
                ready = false;
                break;
            }
            if (!existing[index]) continue;
            // A null value clears the standard handle for the legacy ConPTY spawn.
            #pragma warning(suppress: 6387)
            changed[index] = SetStdHandle(ids[index], nullptr) != FALSE;
            if (!changed[index]) {
                ready = false;
                break;
            }
        }
    }
    ~ConsoleHandles() {
        for (size_t index = 0; index < std::size(ids); ++index)
            if (changed[index] && !SetStdHandle(ids[index], existing[index]))
                OutputDebugStringW(L"Still Terminal: could not restore a standard handle.\n");
    }
};

GhosttyString vtString(std::string_view value) {
    return {reinterpret_cast<const uint8_t*>(value.data()), value.size()};
}

std::string_view view(GhosttyString string) {
    if (!string.ptr) return {};
    return {reinterpret_cast<const char*>(string.ptr), string.len};
}

uint32_t rgb(GhosttyColorRgb color) {
    return (uint32_t(color.r) << 16) | (uint32_t(color.g) << 8) | color.b;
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

bool hasMode(GhosttyTerminal terminal, GhosttyMode mode) {
    GhosttyTerminalModeConfig config{};
    config.mode = mode;
    return ghostty_terminal_get(terminal, GHOSTTY_TERMINAL_DATA_MODE, &config) == GHOSTTY_SUCCESS &&
           config.value;
}

bool reportsMouse(GhosttyTerminal terminal) {
    return hasMode(terminal, GHOSTTY_MODE_MOUSE_EVENT_X10) ||
           hasMode(terminal, GHOSTTY_MODE_MOUSE_EVENT_NORMAL) ||
           hasMode(terminal, GHOSTTY_MODE_MOUSE_EVENT_BUTTON) ||
           hasMode(terminal, GHOSTTY_MODE_MOUSE_EVENT_ANY);
}

HMODULE verifiedGhostty = nullptr;

std::wstring dependencyPath(const wchar_t* name) {
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) return {};
    path.resize(length);
    const auto directory = path.find_last_of(L"\\/");
    if (directory == path.npos) return {};
    path.replace(directory + 1, path.npos, name);
    return path;
}

std::wstring powerShellIntegrationArguments() {
    // PowerShell accepts a UTF-16LE command as Base64, including quotes and newlines.
    const auto* bytes = reinterpret_cast<const BYTE*>(PowerShellIntegration);
    constexpr DWORD length = sizeof(PowerShellIntegration) - sizeof(wchar_t);
    constexpr DWORD format = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    DWORD size = 0;
    if (!CryptBinaryToStringW(bytes, length, format, nullptr, &size)) return {};
    std::wstring encoded(size, L'\0');
    if (!CryptBinaryToStringW(bytes, length, format, encoded.data(), &size)) return {};
    encoded.resize(size);
    return L" -NoExit -OutputFormat Text -EncodedCommand " + encoded;
}

bool verifyDependency(const std::wstring& path, std::string_view expected, Handle& file, DiagnosticOperation operation) {
    const auto fail = [operation](DiagnosticDomain domain, uint32_t code) {
        diagnose(operation, domain, code);
        return false;
    };
    Handle mapping;
    file.value = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    FILE_ATTRIBUTE_TAG_INFO attributes{};
    LARGE_INTEGER size{};
    if (file.value == INVALID_HANDLE_VALUE ||
        !GetFileInformationByHandleEx(file.value, FileAttributeTagInfo, &attributes, sizeof(attributes)) ||
        !GetFileSizeEx(file.value, &size)) return fail(DiagnosticDomain::Win32, GetLastError());
    if ((attributes.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
        size.QuadPart <= 0 || size.QuadPart > 64 * 1024 * 1024)
        return fail(DiagnosticDomain::Integrity, ERROR_INVALID_DATA);
    mapping.value = CreateFileMappingW(file.value, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!mapping.value) return fail(DiagnosticDomain::Win32, GetLastError());
    auto* bytes = MapViewOfFile(mapping.value, FILE_MAP_READ, 0, 0, 0);
    if (!bytes) return fail(DiagnosticDomain::Win32, GetLastError());
    BCRYPT_ALG_HANDLE algorithm{};
    std::array<uint8_t, 32> actual{};
    bool valid = false;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0) {
        valid = BCryptHash(algorithm, nullptr, 0, static_cast<PUCHAR>(bytes), static_cast<ULONG>(size.QuadPart),
                           actual.data(), static_cast<ULONG>(actual.size())) >= 0;
        BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    UnmapViewOfFile(bytes);
    if (!valid) return fail(DiagnosticDomain::Integrity, ERROR_INVALID_DATA);
    constexpr char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < actual.size(); ++i) {
        if (expected[i * 2] != hex[actual[i] >> 4] || expected[i * 2 + 1] != hex[actual[i] & 15])
            return fail(DiagnosticDomain::Integrity, ERROR_CRC);
    }
    return true;
}

HMODULE loadGhostty() {
    const auto path = dependencyPath(L"ghostty-vt.dll");
    Handle file;
    if (!verifyDependency(path, GHOSTTY_DLL_SHA256, file, DiagnosticOperation::Ghostty)) return nullptr;
    const auto module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) diagnose(DiagnosticOperation::Ghostty, DiagnosticDomain::Win32, GetLastError());
    return module;
}

const ConptyApi& conptyApi() {
    static Handle hostFile;
    static const auto api = [] {
        const auto path = dependencyPath(L"conpty.dll");
        Handle dllFile;
        if (!verifyDependency(dependencyPath(L"OpenConsole.exe"), CONPTY_HOST_SHA256, hostFile,
                              DiagnosticOperation::OpenConsole) ||
            !verifyDependency(path, CONPTY_DLL_SHA256, dllFile, DiagnosticOperation::Conpty)) {
            hostFile.reset();
            return ConptyApi{};
        }
        const auto module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) {
            diagnose(DiagnosticOperation::Conpty, DiagnosticDomain::Win32, GetLastError());
            hostFile.reset();
            return ConptyApi{};
        }
        const ConptyApi functions{
            reinterpret_cast<decltype(&CreatePseudoConsole)>(GetProcAddress(module, "ConptyCreatePseudoConsole")),
            reinterpret_cast<decltype(&ResizePseudoConsole)>(GetProcAddress(module, "ConptyResizePseudoConsole")),
            reinterpret_cast<decltype(&ClosePseudoConsole)>(GetProcAddress(module, "ConptyClosePseudoConsole")),
        };
        if (!functions) {
            diagnose(DiagnosticOperation::Conpty, DiagnosticDomain::Win32, ERROR_PROC_NOT_FOUND);
            FreeLibrary(module);
            hostFile.reset();
        }
        return functions;
    }();
    return api;
}

FARPROC WINAPI ghosttyDelayHook(unsigned notice, PDelayLoadInfo info) {
    if (notice != dliNotePreLoadLibrary || std::strcmp(info->szDll, "ghostty-vt.dll")) return nullptr;
    if (!verifiedGhostty)
        RaiseException(VcppException(ERROR_SEVERITY_ERROR, ERROR_MOD_NOT_FOUND), EXCEPTION_NONCONTINUABLE, 0, nullptr);
    return reinterpret_cast<FARPROC>(verifiedGhostty);
}

bool resolveGhosttyImports() {
    __try {
        return SUCCEEDED(__HrLoadAllImportsForDll("ghostty-vt.dll"));
    } __except (GetExceptionCode() == VcppException(ERROR_SEVERITY_ERROR, ERROR_MOD_NOT_FOUND) ||
                GetExceptionCode() == VcppException(ERROR_SEVERITY_ERROR, ERROR_PROC_NOT_FOUND)
                ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}
}

extern "C" const PfnDliHook __pfnDliNotifyHook2 = ghosttyDelayHook;

bool checkConpty() {
    return static_cast<bool>(conptyApi());
}

bool checkVt() {
    if (!verifiedGhostty) verifiedGhostty = loadGhostty();
    if (!verifiedGhostty) return false;
    if (!resolveGhosttyImports()) {
        diagnose(DiagnosticOperation::Ghostty, DiagnosticDomain::Win32, ERROR_PROC_NOT_FOUND);
        return false;
    }
    const auto* version = ghostty_version();
    if (!version || std::string_view(version) != GHOSTTY_EXPECTED_VERSION) {
        diagnose(DiagnosticOperation::Ghostty, DiagnosticDomain::Version, ERROR_REVISION_MISMATCH);
        return false;
    }
    for (auto feature : {GHOSTTY_BUILD_INFO_FEATURE_RENDER_STATE, GHOSTTY_BUILD_INFO_FEATURE_INPUT_ENCODE,
                         GHOSTTY_BUILD_INFO_FEATURE_SELECTION, GHOSTTY_BUILD_INFO_FEATURE_SEARCH,
                         GHOSTTY_BUILD_INFO_FEATURE_FORMATTER, GHOSTTY_BUILD_INFO_FEATURE_GRID_INTROSPECTION}) {
        bool enabled = false;
        if (ghostty_build_info(feature, &enabled) != GHOSTTY_SUCCESS || !enabled) {
            diagnose(DiagnosticOperation::Ghostty, DiagnosticDomain::Version, static_cast<uint32_t>(feature));
            return false;
        }
    }
    static const auto png = ghostty_sys_set(GHOSTTY_SYS_OPT_DECODE_PNG, reinterpret_cast<const void*>(&decodePng));
    if (png != GHOSTTY_SUCCESS) return false;
    return true;
}

Terminal::Terminal(HWND window, UINT_PTR id, const Config& config, std::wstring directory,
                   std::optional<Shell> shell, const LaunchProfile* profile)
    : window_(window), id_(id), config_(config), initialDirectory_(std::move(directory)),
      shell_(shell.value_or(config.shell)), profile_(profile ? std::optional(*profile) : std::nullopt),
      status_(L"Starting " + (profile_ ? profile_->name : std::wstring(shellName(shell_))) + L"…") {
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
        ghostty_mouse_event_new(nullptr, &mouseEvent_) == GHOSTTY_SUCCESS;
    if (!ready_) {
        done_ = true;
        ++instances_;
        return;
    }
    if (ghostty_render_state_image_iterator_new(nullptr, &images_) == GHOSTTY_SUCCESS) {
        const uint64_t imageBudget = 32 * 1024 * 1024;
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_KITTY_IMAGE_STORAGE_LIMIT, &imageBudget);
    }
    auto foreground = rgb(config.foreground);
    auto background = rgb(config.background);
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_COLOR_FOREGROUND, &foreground);
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_COLOR_BACKGROUND, &background);
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_BYTES, &config_.scrollback);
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
    GhosttyTerminalWritePtyFn write = [](GhosttyTerminal, void* data, const uint8_t* bytes, size_t size) noexcept {
        auto& self = *static_cast<Terminal*>(data);
        if (!self.pasteBuffer_) {
            self.send(view({bytes, size}));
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
    if (config_.bell) {
        GhosttyTerminalBellFn bell = [](GhosttyTerminal, void* data) noexcept {
            auto& self = *static_cast<Terminal*>(data);
            if (!self.bellPending_.exchange(true)) self.notify();
        };
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_BELL, reinterpret_cast<const void*>(bell));
    }
    if (profile_ && profile_->clipboardWrite) {
        GhosttyTerminalClipboardWriteFn clipboard = [](GhosttyTerminal, void* data,
                                                       const GhosttyClipboardWrite* request) noexcept {
            auto& self = *static_cast<Terminal*>(data);
            if (!self.focused_ || request->location != GHOSTTY_CLIPBOARD_LOCATION_STANDARD ||
                request->can_remember || request->name.len) return;
            for (size_t i = 0; i < request->contents_len; ++i) {
                const auto& content = request->contents[i];
                if (view(content.mime) != "text/plain") continue;
                const auto bytes = view(content.data);
                if (bytes.empty() || bytes.size() > 1024 * 1024 || bytes.find('\0') != bytes.npos) return;
                try {
                    auto text = widen(bytes);
                    if (text.empty()) return;
                    {
                        std::lock_guard lock(self.clipboardMutex_);
                        self.clipboardWrite_ = std::move(text);
                    }
                    self.notify();
                    GhosttyClipboardWriteReply reply{sizeof(reply), GHOSTTY_CLIPBOARD_WRITE_RESULT_SUCCESS, false};
                    request->reply(request, &reply);
                } catch (...) { diagnoseException(DiagnosticOperation::WindowMessage, self.id_); }
                return;
            }
        };
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_CLIPBOARD_WRITE,
                             reinterpret_cast<const void*>(clipboard));
    }
    if (profile_ && profile_->clipboardRead) {
        GhosttyTerminalClipboardReadFn clipboard = [](GhosttyTerminal, void* data,
                                                      const GhosttyClipboardRead* request) noexcept {
            auto& self = *static_cast<Terminal*>(data);
            constexpr std::string_view mime = "text/plain";
            if (!self.focused_ || request->location != GHOSTTY_CLIPBOARD_LOCATION_STANDARD ||
                request->name.len || request->mimes_len != 1 || view(request->mimes[0]) != mime ||
                request->list || request->can_remember || request->granted) return;
            try {
                constexpr size_t limit = 1024 * 1024;
                std::wstring text;
                GhosttyClipboardReadReply reply{};
                reply.size = sizeof(reply);
                const auto result = self.readFocusedClipboard(text, limit);
                const auto bytes = narrow(text);
                const GhosttyClipboardContent content{vtString(mime), vtString(bytes)};
                switch (result) {
                case still::ClipboardRead::Success:
                    if (bytes.size() > limit) return;
                    reply.result = GHOSTTY_CLIPBOARD_READ_RESULT_SUCCESS;
                    reply.contents = &content;
                    reply.contents_len = 1;
                    break;
                case still::ClipboardRead::Busy: reply.result = GHOSTTY_CLIPBOARD_READ_RESULT_BUSY; break;
                case still::ClipboardRead::Denied: reply.result = GHOSTTY_CLIPBOARD_READ_RESULT_DENIED; break;
                default: reply.result = GHOSTTY_CLIPBOARD_READ_RESULT_IO_ERROR; break;
                }
                request->reply(request, &reply);
            } catch (...) { diagnoseException(DiagnosticOperation::WindowMessage, self.id_); }
        };
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_CLIPBOARD_READ,
                             reinterpret_cast<const void*>(clipboard));
    }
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
                self.captureImages(graphics, storageGeneration);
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

still::ClipboardRead Terminal::readFocusedClipboard(std::wstring& text, size_t limit) const {
#ifdef STILL_SMOKE_TESTS
    if (clipboardReadFixture_) {
        if (clipboardReadFixture_->size() > limit) return still::ClipboardRead::TooLarge;
        text = *clipboardReadFixture_;
        return still::ClipboardRead::Success;
    }
#endif
    // The callback runs on the output worker. Query focus on the window's UI thread.
    const auto thread = GetWindowThreadProcessId(window_, nullptr);
    const auto foreground = [&] {
        GUITHREADINFO gui{sizeof(gui)};
        return thread && GetForegroundWindow() == window_ && GetGUIThreadInfo(thread, &gui) &&
               gui.hwndFocus == window_;
    };
    if (!foreground()) return still::ClipboardRead::Denied;
    const auto result = still::readClipboardText(window_, limit, text);
    return foreground() ? result : still::ClipboardRead::Denied;
}

Terminal::~Terminal() {
    stop();
    if (worker_.joinable()) worker_.join();
    if (control_) CloseHandle(control_);
    if (anchor_) ghostty_tracked_grid_ref_free(anchor_);
    if (search_) ghostty_search_free(search_);
    if (mouseEvent_) ghostty_mouse_event_free(mouseEvent_);
    if (mouseEncoder_) ghostty_mouse_encoder_free(mouseEncoder_);
    if (cells_) ghostty_render_state_row_cells_free(cells_);
    if (images_) ghostty_render_state_image_iterator_free(images_);
    if (rows_) ghostty_render_state_row_iterator_free(rows_);
    if (snapshot_) ghostty_render_state_free(snapshot_);
    if (terminal_) ghostty_terminal_free(terminal_);
    --instances_;
}

void Terminal::start() {
    if (!ready_ || worker_.joinable()) return;
    try {
        worker_ = std::thread([this] {
            try { run(); }
            catch (...) { diagnoseException(DiagnosticOperation::SessionWorker, id_); ioFailed_ = true; }
            // Run's local process, console and pipe owners are gone before the GUI may join.
            done_ = true;
            notify();
        });
    }
    catch (...) {
        diagnoseException(DiagnosticOperation::SessionWorker, id_);
        ioFailed_ = true;
        done_ = true;
        notify();
    }
}

void Terminal::stop() {
    if (!stopping_.exchange(true)) stopTime_ = GetTickCount64();
    if (control_) SetEvent(control_);
}

bool Terminal::shutdownOverdue() const {
    const auto since = stopTime_.load();
    return since && !done_ && GetTickCount64() - since >= SessionShutdownGraceMs;
}

void Terminal::notify() noexcept {
    if (!notified_.exchange(true) && !PostMessageW(window_, SessionUpdate, id_, 0)) notified_ = false;
}

std::wstring Terminal::takeClipboardWrite() {
    std::lock_guard lock(clipboardMutex_);
    return std::exchange(clipboardWrite_, {});
}

void Terminal::finish(std::wstring status, RecoveryAction recovery) {
    {
        std::lock_guard lock(terminalMutex_);
        status_ = std::move(status);
        recovery_ = recovery;
    }
    stopWriter();
}

PasteResult Terminal::send(std::string_view bytes, bool motion) noexcept {
    auto result = PasteResult::QueueFull;
    try {
        if (bytes.size() <= InputCapacity) result = queueInput(std::string(bytes), InteractiveReserve, motion);
    } catch (...) { diagnoseException(DiagnosticOperation::WriteInput, id_); }
    if (result == PasteResult::QueueFull) {
        const auto now = GetTickCount64();
        if (inputWarningUntil_ <= now) {
            inputWarningUntil_ = now + 3000;
            notify();
        }
    }
    return result;
}

const wchar_t* Terminal::warning() const {
    if (ioFailed_) return L"Session I/O failed. Restart the shell.";
    if (resizeFailed_) return L"Terminal resize failed.";
    if (inputWarningUntil_ > GetTickCount64()) return L"Input queue full. Some input was rejected.";
    return nullptr;
}

PasteResult Terminal::queueInput(std::string bytes, size_t reserve, bool motion) {
    if (bytes.empty()) return PasteResult::Queued;
    {
        std::lock_guard lock(queueMutex_);
        if (writerStopped_ || stopping_) return PasteResult::Unavailable;
        if (motion && lastInputMotion_) {
            const auto next = inputBytes_ - input_.back().size() + bytes.size();
            if (next > InputCapacity + reserve) return PasteResult::QueueFull;
            input_.back() = std::move(bytes);
            inputBytes_ = next;
            return PasteResult::Queued;
        }
        if (input_.size() >= 8192 || inputBytes_ + bytes.size() > InputCapacity + reserve)
            return PasteResult::QueueFull;
        const auto size = bytes.size();
        input_.emplace_back(std::move(bytes));
        inputBytes_ += size;
        lastInputMotion_ = motion;
    }
    queued_.notify_one();
    return PasteResult::Queued;
}

void Terminal::stopWriter() {
    {
        std::lock_guard lock(queueMutex_);
        writerStopped_ = true;
    }
    queued_.notify_all();
}

void Terminal::reportReady(std::string_view bytes) {
    if (!benchmarkEnabled() || stressFinished_) return;
    constexpr std::string_view ready = "STILL:[READY]";
    constexpr std::string_view start = "STILL:[STRESS-BEGIN]";
    constexpr std::string_view end = "STILL:[STRESS-END]";
    benchmarkTail_.append(bytes);
    if (!readyReported_ && benchmarkTail_.find(ready) != std::string::npos) {
        readyReported_ = true;
        benchmarkEvent(L"bash-ready");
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
    if (benchmarkTail_.size() > start.size())
        benchmarkTail_.erase(0, benchmarkTail_.size() - start.size());
}

void Terminal::consumeOutput(const uint8_t* bytes, size_t size) {
    std::lock_guard lock(terminalMutex_);
    ghostty_terminal_vt_write(terminal_, bytes, size);
    const bool reporting = hasMode(terminal_, GHOSTTY_MODE_FOCUS_EVENT);
    if (reporting && !focusReporting_ && focused_) send("\x1b[I");
    focusReporting_ = reporting;
}

void Terminal::run() {
    if (stopping_) return;
    // Startup errors belong in the session status, including on unattended desktops.
    SetThreadErrorMode(GetThreadErrorMode() | SEM_FAILCRITICALERRORS, nullptr);
    const bool bash = !profile_ && shell_ == Shell::Bash;
    const bool comparison = bash && !environment(L"STILL_BENCH_COMPARE_FILE").empty();
    const auto script = comparison ? environment(L"STILL_BENCH_COMPARE_SCRIPT") : std::wstring{};
    const auto executable = profile_ ? profileExecutable(*profile_) :
        comparison ? environment(L"STILL_BENCH_COMPARE_BASH") : shellPath(shell_, config_);
    const std::wstring name = profile_ ? profile_->name : shellName(shell_);
    const auto executableRecovery = bash ? RecoveryAction::LocateBash : RecoveryAction::Restart;
    if (comparison && (executable.empty() || script.empty())) {
        finish(L"The comparison requires an explicit Git Bash executable and probe script.");
        return;
    }
    if (executable.empty()) {
        diagnose(DiagnosticOperation::StartProcess, DiagnosticDomain::Win32, ERROR_FILE_NOT_FOUND, id_);
        finish(name + L" was not found.", executableRecovery);
        return;
    }
    if (!directoryExists(initialDirectory_)) {
        diagnose(DiagnosticOperation::StartProcess, DiagnosticDomain::Win32, ERROR_DIRECTORY, id_);
        finish(L"The starting folder is unavailable.", RecoveryAction::ChooseFolder);
        return;
    }

    auto reportLaunchError = [&](DWORD error) {
        diagnose(DiagnosticOperation::StartProcess, DiagnosticDomain::Win32, error, id_);
        const auto detail = L" (Windows error " + std::to_wstring(error) + L").";
        if (error == ERROR_DIRECTORY || !directoryExists(initialDirectory_)) {
            finish(L"The starting folder is unavailable" + detail, RecoveryAction::ChooseFolder);
        } else if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            finish(L"The " + name + L" executable was not found" + detail, executableRecovery);
        } else if (error == ERROR_BAD_EXE_FORMAT || error == ERROR_EXE_MACHINE_TYPE_MISMATCH) {
            finish(L"The " + name + L" executable is incompatible" + detail, executableRecovery);
        } else {
            finish(L"Could not start " + name + detail);
        }
    };
    const bool alias = !profile_ && shell_ == Shell::PowerShell7 && isAppExecutionAlias(executable);
    // App execution aliases have a reparse tag instead of an executable image.
    DWORD binaryType = 0;
    if (!alias && !GetBinaryTypeW(executable.c_str(), &binaryType)) {
        const auto error = GetLastError();
        if (error == ERROR_BAD_FORMAT || error == ERROR_BAD_EXE_FORMAT ||
            error == ERROR_INVALID_EXE_SIGNATURE || error == ERROR_EXE_MARKED_INVALID) {
            diagnose(DiagnosticOperation::StartProcess, DiagnosticDomain::Win32, error, id_);
            finish(L"The selected " + name + L" file is not a Windows executable.", executableRecovery);
        } else {
            reportLaunchError(error);
        }
        return;
    }
    if (!alias && binaryType != SCS_32BIT_BINARY && binaryType != SCS_64BIT_BINARY) {
        diagnose(DiagnosticOperation::StartProcess, DiagnosticDomain::Win32, ERROR_BAD_EXE_FORMAT, id_);
        finish(L"The selected " + name + L" file is not a Windows executable.", executableRecovery);
        return;
    }

    // On startup failure the pipe owners must close before the pseudoconsole.
    Pseudoconsole console;
    Handle inputRead, inputWrite, outputRead, outputWrite, job, process, mainThread;
    Size initialSize;
    {
        std::lock_guard lock(terminalMutex_);
        initialSize = desiredSize_;
    }
    COORD size{static_cast<SHORT>(initialSize.columns), static_cast<SHORT>(initialSize.rows)};
    if (!CreatePipe(&inputRead.value, &inputWrite.value, nullptr, 0) ||
        !CreatePipe(&outputRead.value, &outputWrite.value, nullptr, 0)) {
        const auto error = GetLastError();
        diagnose(DiagnosticOperation::CreatePipes, DiagnosticDomain::Win32, error, id_);
        finish(L"Could not create console pipes (Windows error " + std::to_wstring(error) + L").");
        return;
    }
    const auto createdConsole = checkConpty() ? conptyApi().create(size, inputRead.value, outputWrite.value,
                                                                   ConptyGraphemeWidth, &console.value)
                                              : HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
    if (FAILED(createdConsole)) {
        diagnose(DiagnosticOperation::CreatePseudoconsole, DiagnosticDomain::HResult, createdConsole, id_);
        finish(L"Could not create a Windows pseudoconsole. Copy diagnostics for the error code.");
        return;
    }
    inputRead.reset();
#ifdef STILL_SMOKE_TESTS
    if (!holdOutputWriter_)
#endif
    outputWrite.reset();
    // The child may draw its first frame immediately after ResumeThread.
    if (!resizeGrid(initialSize)) {
        finish(L"Could not initialize the terminal grid.");
        return;
    }
    Attributes attributes;
    if (!attributes.init(console.value)) {
        finish(L"Could not prepare the " + name + L" process.");
        return;
    }
    job.value = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job.value || !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation,
                                               &limits, sizeof(limits))) {
        finish(L"Could not create the " + name + L" session job.");
        return;
    }

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = attributes.list;
#ifdef STILL_SMOKE_TESTS
    if (!smokeDesktop_.empty()) startup.StartupInfo.lpDesktop = smokeDesktop_.data();
#endif
    PROCESS_INFORMATION child{};
    auto command = L"\"" + executable + L"\"";
    if (profile_ && !profile_->arguments.empty()) command += L" " + profile_->arguments;
    std::wstring integrationScript;
    const bool integrate = config_.shellIntegration && !profile_ && !comparison && !benchmarkEnabled();
    if (integrate && bash) {
        integrationScript = dependencyPath(L"still-integration.bash");
        const auto scriptAttributes = GetFileAttributesW(integrationScript.c_str());
        if (scriptAttributes == INVALID_FILE_ATTRIBUTES || (scriptAttributes & FILE_ATTRIBUTE_DIRECTORY))
            integrationScript.clear();
    }
    if (bash) {
        std::wstring arguments = L" --login -i";
#ifdef STILL_SMOKE_TESTS
        if (!smokeRcPath_.empty()) {
            arguments = L" --noprofile --rcfile \"" + smokeRcPath_ + L"\" -i";
            integrationScript.clear();
        }
#endif
        if (!integrationScript.empty()) {
            std::replace(integrationScript.begin(), integrationScript.end(), L'\\', L'/');
            arguments = L" --noprofile --login --posix -i";
        }
        wchar_t controlled[2]{};
        if (benchmarkEnabled() && GetEnvironmentVariableW(L"STILL_BENCH_CLEAN", controlled, 2))
            arguments = L" --noprofile --norc -i";
        command += arguments;
        if (comparison) command += L" \"" + script + L"\"";
    } else if (integrate && shell_ != Shell::Cmd) {
        command += powerShellIntegrationArguments();
    }
    auto environment = shellEnvironment(shell_, config_, profile(), integrationScript);
    if (stopping_) return;
    BOOL created = FALSE;
    DWORD error = 0;
    {
        ConsoleHandles handles;
        // Windows resolves an app execution alias from the quoted command line.
        if (handles.ready) created = CreateProcessW(alias ? nullptr : executable.c_str(), command.data(), nullptr, nullptr, FALSE,
                                EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
                                environment.data(), initialDirectory_.c_str(), &startup.StartupInfo, &child);
        if (!created) error = handles.ready ? GetLastError() : ERROR_INVALID_HANDLE;
    }
    if (!created) {
        reportLaunchError(error);
        return;
    }
    process.value = child.hProcess;
    mainThread.value = child.hThread;
    if (!AssignProcessToJobObject(job.value, process.value)) {
        TerminateProcess(process.value, 1);
        finish(L"Could not contain the " + name + L" process tree.");
        return;
    }

    std::thread reader;
    std::thread writer;
    std::atomic_bool abortRead{false};
    bool started = false;
    const auto signalIoFailure = [&] {
        ioFailed_ = true;
        SetEvent(control_);
    };
    const auto reportPipeFailureIfRunning = [&](DiagnosticOperation operation, std::atomic<DWORD>& error, DWORD code) {
        // Pipe closure can precede the child process handle becoming signaled.
        const DWORD exitGrace = code == ERROR_BROKEN_PIPE || code == ERROR_NO_DATA ? 150 : 0;
        if (!stopping_ && WaitForSingleObject(process.value, exitGrace) == WAIT_TIMEOUT && !stopping_) {
            error = code;
            diagnose(operation, DiagnosticDomain::Win32, code, id_);
            signalIoFailure();
        }
    };
    try {
        reader = std::thread([&] { try {
            std::vector<uint8_t> buffer(32768);
            DWORD count = 0;
            ULONGLONG nextBackgroundUpdate = 0;
            while (!abortRead) {
                const bool read = ReadFile(outputRead.value, buffer.data(),
                                           static_cast<DWORD>(buffer.size()), &count, nullptr);
                if (!read || !count) {
                    const auto code = read ? ERROR_BROKEN_PIPE : GetLastError();
                    if (!abortRead) reportPipeFailureIfRunning(DiagnosticOperation::ReadOutput, readError_, code);
                    return;
                }
#ifdef STILL_SMOKE_TESTS
                if (failNextRead_.exchange(false)) {
                    readError_ = ERROR_READ_FAULT;
                    diagnose(DiagnosticOperation::ReadOutput, DiagnosticDomain::Win32, ERROR_READ_FAULT, id_);
                    signalIoFailure();
                    return;
                }
#endif
                reportReady({reinterpret_cast<const char*>(buffer.data()), count});
                for (DWORD offset = 0; offset < count; offset += 4096)
                    consumeOutput(buffer.data() + offset, std::min<DWORD>(4096, count - offset));
                const auto now = GetTickCount64();
                if (visible_ || now >= nextBackgroundUpdate) {
                    nextBackgroundUpdate = now + 250;
                    notify();
                }
            }
        } catch (...) {
            diagnoseException(DiagnosticOperation::ReadOutput, id_);
            signalIoFailure();
        }
        });
        writer = std::thread([&] { try {
            for (;;) {
                std::string bytes;
                {
                    std::unique_lock lock(queueMutex_);
                    queued_.wait(lock, [&] { return writerStopped_ || !input_.empty(); });
                    if (writerStopped_) return;
                    bytes = std::move(input_.front());
                    input_.pop_front();
                    if (input_.empty()) lastInputMotion_ = false;
                }
                for (size_t sent = 0; sent < bytes.size() && !stopping_;) {
                    DWORD count = 0;
                    const bool written = WriteFile(inputWrite.value, bytes.data() + sent,
                                                   static_cast<DWORD>(bytes.size() - sent), &count, nullptr);
                    if (!written || !count) {
                        reportPipeFailureIfRunning(DiagnosticOperation::WriteInput, writeError_,
                                                   written ? ERROR_BROKEN_PIPE : GetLastError());
                        return;
                    }
                    sent += count;
                }
                std::lock_guard lock(queueMutex_);
                inputBytes_ -= bytes.size();
            }
        } catch (...) {
            diagnoseException(DiagnosticOperation::WriteInput, id_);
            signalIoFailure();
        } });
        started = !stopping_ && ResumeThread(mainThread.value) != DWORD(-1);
    } catch (...) {
        diagnoseException(DiagnosticOperation::SessionWorker, id_);
        started = false;
    }
    if (started) try {
        {
            std::lock_guard lock(terminalMutex_);
            status_.clear();
        }
        notify();
        if (bash && benchmarkEnabled() && !comparison) {
            send("printf 'STILL:%s\\n' '[READY]'\r");
            if (GetEnvironmentVariableW(L"STILL_BENCH_STRESS", nullptr, 0)) {
                send("printf 'STILL:%s\\n' '[STRESS-BEGIN]'; "
                     "for ((b=0;b<30;b++)); do for ((i=0;i<160;i++)); do "
                     "printf '\\033[36m%04d\\033[0m Still Terminal render workload — 运行中\\n' \"$((b*160+i))\"; "
                     "done; if IFS= read -r -s -N 1 -t .06 key; then "
                     "printf 'STILL-INPUT-%s\\n' \"$key\"; sleep .03; fi; "
                     "done; printf 'STILL:%s\\n' '[STRESS-END]'\r");
            }
        }
        HANDLE events[]{process.value, control_};
        while (!stopping_ && !ioFailed_) {
            const auto result = WaitForMultipleObjects(2, events, FALSE, INFINITE);
            if (result == WAIT_FAILED) {
                const auto waitError = GetLastError();
                waitError_ = waitError;
                diagnose(DiagnosticOperation::WaitForChild, DiagnosticDomain::Win32, waitError, id_);
                ioFailed_ = true;
            }
            if (result != WAIT_OBJECT_0 + 1 || stopping_ || ioFailed_) break;
            updateSize(size, console.value);
        }
    } catch (...) { diagnoseException(DiagnosticOperation::SessionWorker, id_); ioFailed_ = true; }
    stop();
    DWORD exitCode = 0;
    GetExitCodeProcess(process.value, &exitCode);
    stopWriter();
    if (writer.joinable()) CancelSynchronousIo(writer.native_handle());
    job.reset();
#ifdef STILL_WINDOW_TESTS
    if (const auto delay = shutdownDelay_.load()) Sleep(delay);
#endif
    // Windows 10 can block here until the output pipe is drained by the reader.
    if (!reader.joinable() || ioFailed_) {
        if (reader.joinable()) {
            abortRead = true;
            cancelIoAndJoin(reader);
        }
        outputRead.reset();
    }
    console.close();
    if (writer.joinable()) cancelIoAndJoin(writer);
    if (reader.joinable()) {
        // The console close can return before the output writer reaches EOF.
        if (WaitForSingleObject(reader.native_handle(), 1000) == WAIT_TIMEOUT) {
            abortRead = true;
            cancelIoAndJoin(reader);
        } else {
            reader.join();
        }
    }
    finish(started ? name + L" exited (" + std::to_wstring(exitCode) + L")."
                   : L"Could not start the " + name + L" session.");
}

void Terminal::resize(uint16_t columns, uint16_t rows, uint32_t width, uint32_t height) {
    if (!ready_ || stopping_ || done_ || !columns || !rows || !width || !height) return;
    std::lock_guard lock(terminalMutex_);
    const Size next{columns, rows, width, height};
    if (desiredSize_ == next && !resizeFailed_) return;
    desiredSize_ = next;
    SetEvent(control_);
}

bool Terminal::resizeGrid(Size size) {
    std::lock_guard lock(terminalMutex_);
    if (appliedSize_ == size) return true;
    if (ghostty_terminal_resize(terminal_, size.columns, size.rows, size.width, size.height) != GHOSTTY_SUCCESS)
        return false;
    appliedSize_ = size;
    return true;
}

void Terminal::updateSize(COORD& confirmed, HPCON console) {
    Size previous;
    {
        std::lock_guard lock(terminalMutex_);
        previous = appliedSize_;
    }
    for (int attempt = 0; attempt < 3 && !stopping_ && !ioFailed_; ++attempt) {
        Size requested;
        {
            std::lock_guard lock(terminalMutex_);
            requested = desiredSize_;
        }
        COORD next{static_cast<SHORT>(requested.columns), static_cast<SHORT>(requested.rows)};
        // The child can repaint as soon as ConPTY acts on the request.
        // Install the new grid first and keep the reader free to drain the pipe.
        if (resizeGrid(requested)) {
            bool confirmedRequest = confirmed.X == next.X && confirmed.Y == next.Y;
            if (!confirmedRequest) {
#ifdef STILL_SMOKE_TESTS
                if (!failNextResize_.exchange(false))
#endif
                {
                    const auto result = conptyApi().resize(console, next);
                    confirmedRequest = SUCCEEDED(result);
                    if (!confirmedRequest) diagnose(DiagnosticOperation::ResizeConsole, DiagnosticDomain::HResult, result, id_);
                }
            }
            if (confirmedRequest) {
                confirmed = next;
                resizeFailed_ = false;
                notify();
                return;
            }
        }
        if (attempt < 2) Sleep(50);
    }
    resizeGrid(previous);
    resizeFailed_ = true;
    notify();
}

void Terminal::captureImages(GhosttyKittyGraphics graphics, uint64_t storageGeneration) {
    if (!images_) return;
    uint64_t generation = 0;
    if (ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_IMAGE_PLACEMENTS_GENERATION, &generation)
        != GHOSTTY_SUCCESS ||
        (generation == imagePlacementsGeneration_ && storageGeneration == imageStorageGeneration_)) return;
    if (ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_IMAGE_ITERATOR, &images_)
        != GHOSTTY_SUCCESS) return;

    std::unordered_map<uint64_t, std::shared_ptr<const Frame::Image::Pixels>> pixels;
    for (const auto& image : snapshotImages_) pixels.try_emplace(image.generation, image.pixels);
    std::vector<Frame::Image> placements;
    while (ghostty_render_state_image_iterator_next(images_)) {
        Frame::Image image;
        uint32_t id = 0;
        const auto get = [this](GhosttyRenderStateImageData key, auto& value) {
            return ghostty_render_state_image_get(images_, key, &value) == GHOSTTY_SUCCESS;
        };
        if (!get(GHOSTTY_RENDER_STATE_IMAGE_DATA_IMAGE_ID, id) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_IMAGE_GENERATION, image.generation) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_LAYER, image.layer) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_VIEWPORT_COL, image.column) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_VIEWPORT_ROW, image.row) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_CELL_OFFSET_X, image.offsetX) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_CELL_OFFSET_Y, image.offsetY) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_PIXEL_WIDTH, image.width) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_PIXEL_HEIGHT, image.height) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_X, image.sourceX) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_Y, image.sourceY) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_WIDTH, image.sourceWidth) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_HEIGHT, image.sourceHeight)) continue;

        if (const auto found = pixels.find(image.generation); found != pixels.end()) {
            image.pixels = found->second;
        } else {
            const auto stored = ghostty_kitty_graphics_image(graphics, id);
            if (!stored) continue;
            auto decoded = std::make_shared<Frame::Image::Pixels>();
            GhosttyKittyImageFormat format{};
            GhosttyString raw{};
            if (ghostty_kitty_graphics_image_get(stored, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_WIDTH, &decoded->width)
                    != GHOSTTY_SUCCESS ||
                ghostty_kitty_graphics_image_get(stored, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_HEIGHT, &decoded->height)
                    != GHOSTTY_SUCCESS ||
                ghostty_kitty_graphics_image_get(stored, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_FORMAT, &format)
                    != GHOSTTY_SUCCESS ||
                ghostty_kitty_graphics_image_get(stored, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_PIXELS, &raw)
                    != GHOSTTY_SUCCESS) continue;
            const bool gray = format == GHOSTTY_KITTY_IMAGE_FORMAT_GRAY ||
                              format == GHOSTTY_KITTY_IMAGE_FORMAT_GRAY_ALPHA;
            const bool alpha = format == GHOSTTY_KITTY_IMAGE_FORMAT_RGBA ||
                               format == GHOSTTY_KITTY_IMAGE_FORMAT_GRAY_ALPHA;
            const size_t channels = (gray ? 1u : 3u) + alpha;
            if (!decoded->width || !decoded->height || decoded->width > 8192 || decoded->height > 8192) continue;
            const auto count = size_t{decoded->width} * decoded->height;
            if (raw.len != count * channels) continue;
            decoded->bgra.resize(count * 4);
            for (size_t i = 0; i < count; ++i) {
                const auto* src = raw.ptr + i * channels;
                auto* dst = decoded->bgra.data() + i * 4;
                const unsigned opacity = alpha ? src[channels - 1] : 255;
                const auto premultiply = [opacity](uint8_t value) {
                    return static_cast<uint8_t>((value * opacity + 127) / 255);
                };
                dst[0] = premultiply(src[gray ? 0 : 2]);
                dst[1] = premultiply(src[gray ? 0 : 1]);
                dst[2] = premultiply(src[0]);
                dst[3] = static_cast<uint8_t>(opacity);
            }
            image.pixels = std::move(decoded);
            pixels.emplace(image.generation, image.pixels);
        }
        placements.push_back(std::move(image));
    }
    snapshotImages_ = std::move(placements);
    imagePlacementsGeneration_ = generation;
    imageStorageGeneration_ = storageGeneration;
}

const Frame& Terminal::frame() {
    if (!ready_) return frame_;
    const auto now = GetTickCount64();
    if (frameRetry_ > now) return frame_;
    frameRetry_ = 0;
    auto retry = [&](GhosttyResult result = GHOSTTY_INVALID_VALUE) -> const Frame& {
        diagnose(DiagnosticOperation::Snapshot, DiagnosticDomain::Ghostty, result, id_);
        frameRetry_ = now + 100;
        return frame_;
    };
    try {
        std::unique_lock capture(terminalMutex_);
        std::lock_guard snapshotLock(snapshotMutex_);
        const auto hold = holdDeadline_.load();
        if (hold && now >= hold) {
#ifdef STILL_SMOKE_TESTS
            if (std::exchange(failNextHoldRelease_, false)) return retry();
#endif
            GhosttyTerminalModeConfig mode{};
            mode.mode = GHOSTTY_MODE_SYNCHRONIZED_OUTPUT;
            if (ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_MODE, &mode) != GHOSTTY_SUCCESS)
                return retry();
            holdDeadline_ = 0;
            snapshotBlocked_ = false;
        }
        if (snapshotBlocked_) return frame_;
        const bool update = !holdDeadline_;
        GhosttyKittyGraphics graphics{};
        uint64_t storageGeneration = 0;
        if (update && images_ &&
            ghostty_terminal_get(terminal_, GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS, &graphics) == GHOSTTY_SUCCESS)
            ghostty_kitty_graphics_get(graphics, GHOSTTY_KITTY_GRAPHICS_DATA_GENERATION, &storageGeneration);
        const auto begin = update ? ghostty_render_state_begin_update(snapshot_, terminal_) : GHOSTTY_SUCCESS;
        // Pixel buffers belong to the terminal, so keep it locked until those pixels are copied.
        if (!storageGeneration) capture.unlock();
        const auto end = update ? ghostty_render_state_end_update(snapshot_) : GHOSTTY_SUCCESS;
        if (begin != GHOSTTY_SUCCESS || end != GHOSTTY_SUCCESS) return retry(begin != GHOSTTY_SUCCESS ? begin : end);
        if (update) captureImages(capture.owns_lock() ? graphics : nullptr, storageGeneration);
        if (capture.owns_lock()) capture.unlock();
        GhosttyRenderStateColors colors{};
        colors.size = sizeof(colors);
        GhosttyRenderStateCursor cursor{};
        cursor.size = sizeof(cursor);
        uint16_t lines = 0, columns = 0;
        if (ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_COLORS, &colors) != GHOSTTY_SUCCESS ||
            ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_CURSOR, &cursor) != GHOSTTY_SUCCESS ||
            ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_COLS, &columns) != GHOSTTY_SUCCESS ||
            ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_ROWS, &lines) != GHOSTTY_SUCCESS ||
            ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &rows_) != GHOSTTY_SUCCESS)
            return retry();
        struct RowUpdate {
            uint16_t index;
            bool blinking = false;
            std::vector<Cell> cells;
        };
        std::vector<RowUpdate> updates;
        uint16_t y = 0;
        while (ghostty_render_state_row_iterator_next_dirty(rows_, &y)) {
#ifdef STILL_SMOKE_TESTS
            if (std::exchange(failNextFrame_, false)) return retry();
#endif
            if (y >= lines) return retry();
            auto& change = updates.emplace_back(RowUpdate{y});
            auto& row = change.cells;
            row.reserve(columns);
            GhosttyRenderStateRowSelection selected{};
            selected.size = sizeof(selected);
            const auto selection = ghostty_render_state_row_get(rows_, GHOSTTY_RENDER_STATE_ROW_DATA_SELECTION, &selected);
            if (selection != GHOSTTY_SUCCESS && selection != GHOSTTY_NO_VALUE) return retry();
            if (ghostty_render_state_row_get(rows_, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, &cells_) != GHOSTTY_SUCCESS)
                return retry();
            while (ghostty_render_state_row_cells_next(cells_)) {
                auto& cell = row.emplace_back();
                cell.foreground = rgb(colors.foreground);
                cell.background = rgb(colors.background);
                GhosttyColorRgb color{};
                const auto foreground = ghostty_render_state_row_cells_get(
                    cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_FG_COLOR, &color);
                if (foreground == GHOSTTY_SUCCESS) cell.foreground = rgb(color);
                else if (foreground != GHOSTTY_NO_VALUE) return retry();
                const auto background = ghostty_render_state_row_cells_get(
                    cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_BG_COLOR, &color);
                if (background == GHOSTTY_SUCCESS) cell.background = rgb(color);
                else if (background != GHOSTTY_NO_VALUE) return retry();
                GhosttyStyle style{};
                if (ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE, &style)
                    != GHOSTTY_SUCCESS) return retry();
                cell.flags = style.flags;
                cell.underline = static_cast<GhosttySgrUnderline>(GHOSTTY_STYLE_UNDERLINE(style));
                if (cell.flags & GHOSTTY_STYLE_FLAG_INVERSE) std::swap(cell.foreground, cell.background);
                if (selection == GHOSTTY_SUCCESS && row.size() - 1 >= selected.start_x && row.size() - 1 <= selected.end_x) {
                    cell.foreground = 0xffffff;
                    cell.background = 0x405774;
                }
                cell.underlineColor = cell.foreground;
                if (style.underline_color.tag == GHOSTTY_STYLE_COLOR_RGB)
                    cell.underlineColor = rgb(style.underline_color.value.rgb);
                if (style.underline_color.tag == GHOSTTY_STYLE_COLOR_PALETTE)
                    cell.underlineColor = rgb(colors.palette[style.underline_color.value.palette]);
                GhosttyCell raw{};
                GhosttyCellWide wide = GHOSTTY_CELL_WIDE_NARROW;
                if (ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_RAW, &raw)
                        != GHOSTTY_SUCCESS ||
                    ghostty_cell_get(raw, GHOSTTY_CELL_DATA_WIDE, &wide) != GHOSTTY_SUCCESS) return retry();
                cell.width = wide == GHOSTTY_CELL_WIDE_NARROW ? 1 : wide == GHOSTTY_CELL_WIDE_WIDE ? 2 : 0;
                if (!cell.width || (cell.flags & GHOSTTY_STYLE_FLAG_INVISIBLE)) continue;
                std::array<uint8_t, 32> shortText{};
                GhosttyBuffer text{shortText.data(), shortText.size(), 0};
                auto result = ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_UTF8, &text);
                if (result == GHOSTTY_OUT_OF_SPACE) {
                    std::vector<uint8_t> longText(text.len);
                    text = {longText.data(), longText.size(), 0};
                    result = ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_UTF8, &text);
                    if (result == GHOSTTY_SUCCESS) cell.text = widen(view({text.ptr, text.len}));
                } else if (result == GHOSTTY_SUCCESS) {
                    cell.text = widen(view({text.ptr, text.len}));
                }
                if (result != GHOSTTY_SUCCESS) return retry();
                change.blinking |= (cell.flags & GHOSTTY_STYLE_FLAG_BLINK) &&
                            (!cell.text.empty() || cell.underline || (cell.flags & GHOSTTY_STYLE_FLAG_STRIKETHROUGH));
            }
        }
        frame_.rows.reserve(lines);
        frame_.rowStates.reserve(lines);
        frame_.images = snapshotImages_;
        frame_.rows.resize(lines);
        frame_.rowStates.resize(lines);
        if (!updates.empty()) ++rowRevision_;
        for (auto& change : updates) {
            // Ghostty can invalidate more rows than visually changed, for example after a grid resize.
            if (frame_.rows[change.index] == change.cells) continue;
            frame_.rows[change.index] = std::move(change.cells);
            frame_.rowStates[change.index] = {rowRevision_, change.blinking};
        }
        frame_.background = rgb(colors.background);
        frame_.foreground = rgb(colors.foreground);
        frame_.cursorColor = colors.cursor_has_value ? rgb(colors.cursor) : frame_.foreground;
        frame_.cursor = cursor;
        frame_.hasBlinkingText = std::any_of(frame_.rowStates.begin(), frame_.rowStates.end(),
                                             [](const Frame::RowState& row) { return row.blinking; });
        ghostty_render_state_clean(snapshot_);
        return frame_;
    } catch (...) {
        diagnoseException(DiagnosticOperation::Snapshot, id_);
        frameRetry_ = now + 100;
        return frame_;
    }
}

UINT Terminal::frameDelay() const {
    const auto now = GetTickCount64();
    UINT delay = 0;
    const auto warning = inputWarningUntil_.load();
    const auto retry = frameRetry_.load();
    auto hold = holdDeadline_.load();
    if (hold && hold <= now && retry > now) hold = retry;
    for (auto deadline : {hold, retry, warning > now ? warning : 0}) {
        if (!deadline) continue;
        const auto wait = static_cast<UINT>(deadline > now ? deadline - now : 1);
        delay = delay ? std::min(delay, wait) : wait;
    }
    return delay;
}

std::wstring Terminal::title() {
    std::lock_guard lock(terminalMutex_);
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
    std::lock_guard lock(terminalMutex_);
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

PasteResult Terminal::key(GhosttyKey key, GhosttyMods mods, GhosttyKeyAction action, std::string_view text,
                          uint32_t baseCodepoint) {
    if (!ready_ || done_) return PasteResult::Unavailable;
    std::lock_guard lock(terminalMutex_);
    const auto mode = profile_ ? profile_->keyboardMode.value_or(config_.keyboardMode) : config_.keyboardMode;
    const auto encoded = keyboard_.encode(terminal_, mode, profile_ && profile_->shiftEnterAsCtrlJ,
                                          key, mods, action, text, baseCodepoint);
    if (!encoded) return PasteResult::Unavailable;
    if (encoded->empty()) return PasteResult::Queued;
    const auto queued = send(*encoded);
    if (action != GHOSTTY_KEY_ACTION_RELEASE) followInput(queued);
    return queued;
}

PasteResult Terminal::commitText(std::string_view text) {
    if (!ready_ || done_ || text.empty()) return PasteResult::Unavailable;
    std::lock_guard lock(terminalMutex_);
    const auto result = send(text);
    followInput(result);
    return result;
}

void Terminal::followInput(PasteResult result) {
    if (config_.scrollOnInput && result == PasteResult::Queued) {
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
        send(view({output, written}), action == GHOSTTY_MOUSE_ACTION_MOTION);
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
    if (std::exchange(focused_, focused) != focused && focusReporting_)
        send(focused ? "\x1b[I" : "\x1b[O");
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

std::wstring Terminal::webLinkAt(int column, int row) {
    if (!ready_ || column < 0 || row < 0) return {};
    std::lock_guard lock(terminalMutex_);
    if (column >= appliedSize_.columns || row >= appliedSize_.rows) return {};
    GhosttyGridRef ref{};
    if (ghostty_terminal_grid_ref(terminal_, viewportPoint(column, row), &ref) != GHOSTTY_SUCCESS) return {};

    constexpr size_t maxUrlLength = 8192;
    size_t size = 0;
    const auto result = ghostty_grid_ref_hyperlink_uri(&ref, nullptr, 0, &size);
    if (result == GHOSTTY_OUT_OF_SPACE) {
        if (size > maxUrlLength) return {};
        std::string uri(size, '\0');
        if (ghostty_grid_ref_hyperlink_uri(&ref, reinterpret_cast<uint8_t*>(uri.data()), uri.size(), &size)
                != GHOSTTY_SUCCESS) return {};
        return webLink(widen(std::string_view(uri.data(), size)));
    }
    if (result != GHOSTTY_SUCCESS) return {};

    // Screen coordinates let a soft-wrapped URL extend past the viewport edge.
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
    return hit < token.size() ? webLink(token.substr(first)) : std::wstring{};
}

void Terminal::select(int column, int row, bool begin, bool word) {
    if (!ready_) return;
    std::lock_guard lock(terminalMutex_);
    auto point = viewportPoint(std::clamp(column, 0, appliedSize_.columns - 1),
                               std::clamp(row, 0, appliedSize_.rows - 1));
    if (begin) {
        if (anchor_) ghostty_tracked_grid_ref_free(std::exchange(anchor_, nullptr));
        ghostty_terminal_grid_ref_track(terminal_, point, &anchor_);
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SELECTION, nullptr);
        searchSelection_ = false;
        if (!word) return;
    }
    GhosttySelection selection{};
    if (!anchor_ || ghostty_tracked_grid_ref_snapshot(anchor_, &selection.start) != GHOSTTY_SUCCESS ||
        ghostty_terminal_grid_ref(terminal_, point, &selection.end) != GHOSTTY_SUCCESS) return;
    if (word) {
        GhosttyTerminalSelectWordOptions options{};
        options.size = sizeof(options);
        options.ref = selection.end;
        if (ghostty_terminal_select_word(terminal_, &options, &selection) != GHOSTTY_SUCCESS) return;
    }
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SELECTION, &selection);
    searchSelection_ = false;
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

std::wstring Terminal::copy(std::string* html) {
    if (html) html->clear();
    if (!ready_) return {};
    std::lock_guard lock(terminalMutex_);
    GhosttySelection selection{};
    if (ghostty_terminal_get(terminal_, GHOSTTY_TERMINAL_DATA_SELECTION, &selection) != GHOSTTY_SUCCESS) return {};
    GhosttyFormatter formatter{};
    if (ghostty_formatter_terminal_new(nullptr, &formatter, terminal_) != GHOSTTY_SUCCESS) return {};
    ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_SELECTION, &selection);
    bool unwrap = true;
    ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_UNWRAP, &unwrap);
    const auto freeFormatter = [](GhosttyFormatter value) { ghostty_formatter_free(value); };
    const std::unique_ptr<std::remove_pointer_t<GhosttyFormatter>, decltype(freeFormatter)>
        ownedFormatter(formatter, freeFormatter);
    const auto format = [&](GhosttyFormatterFormat emit) -> std::string {
        if (ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_EMIT, &emit) != GHOSTTY_SUCCESS) return {};
        uint8_t* output = nullptr;
        size_t size = 0;
        const auto result = ghostty_formatter_format_alloc(formatter, nullptr, &output, &size);
        const auto freeOutput = [size](uint8_t* bytes) { ghostty_free(nullptr, bytes, size); };
        const std::unique_ptr<uint8_t, decltype(freeOutput)> owned(output, freeOutput);
        return result == GHOSTTY_SUCCESS ? std::string(view({output, size})) : std::string{};
    };
    auto text = widen(format(GHOSTTY_FORMATTER_FORMAT_PLAIN));
    if (html && !text.empty()) {
        *html = format(GHOSTTY_FORMATTER_FORMAT_HTML);
        inlineHtmlPalette(terminal_, *html);
    }
    return text;
}

PasteResult Terminal::pasteFromClipboard(std::wstring& text, size_t limit) {
    switch (still::readClipboardText(window_, limit, text, true)) {
    case still::ClipboardRead::Success:
        return paste(text, false);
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
    paste.source = GHOSTTY_PASTE_SOURCE_CLIPBOARD;
    paste.location = GHOSTTY_CLIPBOARD_LOCATION_STANDARD;
    paste.mimes = &mime;
    paste.mimes_len = 1;
    paste.reader = {[](void* userdata, GhosttyString, GhosttyWriter writer) {
        auto& value = *static_cast<const std::string*>(userdata);
        return writer.write(writer.userdata, reinterpret_cast<const uint8_t*>(value.data()), value.size());
    }, &bytes};
    paste.allow_unsafe = allowUnsafe;
    std::string encoded;
    pasteOverflow_ = false;
    pasteBuffer_ = &encoded;
    const auto result = ghostty_terminal_paste(terminal_, &paste, nullptr);
    pasteBuffer_ = nullptr;
    if (result == GHOSTTY_REJECTED) return PasteResult::NeedsConfirmation;
    if (result != GHOSTTY_SUCCESS) return PasteResult::Unavailable;
    if (pasteOverflow_) return PasteResult::QueueFull;
    const auto queued = queueInput(std::move(encoded));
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
        // The tick only reads search-owned data and lets the ConPTY reader proceed.
        GhosttySearchStatus status{};
        if (ghostty_search_tick(search_, &status) != GHOSTTY_SUCCESS) return L"Search unavailable";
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
