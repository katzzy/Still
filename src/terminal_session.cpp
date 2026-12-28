#include "terminal.h"
#include "terminal_graphics.h"
#include "terminal_runtime.h"
#include "win32_resource.h"
#include "diagnostics.h"
#include "shell_integration.h"

#include <wincrypt.h>
#include <algorithm>
#include <chrono>
#include <iterator>
#include <utility>

namespace {
using still::Win32Handle;
using still::conptyApi;

// PSEUDOCONSOLE_GLYPH_WIDTH_GRAPHEMES from the pinned Microsoft ConPTY header.
constexpr DWORD ConptyGraphemeWidth = 0x08;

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
}

void Terminal::start() {
    if (!ready_ || readOnly() || worker_.joinable()) return;
    try {
        worker_ = std::thread([this] {
            try { run(); }
            catch (...) { diagnoseException(DiagnosticOperation::SessionWorker, id_); ioFailed_ = true; }
            stopWriter();
            // Run's local process, console and pipe owners are gone before the GUI may join.
            {
                std::lock_guard lock(terminalMutex_);
                terminalGraphics_->endOutput(*this);
                done_ = true;
            }
            notify();
        });
    }
    catch (...) {
        diagnoseException(DiagnosticOperation::SessionWorker, id_);
        stopWriter();
        ioFailed_ = true;
        done_ = true;
        notify();
    }
}

void Terminal::stop() {
    if (!stopping_.exchange(true)) {
        stopTime_ = GetTickCount64();
        stopWriter();
    }
    if (control_) SetEvent(control_);
}

bool Terminal::shutdownOverdue() const {
    const auto since = stopTime_.load();
    return since && !done_ && GetTickCount64() - since >= SessionShutdownGraceMs;
}

bool Terminal::reportOverdueShutdown() {
    if (!shutdownOverdue()) return false;
    if (!std::exchange(shutdownTimeoutReported_, true)) {
        const wchar_t* detail = L"Waiting for session worker";
        switch (shutdownStage_.load()) {
        case ShutdownStage::SessionWorker: break;
        case ShutdownStage::CloseJob: detail = L"Closing shell job"; break;
        case ShutdownStage::CloseConsole: detail = L"Closing ConPTY"; break;
        case ShutdownStage::JoinReader: detail = L"Waiting for output reader"; break;
        case ShutdownStage::JoinWriter: detail = L"Waiting for input writer"; break;
        }
        diagnose(DiagnosticOperation::SessionShutdown, DiagnosticDomain::Win32, ERROR_TIMEOUT, id_, detail);
    }
    return true;
}

HANDLE Terminal::updateFallbackEvent() noexcept {
    static const Win32Handle event(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    return event.get();
}

void Terminal::notify() noexcept {
    auto idle = Notification::Idle;
    if (!notification_.compare_exchange_strong(idle, Notification::Posted)) return;
#ifdef STILL_WINDOW_TESTS
    if (done_ && failFinalNotification_) {
        SetLastError(ERROR_NOT_ENOUGH_QUOTA);
    } else
#endif
    if (PostMessageW(window_, SessionUpdate, id_, 0)) return;
    const auto error = GetLastError();
    if (!IsWindow(window_)) {
        notification_ = Notification::Idle;
        return;
    }
    notification_ = Notification::Fallback;
    if (const auto event = updateFallbackEvent()) SetEvent(event);
    diagnose(DiagnosticOperation::WindowMessage, DiagnosticDomain::Win32, error, id_,
             L"Could not post a session update. Queued for fallback dispatch.");
}

void Terminal::run() {
    if (stopping_) {
        finish(L"Session stopped before launch.");
        return;
    }
    // Startup errors belong in the session status, including on unattended desktops.
    SetThreadErrorMode(GetThreadErrorMode() | SEM_FAILCRITICALERRORS, nullptr);
    const bool bash = !profile_ && shell_ == Shell::Bash;
    const auto executable = executable_ ? *executable_ : profile_ ? profileExecutable(*profile_) : shellPath(shell_, config_);
    const std::wstring name = profile_ ? profile_->name : shellName(shell_);
    const auto executableRecovery = bash ? RecoveryAction::LocateBash : RecoveryAction::Restart;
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

    const bool alias = (profile_ || shell_ == Shell::PowerShell7) && isAppExecutionAlias(executable);
    auto reportLaunchError = [&](DWORD error) {
        diagnose(DiagnosticOperation::StartProcess, DiagnosticDomain::Win32, error, id_);
        const auto detail = L" (Windows error " + std::to_wstring(error) + L").";
        if (error == ERROR_DIRECTORY || !directoryExists(initialDirectory_)) {
            finish(L"The starting folder is unavailable" + detail, RecoveryAction::ChooseFolder);
        } else if (alias && !profile_ && shell_ == Shell::PowerShell7) {
            finish(L"Could not start the PowerShell 7 app execution alias" + detail +
                   L" Enable the PowerShell alias in Windows Settings or install PowerShell 7.");
        } else if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            finish(L"The " + name + L" executable was not found" + detail, executableRecovery);
        } else if (error == ERROR_BAD_EXE_FORMAT || error == ERROR_EXE_MACHINE_TYPE_MISMATCH) {
            finish(L"The " + name + L" executable is incompatible" + detail, executableRecovery);
        } else {
            finish(L"Could not start " + name + detail);
        }
    };
    const bool batch = profile_ && isBatchScript(executable);
    auto application = executable;
    if (batch) {
        if (const auto attrs = GetFileAttributesW(executable.c_str());
            attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
            reportLaunchError(ERROR_FILE_NOT_FOUND);
            return;
        }
        application = shellPath(Shell::Cmd, config_);
        if (application.empty()) {
            reportLaunchError(ERROR_FILE_NOT_FOUND);
            return;
        }
    }
    // App execution aliases have a reparse tag instead of an executable image.
    DWORD binaryType = 0;
    if (!alias && !GetBinaryTypeW(application.c_str(), &binaryType)) {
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
    Win32Handle inputRead, inputWrite, outputRead, outputWrite, job, process, mainThread;
    Size initialSize;
    {
        std::lock_guard lock(terminalMutex_);
        initialSize = desiredSize_;
    }
    COORD size{static_cast<SHORT>(initialSize.columns), static_cast<SHORT>(initialSize.rows)};
    if (!CreatePipe(inputRead.put(), inputWrite.put(), nullptr, 0) ||
        !CreatePipe(outputRead.put(), outputWrite.put(), nullptr, 0)) {
        const auto error = GetLastError();
        diagnose(DiagnosticOperation::CreatePipes, DiagnosticDomain::Win32, error, id_);
        finish(L"Could not create console pipes (Windows error " + std::to_wstring(error) + L").");
        return;
    }
    const auto createdConsole = still::checkConpty() ? conptyApi().create(size, inputRead.get(), outputWrite.get(),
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
    job.reset(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation,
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
    auto command = L"\"" + application + L"\"";
    // Expand the quoted script path once so percent signs in its filename stay literal.
    if (batch) command += L" /d /v:off /s /c \"\"%STILL_LAUNCH_SCRIPT%\"";
    if (profile_ && !profile_->arguments.empty()) command += L" " + profile_->arguments;
    if (batch) command += L"\"";
    std::wstring integrationScript;
    const bool integrate = config_.shellIntegration && !profile_ && !benchmarkEnabled();
    if (integrate && bash) {
        integrationScript = still::applicationFilePath(L"still-integration.bash");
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
        command += arguments;
    } else if (integrate && shell_ != Shell::Cmd) {
        command += powerShellIntegrationArguments();
    }
    auto environment = shellEnvironment(shell_, config_, profile(), integrationScript, batch ? executable : L"");
    if (stopping_) return;
    BOOL created = FALSE;
    DWORD error = 0;
    {
        ConsoleHandles handles;
        // Windows resolves an app execution alias from the quoted command line.
        if (handles.ready) created = CreateProcessW(alias ? nullptr : application.c_str(), command.data(), nullptr, nullptr, FALSE,
                                EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
                                environment.data(), initialDirectory_.c_str(), &startup.StartupInfo, &child);
        if (!created) error = handles.ready ? GetLastError() : ERROR_INVALID_HANDLE;
    }
    if (!created) {
        reportLaunchError(error);
        return;
    }
    process.reset(child.hProcess);
    mainThread.reset(child.hThread);
    if (!AssignProcessToJobObject(job.get(), process.get())) {
        TerminateProcess(process.get(), 1);
        finish(L"Could not contain the " + name + L" process tree.");
        return;
    }

    std::thread reader;
    std::thread writer;
    bool started = false;
    const auto signalIoFailure = [&] {
        ioFailed_ = true;
        SetEvent(control_);
    };
    const auto reportPipeFailureIfRunning = [&](DiagnosticOperation operation, std::atomic<DWORD>& error, DWORD code) {
        // Pipe closure can precede the child process handle becoming signaled.
        const DWORD exitGrace = code == ERROR_BROKEN_PIPE || code == ERROR_NO_DATA ? 150 : 0;
        if (!stopping_ && WaitForSingleObject(process.get(), exitGrace) == WAIT_TIMEOUT && !stopping_) {
            error = code;
            diagnose(operation, DiagnosticDomain::Win32, code, id_);
            signalIoFailure();
        }
    };
    try {
        reader = std::thread([&] { try {
            std::vector<uint8_t> buffer(32768);
            const bool trace = benchmarkStagesEnabled();
            DWORD count = 0;
            ULONGLONG nextBackgroundUpdate = 0;
            while (!abortOutput_) {
                const bool read = ReadFile(outputRead.get(), buffer.data(),
                                           static_cast<DWORD>(buffer.size()), &count, nullptr);
                if (!read || !count) {
                    const auto code = read ? ERROR_BROKEN_PIPE : GetLastError();
                    if (!abortOutput_) reportPipeFailureIfRunning(DiagnosticOperation::ReadOutput, readError_, code);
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
                const auto received = trace ? benchmarkTick() : 0;
                const auto update = reportReady({reinterpret_cast<const char*>(buffer.data()), count}, trace);
                for (DWORD offset = 0; offset < count; offset += 4096)
                    consumeOutput(buffer.data() + offset, std::min<DWORD>(4096, count - offset));
                if (update) {
                    const auto parsed = benchmarkTick();
                    wchar_t event[128];
                    swprintf_s(event, L"workload-output-%u-%lld-%lld", *update, received, parsed);
                    benchmarkEvent(event);
                }
                // Scheduling hint only. The terminal mutex still protects the snapshot.
                lastOutputTime_.store(std::chrono::steady_clock::now(), std::memory_order_relaxed);
                const auto now = GetTickCount64();
                // Give only the first output batch after recent keyboard input priority.
                auto interactiveUntil = interactiveOutputUntil_.load(std::memory_order_relaxed);
                const bool interactive = interactiveUntil &&
                    interactiveOutputUntil_.compare_exchange_strong(interactiveUntil, 0) && now < interactiveUntil;
                if (interactive) interactiveOutputReady_ = true;
                if (interactive || (!outputNotificationDeferred_ && (visible_ || now >= nextBackgroundUpdate))) {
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
            const auto write = [&](std::string_view data) {
                while (!data.empty() && !writerStopped_) {
                    DWORD count = 0;
                    const bool written = WriteFile(inputWrite.get(), data.data(), static_cast<DWORD>(data.size()),
                                                   &count, nullptr);
                    if (!written || !count) {
                        reportPipeFailureIfRunning(DiagnosticOperation::WriteInput, writeError_,
                                                   written ? ERROR_BROKEN_PIPE : GetLastError());
                        return false;
                    }
                    data.remove_prefix(count);
                }
                return data.empty();
            };
            for (;;) {
                Input input{};
                uint64_t interrupt = 0;
                {
                    std::unique_lock lock(queueMutex_);
                    queued_.wait(lock, [&] { return writerStopped_ || !input_.empty(); });
                    if (writerStopped_) return;
                    input = std::move(input_.front());
                    input_.pop_front();
                    writingBytes_ = input.bytes.size();
                    inputBytes_ -= writingBytes_;
                    interrupt = pasteInterrupt_;
                }
                struct AccountWrite {
                    Terminal& session;
                    ~AccountWrite() {
                        std::lock_guard lock(session.queueMutex_);
                        session.writingBytes_ = 0;
                    }
                } account{*this};
                std::string_view bytes = input.bytes;
                constexpr std::string_view begin = "\x1b[200~", end = "\x1b[201~";
                const bool paste = input.priority == InputPriority::Bulk;
                const bool bracketed = paste && bytes.starts_with(begin) && bytes.ends_with(end);
                if (paste && pasteInterrupt_ != interrupt) continue;
                if (bracketed) {
                    if (!write(begin)) return;
                    bytes.remove_prefix(begin.size());
                    bytes.remove_suffix(end.size());
                }
                while (!bytes.empty() && (!paste || pasteInterrupt_ == interrupt)) {
                    auto length = std::min<size_t>(4096, bytes.size());
                    // Cancellation can occur between chunks, so keep each UTF-8 scalar whole.
                    if (paste) while (length < bytes.size() && (static_cast<uint8_t>(bytes[length]) & 0xc0) == 0x80) --length;
                    if (!length) length = std::min<size_t>(4096, bytes.size());
                    if (!write(bytes.substr(0, length))) return;
                    bytes.remove_prefix(length);
                }
                if (bracketed && !write(end)) return;
            }
        } catch (...) {
            diagnoseException(DiagnosticOperation::WriteInput, id_);
            signalIoFailure();
        } });
        started = !stopping_ && ResumeThread(mainThread.get()) != DWORD(-1);
    } catch (...) {
        diagnoseException(DiagnosticOperation::SessionWorker, id_);
        started = false;
    }
    if (started) try {
        {
            std::lock_guard lock(terminalMutex_);
            std::lock_guard statusLock(statusMutex_);
            status_.clear();
        }
        notify();
        HANDLE events[]{process.get(), control_};
        constexpr DWORD compressionStepInterval = 250;
        constexpr DWORD compressionIdleInterval = 1500;
        compressionScheduled_ = config_.scrollbackCompression;
        ULONGLONG compressionIdleSince = 0;
        while (!stopping_ && !ioFailed_) {
            const auto result = WaitForMultipleObjects(2, events, FALSE,
                compressionScheduled_ ? compressionStepInterval : INFINITE);
            if (result == WAIT_TIMEOUT) {
                std::unique_lock lock(terminalMutex_, std::try_to_lock);
                if (!lock || stopping_ || snapshotBlocked_) continue;
                uint64_t activity = 0;
                if (ghostty_terminal_compression_activity(terminal_, &activity) != GHOSTTY_SUCCESS) {
                    compressionUnavailable_ = true;
                    compressionScheduled_ = false;
                    continue;
                }
                const auto now = GetTickCount64();
                if (compressionActivity_ != activity) {
                    compressionActivity_ = activity;
                    compressionIdleSince = now;
                } else if (now - compressionIdleSince >= compressionIdleInterval) {
                    GhosttyTerminalCompressionResult step{};
                    const auto compressed = ghostty_terminal_compress(terminal_,
                        GHOSTTY_TERMINAL_COMPRESSION_MODE_INCREMENTAL, &step);
                    compressionUnavailable_ = compressed != GHOSTTY_SUCCESS ||
                        step == GHOSTTY_TERMINAL_COMPRESSION_RESULT_UNSUPPORTED;
                    if (compressionUnavailable_ || step == GHOSTTY_TERMINAL_COMPRESSION_RESULT_COMPLETE)
                        compressionScheduled_ = false;
                }
                continue;
            }
            if (result == WAIT_FAILED) {
                const auto waitError = GetLastError();
                waitError_ = waitError;
                diagnose(DiagnosticOperation::WaitForChild, DiagnosticDomain::Win32, waitError, id_);
                ioFailed_ = true;
            }
            if (result != WAIT_OBJECT_0 + 1 || stopping_ || ioFailed_) break;
            updateSize(size, console.value);
            if (resizeMismatch_) break;
        }
    } catch (...) { diagnoseException(DiagnosticOperation::SessionWorker, id_); ioFailed_ = true; }
    const bool cancelled = stopping_;
    DWORD exitCode = 0;
    const bool exited = WaitForSingleObject(process.get(), 0) == WAIT_OBJECT_0 &&
                        GetExitCodeProcess(process.get(), &exitCode);
    stopWriter();
    if (writer.joinable()) CancelSynchronousIo(writer.native_handle());
    shutdownStage_ = ShutdownStage::CloseJob;
    job.reset();
    shutdownStage_ = ShutdownStage::CloseConsole;
#ifdef STILL_WINDOW_TESTS
    if (const auto delay = shutdownDelay_.load()) Sleep(delay);
#endif
    // Windows 10 can block here until the output pipe is drained by the reader.
    if (!reader.joinable() || ioFailed_) {
        if (reader.joinable()) {
            shutdownStage_ = ShutdownStage::JoinReader;
            abortOutput_ = true;
            cancelIoAndJoin(reader);
        }
        outputRead.reset();
    }
    shutdownStage_ = ShutdownStage::CloseConsole;
    console.close();
    if (writer.joinable()) {
        shutdownStage_ = ShutdownStage::JoinWriter;
        cancelIoAndJoin(writer);
    }
    if (reader.joinable()) {
        shutdownStage_ = ShutdownStage::JoinReader;
        // The console close can return before the output writer reaches EOF.
        if (WaitForSingleObject(reader.native_handle(), 1000) == WAIT_TIMEOUT) {
            abortOutput_ = true;
            cancelIoAndJoin(reader);
        } else {
            reader.join();
        }
    }
    shutdownStage_ = ShutdownStage::SessionWorker;
    if (resizeMismatch_) finish(L"Terminal and console sizes diverged. Restart the shell.");
    else if (cancelled) finish(name + L" session stopped.");
    else if (!started) finish(L"Could not start the " + name + L" session.");
    else if (exited) finish(name + L" exited (" + std::to_wstring(exitCode) + L").");
    else finish(name + L" ended. Its exit code is unavailable.");
}

void Terminal::wakeScrollbackCompressionLocked() {
    if (!config_.scrollbackCompression || compressionUnavailable_ || compressionScheduled_ || done_) return;
    uint64_t activity = 0;
    if (ghostty_terminal_compression_activity(terminal_, &activity) != GHOSTTY_SUCCESS ||
        compressionActivity_ == activity) return;
    compressionScheduled_ = true;
    SetEvent(control_);
}

void Terminal::resize(uint16_t columns, uint16_t rows, uint32_t width, uint32_t height) {
    if (!ready_ || stopping_ || (done_ && !readOnly_) || !columns || !rows || !width || !height) return;
    std::lock_guard lock(terminalMutex_);
    const Size next{columns, rows, width, height};
    if (readOnly_) {
        desiredSize_ = next;
        if (snapshotLoading() || appliedSize_ == next) return;
        if (ghostty_terminal_resize(terminal_, columns, rows, width, height) == GHOSTTY_SUCCESS) {
            appliedSize_ = next;
            ++gridGeneration_;
        }
        return;
    }
    if (desiredSize_ == next && !resizeFailed_) return;
    desiredSize_ = next;
    ++resizeGeneration_;
    SetEvent(control_);
}

bool Terminal::resizeGrid(Size size) {
    std::lock_guard lock(terminalMutex_);
    if (appliedSize_ == size) return true;
    if (ghostty_terminal_resize(terminal_, size.columns, size.rows, size.width, size.height) != GHOSTTY_SUCCESS)
        return false;
    appliedSize_ = size;
    ++gridGeneration_;
    wakeScrollbackCompressionLocked();
    return true;
}

void Terminal::updateSize(COORD& signalled, HPCON console) {
    for (int attempt = 0; attempt < 3 && !stopping_ && !ioFailed_; ++attempt) {
        Size requested;
        uint64_t generation;
        {
            std::lock_guard lock(terminalMutex_);
            requested = desiredSize_;
            generation = resizeGeneration_;
        }
        const COORD next{static_cast<SHORT>(requested.columns), static_cast<SHORT>(requested.rows)};
        bool sent = signalled.X == next.X && signalled.Y == next.Y;
        if (!sent) {
#ifdef STILL_SMOKE_TESTS
            if (failResizeAttempts_) --failResizeAttempts_;
            else
#endif
            {
                // ConPTY may need the reader to drain output while sending the resize signal.
                const auto result = conptyApi().resize(console, next);
                sent = SUCCEEDED(result);
                if (!sent) diagnose(DiagnosticOperation::ResizeConsole, DiagnosticDomain::HResult, result, id_);
            }
        }
        if (sent) {
            signalled = next;
            if (!resizeGrid(requested)) {
                diagnose(DiagnosticOperation::ResizeConsole, DiagnosticDomain::Ghostty,
                         static_cast<uint32_t>(GHOSTTY_INVALID_VALUE), id_);
                resizeMismatch_ = true;
                return;
            }
            resizeFailed_ = false;
            notify();
            return;
        }
        {
            std::lock_guard lock(terminalMutex_);
            if (generation != resizeGeneration_) return; // The newer request already woke the worker.
        }
        if (attempt < 2) Sleep(50);
    }
    if (stopping_ || ioFailed_) return;
    resizeFailed_ = true;
    notify();
}
