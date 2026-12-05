#include "terminal.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <utility>

namespace {
constexpr size_t InputCapacity = 8 * 1024 * 1024;
class Handle {
public:
    HANDLE value = nullptr;
    ~Handle() { reset(); }
    void reset() {
        if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
        value = nullptr;
    }
};

struct Pseudoconsole {
    HPCON value = nullptr;
    ~Pseudoconsole() { close(); }
    void close() {
        if (value) ClosePseudoConsole(std::exchange(value, nullptr));
    }
};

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
    ConsoleHandles() {
        for (size_t index = 0; index < std::size(ids); ++index) {
            existing[index] = GetStdHandle(ids[index]);
            SetStdHandle(ids[index], nullptr);
        }
    }
    ~ConsoleHandles() {
        for (size_t index = 0; index < std::size(ids); ++index)
            SetStdHandle(ids[index], existing[index]);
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

GhosttyPoint viewportPoint(int x, int y) {
    GhosttyPoint point{};
    point.tag = GHOSTTY_POINT_TAG_VIEWPORT;
    point.value.coordinate = {static_cast<uint16_t>(x), static_cast<uint32_t>(y)};
    return point;
}

bool hasMode(GhosttyTerminal terminal, GhosttyMode mode) {
    GhosttyTerminalModeConfig config{};
    config.mode = mode;
    return ghostty_terminal_get(terminal, GHOSTTY_TERMINAL_DATA_MODE, &config) == GHOSTTY_SUCCESS &&
           config.value;
}
}

bool checkVt() {
    if (std::string_view(ghostty_version()) != "1.0.2") return false;
    for (auto feature : {GHOSTTY_BUILD_INFO_FEATURE_RENDER_STATE, GHOSTTY_BUILD_INFO_FEATURE_INPUT_ENCODE,
                         GHOSTTY_BUILD_INFO_FEATURE_SELECTION, GHOSTTY_BUILD_INFO_FEATURE_SEARCH,
                         GHOSTTY_BUILD_INFO_FEATURE_FORMATTER, GHOSTTY_BUILD_INFO_FEATURE_GRID_INTROSPECTION}) {
        bool enabled = false;
        if (ghostty_build_info(feature, &enabled) != GHOSTTY_SUCCESS || !enabled) return false;
    }
    return true;
}

void benchmarkEvent(const wchar_t* name) {
    static const std::wstring path = [] {
        DWORD size = GetEnvironmentVariableW(L"STILL_BENCH_LOG", nullptr, 0);
        if (!size) return std::wstring{};
        std::wstring value(size, L'\0');
        DWORD copied = GetEnvironmentVariableW(L"STILL_BENCH_LOG", value.data(), size);
        if (!copied || copied >= size) return std::wstring{};
        value.resize(copied);
        return value;
    }();
    if (path.empty()) return;
    LARGE_INTEGER timestamp{};
    QueryPerformanceCounter(&timestamp);
    Handle file;
    file.value = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                             OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file.value == INVALID_HANDLE_VALUE) return;
    auto line = narrow(name) + " " + std::to_string(timestamp.QuadPart) + "\n";
    DWORD written = 0;
    WriteFile(file.value, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
}

Terminal::Terminal(HWND window, UINT_PTR id, const Config& config, std::wstring directory)
    : window_(window), id_(id), config_(config), initialDirectory_(std::move(directory)) {
    benchmark_ = GetEnvironmentVariableW(L"STILL_BENCH_LOG", nullptr, 0) != 0;
    control_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ready_ = control_ &&
        ghostty_terminal_new(nullptr, &terminal_, columns_, lines_) == GHOSTTY_SUCCESS &&
        ghostty_render_state_new(nullptr, &snapshot_) == GHOSTTY_SUCCESS &&
        ghostty_render_state_row_iterator_new(nullptr, &rows_) == GHOSTTY_SUCCESS &&
        ghostty_render_state_row_cells_new(nullptr, &cells_) == GHOSTTY_SUCCESS &&
        ghostty_key_encoder_new(nullptr, &keyEncoder_) == GHOSTTY_SUCCESS &&
        ghostty_key_event_new(nullptr, &keyEvent_) == GHOSTTY_SUCCESS &&
        ghostty_mouse_encoder_new(nullptr, &mouseEncoder_) == GHOSTTY_SUCCESS &&
        ghostty_mouse_event_new(nullptr, &mouseEvent_) == GHOSTTY_SUCCESS;
    if (!ready_) {
        status_ = L"Could not initialize the terminal.";
        done_ = true;
        return;
    }
    auto foreground = rgb(config.foreground);
    auto background = rgb(config.background);
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_COLOR_FOREGROUND, &foreground);
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_COLOR_BACKGROUND, &background);
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_BYTES, &config_.scrollback);
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_USERDATA, this);
    GhosttyTerminalWritePtyFn write = [](GhosttyTerminal, void* data, const uint8_t* bytes, size_t size) {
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
            catch (...) { self.pasteOverflow_ = true; }
        }
    };
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_WRITE_PTY, reinterpret_cast<const void*>(write));
    GhosttyTerminalRenderHoldFn hold = [](GhosttyTerminal term, void* data, bool active) {
        auto& self = *static_cast<Terminal*>(data);
        if (active && !self.renderHold_) {
            std::lock_guard lock(self.snapshotMutex_);
            ghostty_render_state_update(self.snapshot_, term);
        }
        self.renderHold_ = active ? GetTickCount64() : 0;
    };
    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_RENDER_HOLD, reinterpret_cast<const void*>(hold));
}

Terminal::~Terminal() {
    stop();
    if (worker_.joinable()) worker_.join();
    if (control_) CloseHandle(control_);
    if (anchor_) ghostty_tracked_grid_ref_free(anchor_);
    if (search_) ghostty_search_free(search_);
    if (mouseEvent_) ghostty_mouse_event_free(mouseEvent_);
    if (mouseEncoder_) ghostty_mouse_encoder_free(mouseEncoder_);
    if (keyEvent_) ghostty_key_event_free(keyEvent_);
    if (keyEncoder_) ghostty_key_encoder_free(keyEncoder_);
    if (cells_) ghostty_render_state_row_cells_free(cells_);
    if (rows_) ghostty_render_state_row_iterator_free(rows_);
    if (snapshot_) ghostty_render_state_free(snapshot_);
    if (terminal_) ghostty_terminal_free(terminal_);
}

void Terminal::start() {
    if (!ready_ || worker_.joinable()) return;
    try { worker_ = std::thread(&Terminal::run, this); }
    catch (...) { finish(L"Could not start the Git Bash worker."); }
}

void Terminal::stop() {
    stopping_ = true;
    if (control_) SetEvent(control_);
}

void Terminal::notify() {
    if (!notified_.exchange(true) && !PostMessageW(window_, SessionUpdate, id_, 0)) notified_ = false;
}

void Terminal::finish(std::wstring status, RecoveryAction recovery) {
    {
        std::lock_guard lock(terminalMutex_);
        status_ = std::move(status);
        recovery_ = recovery;
    }
    stopWriter();
    done_ = true;
    notify();
}

void Terminal::send(std::string_view bytes) {
    if (!bytes.empty() && bytes.size() <= InputCapacity) queueInput(std::string(bytes));
}

PasteResult Terminal::queueInput(std::string bytes) {
    if (bytes.empty()) return PasteResult::Queued;
    {
        std::lock_guard lock(queueMutex_);
        if (writerStopped_ || stopping_) return PasteResult::Unavailable;
        if (bytes.size() > InputCapacity - inputBytes_) return PasteResult::QueueFull;
        const auto size = bytes.size();
        input_.emplace_back(std::move(bytes));
        inputBytes_ += size;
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
    if (!benchmark_ || stressFinished_) return;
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
        benchmarkEvent(L"stress-begin");
    }
    if (stressStarted_ && benchmarkTail_.find(end) != std::string::npos) {
        stressFinished_ = true;
        benchmarkEvent(L"stress-end");
    }
    if (benchmarkTail_.size() > start.size())
        benchmarkTail_.erase(0, benchmarkTail_.size() - start.size());
}

void Terminal::run() {
    const auto comparisonFile = environment(L"STILL_BENCH_COMPARE_FILE");
    const bool comparison = !comparisonFile.empty();
    const auto script = comparison ? environment(L"STILL_BENCH_COMPARE_SCRIPT") : std::wstring{};
    auto bash = comparison ? environment(L"STILL_BENCH_COMPARE_BASH") : findBash(config_);
    if (comparison && (bash.empty() || script.empty())) {
        finish(L"The comparison requires an explicit Git Bash executable and probe script.");
        return;
    }
    if (bash.empty()) {
        finish(L"Git Bash was not found.", RecoveryAction::LocateBash);
        return;
    }
    if (!directoryExists(initialDirectory_)) {
        finish(L"The starting folder is unavailable.", RecoveryAction::ChooseFolder);
        return;
    }
    Handle inputRead, inputWrite, outputRead, outputWrite, job, process, mainThread;
    Pseudoconsole console;
    COORD size{};
    {
        std::lock_guard lock(terminalMutex_);
        size = {static_cast<SHORT>(columns_), static_cast<SHORT>(lines_)};
    }
    if (!CreatePipe(&inputRead.value, &inputWrite.value, nullptr, 0) ||
        !CreatePipe(&outputRead.value, &outputWrite.value, nullptr, 0) ||
        FAILED(CreatePseudoConsole(size, inputRead.value, outputWrite.value, 0, &console.value))) {
        finish(L"Could not create a Windows pseudoconsole.");
        return;
    }
    inputRead.reset();
    outputWrite.reset();
    Attributes attributes;
    if (!attributes.init(console.value)) {
        finish(L"Could not prepare the Git Bash process.");
        return;
    }
    job.value = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job.value || !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation,
                                               &limits, sizeof(limits))) {
        finish(L"Could not create the Git Bash session job.");
        return;
    }

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = attributes.list;
    PROCESS_INFORMATION child{};
    auto command = L"\"" + bash + L"\" --login -i";
    wchar_t controlled[2]{};
    if (benchmark_ && GetEnvironmentVariableW(L"STILL_BENCH_CLEAN", controlled, 2))
        command = L"\"" + bash + L"\" --noprofile --norc -i";
    if (comparison) command += L" \"" + script + L"\"";
    auto environment = bashEnvironment();
    BOOL created = FALSE;
    DWORD error = 0;
    {
        ConsoleHandles handles;
        created = CreateProcessW(bash.c_str(), command.data(), nullptr, nullptr, FALSE,
                                EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
                                environment.data(), initialDirectory_.c_str(), &startup.StartupInfo, &child);
        if (!created) error = GetLastError();
    }
    if (!created) {
        const auto detail = L" (Windows error " + std::to_wstring(error) + L").";
        if (error == ERROR_DIRECTORY || !directoryExists(initialDirectory_)) {
            finish(L"The starting folder is unavailable" + detail, RecoveryAction::ChooseFolder);
        } else if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            finish(L"The Git Bash executable was not found" + detail, RecoveryAction::LocateBash);
        } else if (error == ERROR_BAD_EXE_FORMAT || error == ERROR_EXE_MACHINE_TYPE_MISMATCH) {
            finish(L"The Git Bash executable is incompatible" + detail, RecoveryAction::LocateBash);
        } else {
            finish(L"Could not start Git Bash" + detail);
        }
        return;
    }
    process.value = child.hProcess;
    mainThread.value = child.hThread;
    if (!AssignProcessToJobObject(job.value, process.value)) {
        TerminateProcess(process.value, 1);
        finish(L"Could not contain the Git Bash process tree.");
        return;
    }

    std::thread reader;
    std::thread writer;
    bool started = false;
    try {
        reader = std::thread([&] {
            std::array<uint8_t, 32768> buffer{};
            DWORD count = 0;
            while (ReadFile(outputRead.value, buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr) && count) {
                reportReady({reinterpret_cast<const char*>(buffer.data()), count});
                {
                    std::lock_guard lock(terminalMutex_);
                    ghostty_terminal_vt_write(terminal_, buffer.data(), count);
                }
                notify();
            }
        });
        writer = std::thread([&] {
            for (;;) {
                std::string bytes;
                {
                    std::unique_lock lock(queueMutex_);
                    queued_.wait(lock, [&] { return writerStopped_ || !input_.empty(); });
                    if (writerStopped_) return;
                    bytes = std::move(input_.front());
                    input_.pop_front();
                }
                for (size_t sent = 0; sent < bytes.size();) {
                    DWORD count = 0;
                    if (!WriteFile(inputWrite.value, bytes.data() + sent,
                                   static_cast<DWORD>(bytes.size() - sent), &count, nullptr) || !count) {
                        stopWriter();
                        return;
                    }
                    sent += count;
                }
                std::lock_guard lock(queueMutex_);
                inputBytes_ -= bytes.size();
            }
        });
        started = !stopping_ && ResumeThread(mainThread.value) != DWORD(-1);
    } catch (...) {
        started = false;
    }
    if (started) {
        {
            std::lock_guard lock(terminalMutex_);
            status_.clear();
        }
        notify();
        if (benchmark_ && !comparison) {
            send("printf 'STILL:%s\\n' '[READY]'\r");
            if (GetEnvironmentVariableW(L"STILL_BENCH_STRESS", nullptr, 0)) {
                send("printf 'STILL:%s\\n' '[STRESS-BEGIN]'; "
                     "for ((b=0;b<30;b++)); do for ((i=0;i<160;i++)); do "
                     "printf '\\033[36m%04d\\033[0m Still Terminal render workload — 运行中\\n' \"$((b*160+i))\"; "
                     "done; sleep .02; done; printf 'STILL:%s\\n' '[STRESS-END]'\r");
            }
        }
        HANDLE events[]{process.value, control_};
        while (!stopping_ && WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
            COORD next{};
            {
                std::lock_guard lock(terminalMutex_);
                next = {static_cast<SHORT>(columns_), static_cast<SHORT>(lines_)};
            }
            if (size.X != next.X || size.Y != next.Y) {
                if (SUCCEEDED(ResizePseudoConsole(console.value, next))) size = next;
            }
        }
    }
    DWORD exitCode = 0;
    GetExitCodeProcess(process.value, &exitCode);
    job.reset();
    stopWriter();
    // Windows 10 can block here until the output pipe is drained by the reader.
    if (!reader.joinable()) outputRead.reset();
    console.close();
    if (writer.joinable()) writer.join();
    if (reader.joinable()) reader.join();
    finish(started ? L"Git Bash exited (" + std::to_wstring(exitCode) + L")."
                   : L"Could not start the Git Bash session.");
}

void Terminal::resize(uint16_t columns, uint16_t rows, uint32_t width, uint32_t height) {
    if (!ready_) return;
    std::lock_guard lock(terminalMutex_);
    if (columns == columns_ && rows == lines_ && width == cellWidth_ && height == cellHeight_) return;
    if (ghostty_terminal_resize(terminal_, columns, rows, width, height) != GHOSTTY_SUCCESS) return;
    columns_ = columns;
    lines_ = rows;
    cellWidth_ = width;
    cellHeight_ = height;
    SetEvent(control_);
}

const Frame& Terminal::frame() {
    if (!ready_) return frame_;
    std::unique_lock capture(terminalMutex_);
    std::lock_guard snapshotLock(snapshotMutex_);
    {
        if (renderHold_ && GetTickCount64() - renderHold_ >= 1000) {
            GhosttyTerminalModeConfig mode{};
            mode.mode = GHOSTTY_MODE_SYNCHRONIZED_OUTPUT;
            ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_MODE, &mode);
            renderHold_ = 0;
        }
        if (!renderHold_) ghostty_render_state_begin_update(snapshot_, terminal_);
        const auto columns = columns_;
        capture.unlock();
        ghostty_render_state_end_update(snapshot_);
        GhosttyRenderStateColors colors{};
        colors.size = sizeof(colors);
        ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_COLORS, &colors);
        frame_.background = rgb(colors.background);
        frame_.foreground = rgb(colors.foreground);
        frame_.cursorColor = colors.cursor_has_value ? rgb(colors.cursor) : frame_.foreground;
        frame_.cursor.size = sizeof(frame_.cursor);
        ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_CURSOR, &frame_.cursor);
        uint16_t lines = 0;
        ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_ROWS, &lines);
        frame_.rows.resize(lines);
        blinkingRows_.resize(lines);
        ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &rows_);
        uint16_t y = 0;
        while (ghostty_render_state_row_iterator_next_dirty(rows_, &y) && y < lines) {
            auto& row = frame_.rows[y];
            bool blinking = false;
            blinkingRows_[y] = false;
            row.clear();
            row.reserve(columns);
            GhosttyRenderStateRowSelection selected{};
            selected.size = sizeof(selected);
            bool hasSelection = ghostty_render_state_row_get(rows_, GHOSTTY_RENDER_STATE_ROW_DATA_SELECTION,
                                                              &selected) == GHOSTTY_SUCCESS;
            if (ghostty_render_state_row_get(rows_, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, &cells_) != GHOSTTY_SUCCESS) continue;
            while (ghostty_render_state_row_cells_next(cells_)) {
                auto& cell = row.emplace_back();
                cell.foreground = frame_.foreground;
                cell.background = frame_.background;
                GhosttyColorRgb color{};
                if (ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_FG_COLOR,
                                                       &color) == GHOSTTY_SUCCESS) cell.foreground = rgb(color);
                if (ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_BG_COLOR,
                                                       &color) == GHOSTTY_SUCCESS) cell.background = rgb(color);
                GhosttyStyle style{};
                ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE, &style);
                cell.flags = style.flags;
                cell.underline = GHOSTTY_STYLE_UNDERLINE(style) != 0;
                if (cell.flags & GHOSTTY_STYLE_FLAG_INVERSE) std::swap(cell.foreground, cell.background);
                if (hasSelection && row.size() - 1 >= selected.start_x && row.size() - 1 <= selected.end_x) {
                    cell.foreground = 0xffffff;
                    cell.background = 0x405774;
                }
                GhosttyCell raw{};
                GhosttyCellWide wide = GHOSTTY_CELL_WIDE_NARROW;
                ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_RAW, &raw);
                ghostty_cell_get(raw, GHOSTTY_CELL_DATA_WIDE, &wide);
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
                blinking |= (cell.flags & GHOSTTY_STYLE_FLAG_BLINK) &&
                            (!cell.text.empty() || cell.underline || (cell.flags & GHOSTTY_STYLE_FLAG_STRIKETHROUGH));
            }
            blinkingRows_[y] = blinking;
        }
        frame_.hasBlinkingText = std::any_of(blinkingRows_.begin(), blinkingRows_.end(), [](bool value) { return value; });
        ghostty_render_state_clean(snapshot_);
    }
    return frame_;
}

std::wstring Terminal::title() {
    std::lock_guard lock(terminalMutex_);
    GhosttyString title{};
    if (terminal_) ghostty_terminal_get(terminal_, GHOSTTY_TERMINAL_DATA_TITLE, &title);
    auto result = widen(view(title).substr(0, 256));
    for (auto& character : result) if (character < L' ') character = L' ';
    const auto slash = result.find_last_of(L"/\\");
    if (result.empty() || (slash != result.npos &&
        _wcsicmp(result.c_str() + slash + 1, L"bash.exe") == 0)) return L"Git Bash";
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
    return status_;
}

void Terminal::key(GhosttyKey key, GhosttyMods mods, GhosttyKeyAction action, std::string_view text) {
    if (!ready_ || done_) return;
    std::lock_guard lock(terminalMutex_);
    ghostty_key_encoder_set_from_terminal(keyEncoder_, terminal_);
    ghostty_key_event_set_key(keyEvent_, key);
    ghostty_key_event_set_mods(keyEvent_, mods);
    ghostty_key_event_set_action(keyEvent_, action);
    ghostty_key_event_set_utf8(keyEvent_, vtString(text));
    const auto codepoint = key >= GHOSTTY_KEY_A && key <= GHOSTTY_KEY_Z
        ? static_cast<uint32_t>('a' + key - GHOSTTY_KEY_A) : 0u;
    ghostty_key_event_set_unshifted_codepoint(keyEvent_, codepoint);
    uint8_t buffer[128];
    size_t written = 0;
    auto result = ghostty_key_encoder_encode(keyEncoder_, keyEvent_, buffer, sizeof(buffer), &written);
    std::vector<uint8_t> extra;
    const uint8_t* bytes = buffer;
    if (result == GHOSTTY_OUT_OF_SPACE) {
        extra.resize(written);
        result = ghostty_key_encoder_encode(keyEncoder_, keyEvent_, extra.data(), extra.size(), &written);
        bytes = extra.data();
    }
    if (result != GHOSTTY_SUCCESS || !written) return;
    if (action != GHOSTTY_KEY_ACTION_RELEASE) {
        GhosttyTerminalScrollViewport bottom{};
        bottom.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM;
        ghostty_terminal_scroll_viewport(terminal_, bottom);
    }
    send(view({bytes, written}));
}

bool Terminal::mouse(GhosttyMouseAction action, GhosttyMouseButton button, GhosttyMods mods,
                     float x, float y, bool held) {
    if (!ready_ || done_ || (mods & GHOSTTY_MODS_SHIFT)) return false;
    std::lock_guard lock(terminalMutex_);
    if (!hasMode(terminal_, GHOSTTY_MODE_MOUSE_EVENT_X10) &&
        !hasMode(terminal_, GHOSTTY_MODE_MOUSE_EVENT_NORMAL) &&
        !hasMode(terminal_, GHOSTTY_MODE_MOUSE_EVENT_BUTTON) &&
        !hasMode(terminal_, GHOSTTY_MODE_MOUSE_EVENT_ANY)) return false;
    ghostty_mouse_encoder_set_from_terminal(mouseEncoder_, terminal_);
    GhosttyMouseEncoderSize size{};
    size.size = sizeof(size);
    size.screen_width = columns_ * cellWidth_;
    size.screen_height = lines_ * cellHeight_;
    size.cell_width = cellWidth_;
    size.cell_height = cellHeight_;
    ghostty_mouse_encoder_set(mouseEncoder_, GHOSTTY_MOUSE_ENCODER_OPT_SIZE, &size);
    ghostty_mouse_encoder_set(mouseEncoder_, GHOSTTY_MOUSE_ENCODER_OPT_ANY_BUTTON_PRESSED, &held);
    ghostty_mouse_event_set_action(mouseEvent_, action);
    if (button == GHOSTTY_MOUSE_BUTTON_UNKNOWN) ghostty_mouse_event_clear_button(mouseEvent_);
    else ghostty_mouse_event_set_button(mouseEvent_, button);
    ghostty_mouse_event_set_mods(mouseEvent_, mods);
    ghostty_mouse_event_set_position(mouseEvent_, {x, y});
    uint8_t output[128];
    size_t written = 0;
    if (ghostty_mouse_encoder_encode(mouseEncoder_, mouseEvent_, output, sizeof(output), &written) == GHOSTTY_SUCCESS)
        send(view({output, written}));
    return true;
}

void Terminal::focus(bool focused) {
    if (!ready_) return;
    std::lock_guard lock(terminalMutex_);
    if (hasMode(terminal_, GHOSTTY_MODE_FOCUS_EVENT)) send(focused ? "\x1b[I" : "\x1b[O");
}

void Terminal::scroll(int lines) {
    if (!ready_) return;
    std::lock_guard lock(terminalMutex_);
    GhosttyTerminalScrollViewport scroll{};
    scroll.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA;
    scroll.value.delta = lines;
    ghostty_terminal_scroll_viewport(terminal_, scroll);
}

void Terminal::select(int column, int row, bool begin, bool word) {
    if (!ready_) return;
    std::lock_guard lock(terminalMutex_);
    auto point = viewportPoint(std::clamp(column, 0, columns_ - 1), std::clamp(row, 0, lines_ - 1));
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
    if (std::exchange(searchSelection_, false))
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SELECTION, nullptr);
    if (search_) ghostty_search_free(std::exchange(search_, nullptr));
    needle_.clear();
    searchNeedsFeed_ = false;
}

std::wstring Terminal::copy() {
    if (!ready_) return {};
    std::lock_guard lock(terminalMutex_);
    GhosttySelection selection{};
    if (ghostty_terminal_get(terminal_, GHOSTTY_TERMINAL_DATA_SELECTION, &selection) != GHOSTTY_SUCCESS) return {};
    GhosttyFormatter formatter{};
    if (ghostty_formatter_terminal_new(nullptr, &formatter, terminal_) != GHOSTTY_SUCCESS) return {};
    ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_SELECTION, &selection);
    bool unwrap = true;
    ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_UNWRAP, &unwrap);
    uint8_t* output = nullptr;
    size_t size = 0;
    std::wstring result;
    if (ghostty_formatter_format_alloc(formatter, nullptr, &output, &size) == GHOSTTY_SUCCESS)
        result = widen(view({output, size}));
    ghostty_free(nullptr, output, size);
    ghostty_formatter_free(formatter);
    return result;
}

PasteResult Terminal::paste(std::wstring_view text, bool allowUnsafe) {
    if (!ready_ || done_) return PasteResult::Unavailable;
    if (text.size() > InputCapacity) return PasteResult::QueueFull;
    auto bytes = narrow(text);
    if (bytes.size() > InputCapacity) return PasteResult::QueueFull;
    auto lineBreak = bytes.find_first_of("\r\n");
    if (lineBreak != std::string::npos) {
        // ConPTY can drop the paste markers even when the terminal reports bracketed paste mode.
        if (!allowUnsafe) return PasteResult::NeedsConfirmation;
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
    return queueInput(std::move(encoded));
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
            if (std::exchange(searchSelection_, false))
                ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SELECTION, nullptr);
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
                if (std::exchange(searchSelection_, false))
                    ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SELECTION, nullptr);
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
