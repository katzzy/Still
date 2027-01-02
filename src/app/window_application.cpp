#include "window.h"
#include "windows_shell.h"
#include "diagnostics.h"
#include "updates.h"

#include <utility>

namespace still {
namespace {
constexpr UINT ConfigReady = WM_APP + 1;
}

AsyncDispatcher::AsyncDispatcher() {
    constexpr auto name = L"StillTerminal.AsyncDispatcher";
    WNDCLASSW type{};
    type.lpfnWndProc = procedure;
    type.hInstance = instance;
    type.lpszClassName = name;
    RegisterClassW(&type);
    window_ = CreateWindowExW(0, name, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance, this);
    if (!window_) diagnose(DiagnosticOperation::WindowMessage, DiagnosticDomain::Win32, GetLastError());
}

AsyncDispatcher::~AsyncDispatcher() {
    if (window_) DestroyWindow(window_);
}

bool AsyncDispatcher::postConfig(bool stopped) const {
    return window_ && PostMessageW(window_, ConfigReady, generation_, stopped);
}

LRESULT CALLBACK AsyncDispatcher::procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) try {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        SetLastError(0);
        if (!SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams)) &&
            GetLastError()) return FALSE;
    } else if (message == ConfigReady) {
        auto* self = reinterpret_cast<AsyncDispatcher*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (self && self->monitor_ && self->generation_ == wparam)
            self->monitor_->dispatch(lparam != 0);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
} catch (...) {
    diagnoseException(DiagnosticOperation::WindowMessage);
    return message == WM_NCCREATE ? FALSE : 0;
}

static bool armWake(HANDLE timer, FrameScheduler::Clock::duration delay) {
    if (!timer) return false;
    using TimerTicks = std::chrono::duration<LONGLONG, std::ratio<1, 10000000>>;
    LARGE_INTEGER due{};
    due.QuadPart = -std::chrono::ceil<TimerTicks>(delay).count();
    return SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) != FALSE;
}

void WindowWakeTimers::scheduleFrameWake(HWND window, FrameScheduler::Clock::duration delay) {
    if (armWake(frameWake.get(), delay)) frameOwner = window;
}

void WindowWakeTimers::cancelAnimationWake(HWND window) {
    if (animationOwner != window) return;
    animationOwner = nullptr;
    CancelWaitableTimer(animationWake.get());
}

void WindowWakeTimers::scheduleAnimationWake(HWND window, FrameScheduler::Clock::duration delay) {
    if (armWake(animationWake.get(), delay)) animationOwner = window;
}

void WindowWakeTimers::dispatchAnimationWake() {
    if (auto owner = std::exchange(animationOwner, nullptr))
        SendMessageW(owner, WM_TIMER, FrameDeadlineTimer, 0);
}

void WindowWakeTimers::cancelFrameWake(HWND window) {
    if (frameOwner != window) return;
    frameOwner = nullptr;
    CancelWaitableTimer(frameWake.get());
}

void WindowWakeTimers::dispatchFrameWake() {
    if (auto owner = std::exchange(frameOwner, nullptr)) SendMessageW(owner, FrameProbe, 0, 0);
}

static void scheduleShutdownTimer(PTP_TIMER timer, ULONGLONG milliseconds) {
    const ULONGLONG relative = 0ull - milliseconds * 10000;
    FILETIME due{static_cast<DWORD>(relative), static_cast<DWORD>(relative >> 32)};
    SetThreadpoolTimer(timer, &due, 0, 0);
}

ShutdownCoordinator::ShutdownCoordinator() : timer_(CreateThreadpoolTimer(onTimer, this, nullptr)) {}

ShutdownCoordinator::~ShutdownCoordinator() {
    if (!timer_) return;
    cancel();
    WaitForThreadpoolTimerCallbacks(timer_, TRUE);
    CloseThreadpoolTimer(timer_);
}

void CALLBACK ShutdownCoordinator::onTimer(PTP_CALLBACK_INSTANCE, void* context, PTP_TIMER current) {
    auto& self = *static_cast<ShutdownCoordinator*>(context);
    AcquireSRWLockExclusive(&self.lock_);
    if (self.deadline_) {
        const auto now = GetTickCount64();
        if (now >= self.deadline_) TerminateProcess(GetCurrentProcess(), ERROR_TIMEOUT);
        else scheduleShutdownTimer(current, self.deadline_ - now);
    }
    ReleaseSRWLockExclusive(&self.lock_);
}

void ShutdownCoordinator::arm() {
    AcquireSRWLockExclusive(&lock_);
    if (!deadline_) {
        deadline_ = GetTickCount64() + SessionShutdownGraceMs;
        if (timer_) scheduleShutdownTimer(timer_, SessionShutdownGraceMs);
    }
    ReleaseSRWLockExclusive(&lock_);
}

void ShutdownCoordinator::cancel() {
    AcquireSRWLockExclusive(&lock_);
    deadline_ = 0;
    if (timer_) SetThreadpoolTimer(timer_, nullptr, 0, 0);
    ReleaseSRWLockExclusive(&lock_);
}

bool ShutdownCoordinator::expired() const {
    return !timer_ && deadline_ && GetTickCount64() >= deadline_;
}

void WindowManager::opened() {
    shutdown_.cancel();
    ++count_;
}

void WindowManager::retiring() {
    if (++closing_ == count_) shutdown_.arm();
}

void WindowManager::destroyed(bool wasRetiring) {
    if (wasRetiring) --closing_;
    if (--count_ == 0) {
        shutdown_.cancel();
        PostQuitMessage(0);
    } else if (closing_ == count_) {
        shutdown_.arm();
    }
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

static int runMessageLoop(WindowManager& manager) {
    auto& timers = manager.timers;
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
    const auto maintenanceNeeded = [&] { return manager.timerFallback || manager.closingCount() || !sessionUpdates; };
    for (;;) {
        if (maintenanceNeeded()) {
            const auto now = GetTickCount64();
            if (now >= nextMaintenance) {
                nextMaintenance = now + 100;
                if (!sessionUpdates) Window::dispatchPendingSessionUpdates();
                Window::maintainWindows(manager);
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
                if (events[result - WAIT_OBJECT_0] == timers.animationWake.get()) timers.dispatchAnimationWake();
                else timers.dispatchFrameWake();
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
    return exitCode;
}

int Application::run(LaunchOptions options, Config config, const std::wstring& configError) {
    if (!configError.empty()) {
        Window::showConfigStatus(manager_.configStatus, configError);
        refreshSettings(configError + L" Still started with default settings.");
    }
    manager_.monitor = startConfigMonitor(config, manager_.dispatcher, manager_.configStatus);
    const bool automaticUpdateChecks = config.automaticUpdateChecks;
    const auto updateChannel = config.updateChannel;
    const SessionConfig shells = config;
    manager_.deliverToast = deliverToast;
    openWindow(manager_, std::move(options), std::move(config));
    if (manager_.empty()) {
        manager_.monitor.reset();
        return 1;
    }
    publishJumpTasks(shells);
    manager_.updates = startUpdateChecks(automaticUpdateChecks, updateChannel);
    const int exitCode = runMessageLoop(manager_);
    manager_.updates.reset();
    manager_.monitor.reset();
    return exitCode;
}
}
