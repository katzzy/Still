#include "window.h"
#include "windows_shell.h"
#include "diagnostics.h"
#include "updates.h"

#include <utility>

namespace still {
HINSTANCE instance;
int windows = 0;
int closingWindows = 0;
bool timerFallback = false;

// Only the foreground window uses the precise wakeup. Keep its WM_TIMER as a
// fallback for modal message loops and systems without high-resolution timers.
static WindowWakeTimers timers;
#ifdef STILL_WINDOW_TESTS
WindowWakeTimers& testWakeTimers() { return timers; }
#endif

static bool armWake(HANDLE timer, FrameScheduler::Clock::duration delay) {
    if (!timer) return false;
    using TimerTicks = std::chrono::duration<LONGLONG, std::ratio<1, 10000000>>;
    LARGE_INTEGER due{};
    due.QuadPart = -std::chrono::ceil<TimerTicks>(delay).count();
    return SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) != FALSE;
}

void scheduleFrameWake(HWND window, FrameScheduler::Clock::duration delay) {
    if (armWake(timers.frameWake.get(), delay)) timers.frameOwner = window;
}

void cancelAnimationWake(HWND window) {
    if (timers.animationOwner != window) return;
    timers.animationOwner = nullptr;
    CancelWaitableTimer(timers.animationWake.get());
}

void scheduleAnimationWake(HWND window, FrameScheduler::Clock::duration delay) {
    if (armWake(timers.animationWake.get(), delay)) timers.animationOwner = window;
}

void dispatchAnimationWake() {
    if (auto owner = std::exchange(timers.animationOwner, nullptr))
        SendMessageW(owner, WM_TIMER, FrameDeadlineTimer, 0);
}

void cancelFrameWake(HWND window) {
    if (timers.frameOwner != window) return;
    timers.frameOwner = nullptr;
    CancelWaitableTimer(timers.frameWake.get());
}

void dispatchFrameWake() {
    if (auto owner = std::exchange(timers.frameOwner, nullptr)) SendMessageW(owner, FrameProbe, 0, 0);
}

static ULONGLONG shutdownDeadline = 0;
static SRWLOCK shutdownLock = SRWLOCK_INIT;

static void scheduleShutdownTimer(PTP_TIMER timer, ULONGLONG milliseconds) {
    const ULONGLONG relative = 0ull - milliseconds * 10000;
    FILETIME due{static_cast<DWORD>(relative), static_cast<DWORD>(relative >> 32)};
    SetThreadpoolTimer(timer, &due, 0, 0);
}

static PTP_TIMER shutdownTimer() {
    static PTP_TIMER timer = CreateThreadpoolTimer([](PTP_CALLBACK_INSTANCE, void*, PTP_TIMER current) {
        AcquireSRWLockExclusive(&shutdownLock);
        if (shutdownDeadline) {
            const auto now = GetTickCount64();
            if (now >= shutdownDeadline) TerminateProcess(GetCurrentProcess(), ERROR_TIMEOUT);
            else scheduleShutdownTimer(current, shutdownDeadline - now);
        }
        ReleaseSRWLockExclusive(&shutdownLock);
    }, nullptr, nullptr);
    return timer;
}

void armShutdownDeadline() {
    if (!closingWindows || closingWindows != windows) return;
    const auto timer = shutdownTimer();
    AcquireSRWLockExclusive(&shutdownLock);
    if (!shutdownDeadline) {
        shutdownDeadline = GetTickCount64() + SessionShutdownGraceMs;
        if (timer) scheduleShutdownTimer(timer, SessionShutdownGraceMs);
    }
    ReleaseSRWLockExclusive(&shutdownLock);
}

void cancelShutdownDeadline() {
    AcquireSRWLockExclusive(&shutdownLock);
    if (shutdownDeadline) {
        shutdownDeadline = 0;
        if (const auto timer = shutdownTimer()) SetThreadpoolTimer(timer, nullptr, 0, 0);
    }
    ReleaseSRWLockExclusive(&shutdownLock);
}

bool shutdownDeadlineExpired() {
    return shutdownDeadline && !shutdownTimer() && closingWindows == windows && GetTickCount64() >= shutdownDeadline;
}

Window* WindowManager::lookup(HWND handle) {
    if (!handle || GetWindowThreadProcessId(handle, nullptr) != GetCurrentThreadId() ||
        reinterpret_cast<WNDPROC>(GetClassLongPtrW(handle, GCLP_WNDPROC)) != Window::procedure)
        return nullptr;
    return reinterpret_cast<Window*>(GetWindowLongPtrW(handle, GWLP_USERDATA));
}

Window* WindowManager::resolve(WindowId id) {
    auto* window = lookup(id.handle);
    return window && window->id().generation == id.generation ? window : nullptr;
}

std::vector<Window*> WindowManager::snapshot() {
    struct Enumeration {
        std::vector<Window*> windows;
        std::exception_ptr failed;
    } enumeration;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND handle, LPARAM context) -> BOOL {
        auto& result = *reinterpret_cast<Enumeration*>(context);
        try {
            if (auto* window = WindowManager::lookup(handle)) result.windows.push_back(window);
            return TRUE;
        } catch (...) {
            result.failed = std::current_exception();
            return FALSE;
        }
    }, reinterpret_cast<LPARAM>(&enumeration));
    if (enumeration.failed) std::rethrow_exception(enumeration.failed);
    return std::move(enumeration.windows);
}

int runWindowApplication(LaunchOptions options, Config config, const std::wstring& configError) {
    if (!configError.empty()) {
        Window::showConfigStatus(configError);
        refreshSettings(configError + L" Still started with default settings.");
    }
    startConfigMonitor(config);
    const bool automaticUpdateChecks = config.automaticUpdateChecks;
    const auto updateChannel = config.updateChannel;
    const SessionConfig shells = config;
    SessionManager sessions;
    openWindow(sessions, std::move(options), std::move(config));
    if (!windows) {
        stopConfigMonitor();
        return 1;
    }
    publishJumpTasks(shells);
    startUpdateChecks(automaticUpdateChecks, updateChannel);
    const auto sessionUpdates = Terminal::updateFallbackEvent();
    timers.frameWake.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                           TIMER_MODIFY_STATE | SYNCHRONIZE));
    timers.animationWake.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                               TIMER_MODIFY_STATE | SYNCHRONIZE));
    HANDLE events[3]{};
    DWORD handles = 0;
    if (sessionUpdates) events[handles++] = sessionUpdates;
    if (timers.frameWake) events[handles++] = timers.frameWake.get();
    if (timers.animationWake) events[handles++] = timers.animationWake.get();
    constexpr unsigned messagesBetweenEventChecks = 32;
    MSG message{};
    int exitCode = 0;
    unsigned dispatched = 0;
    ULONGLONG nextMaintenance = 0;
    const auto maintenanceNeeded = [&] { return timerFallback || closingWindows || !sessionUpdates; };
    for (;;) {
        if (maintenanceNeeded()) {
            const auto now = GetTickCount64();
            if (now >= nextMaintenance) {
                nextMaintenance = now + 100;
                if (!sessionUpdates) Window::dispatchPendingSessionUpdates();
                Window::maintainWindows();
            }
        }
        // Check the event periodically even if the message queue stays busy.
        const bool checkEvent = dispatched == messagesBetweenEventChecks;
        if (checkEvent || !PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            dispatched = 0;
            DWORD timeout = checkEvent ? 0 : INFINITE;
            if (!checkEvent && maintenanceNeeded()) {
                const auto now = GetTickCount64();
                timeout = nextMaintenance > now ? static_cast<DWORD>(nextMaintenance - now) : 0;
            }
            const auto result = MsgWaitForMultipleObjectsEx(handles, events,
                                                           timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (result == WAIT_FAILED) {
                diagnose(DiagnosticOperation::WindowMessage, DiagnosticDomain::Win32, GetLastError());
                exitCode = 1;
                break;
            }
            if (sessionUpdates && result == WAIT_OBJECT_0) Window::dispatchPendingSessionUpdates();
            else if (result < WAIT_OBJECT_0 + handles) {
                if (events[result - WAIT_OBJECT_0] == timers.animationWake.get()) dispatchAnimationWake();
                else dispatchFrameWake();
            }
            continue;
        }
        ++dispatched;
        if (message.message == WM_QUIT) {
            exitCode = static_cast<int>(message.wParam);
            break;
        }
        if (translateSettings(message)) continue;
        auto root = GetAncestor(message.hwnd, GA_ROOT);
        auto* state = WindowManager::lookup(root);
        if (state && state->pretranslate(message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    stopUpdateChecks();
    stopConfigMonitor();
    return exitCode;
}
}
