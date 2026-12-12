#include "window.h"

#include <filesystem>
#include <mutex>
#include <thread>
#include <utility>

namespace still {
namespace {
constexpr UINT ConfigChanged = WM_APP + 1;

struct Reload {
    std::optional<Config> config;
    std::wstring status;
    bool warning = false;
};

class ConfigMonitor {
public:
    explicit ConfigMonitor(const Config& config) : active(config), path(configPath()) {
        constexpr auto name = L"StillTerminal.ConfigMonitor";
        WNDCLASSW type{};
        type.lpfnWndProc = procedure;
        type.hInstance = instance;
        type.lpszClassName = name;
        RegisterClassW(&type);
        window = CreateWindowExW(0, name, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance, this);
        stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        reload = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (window && stop && reload) worker = std::thread([this] { watch(); });
    }

    ~ConfigMonitor() {
        if (stop) SetEvent(stop);
        if (worker.joinable()) worker.join();
        if (window) DestroyWindow(window);
        if (reload) CloseHandle(reload);
        if (stop) CloseHandle(stop);
    }

    Config active;
    HANDLE reload = nullptr;

private:
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        } else if (message == ConfigChanged) {
            auto& monitor = *reinterpret_cast<ConfigMonitor*>(GetWindowLongPtrW(window, GWLP_USERDATA));
            std::optional<Reload> result;
            {
                std::lock_guard lock(monitor.mutex);
                result = std::exchange(monitor.pending, std::nullopt);
            }
            if (result) {
                if (result->config) {
                    if (Window::applyConfig(*result->config)) monitor.active = std::move(*result->config);
                    else {
                        result->status = L"Settings could not be applied. Check that the terminal font is installed and monospaced.";
                        result->warning = true;
                    }
                }
                Window::showConfigStatus(result->warning ? result->status : L"");
                if (!result->status.empty()) refreshSettings(result->status);
            }
            return 0;
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    void queue(Reload result) {
        std::lock_guard lock(mutex);
        pending = std::move(result);
        PostMessageW(window, ConfigChanged, 0, 0);
    }

    void watch() {
        const auto directory = std::filesystem::path(path).parent_path().wstring();
        HANDLE handles[] = {stop, reload, INVALID_HANDLE_VALUE};
        std::optional<std::string> bytes;
        std::wstring lastError;
        bool hadFile = false;
        bool read = true;
        bool force = true;
        ULONGLONG nextPoll = 0;

        for (;;) {
            if (handles[2] == INVALID_HANDLE_VALUE)
                handles[2] = FindFirstChangeNotificationW(configFilePath(directory).c_str(), FALSE,
                    FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);
            if (read) {
                std::wstring error;
                auto document = readConfigDocument(path, error);
                for (int attempt = 0; !document && attempt < 3; ++attempt) {
                    if (WaitForSingleObject(stop, 100) == WAIT_OBJECT_0) break;
                    document = readConfigDocument(path, error);
                }
                if (document && document->exists) {
                    hadFile = true;
                    if (force || !bytes || *bytes != document->bytes || !lastError.empty()) {
                        bytes = document->bytes;
                        auto config = parseConfig(*document, error);
                        if (config) {
                            error = shortcutConfigError(config->shortcuts);
                            if (!error.empty()) config.reset();
                        }
                        const bool valid = config.has_value();
                        if (valid || error != lastError || force)
                            queue({std::move(config), valid ? L"Configuration loaded." : error, !valid});
                        lastError = error;
                    }
                } else if (!document || hadFile || !lastError.empty()) {
                    bytes.reset();
                    if (document) error = L"Config.ini is missing. The current settings are still active.";
                    if (error != lastError || force) queue({{}, error, true});
                    lastError = error;
                } else if (force) {
                    queue({{}, L"Config.ini has not been created. Save settings to create it."});
                }
                force = read = false;
                nextPoll = GetTickCount64() + 3000;
            }

            const auto now = GetTickCount64();
            const auto delay = static_cast<DWORD>(nextPoll > now ? nextPoll - now : 0);
            const auto result = WaitForMultipleObjects(handles[2] == INVALID_HANDLE_VALUE ? 2 : 3,
                                                       handles, FALSE, delay);
            if (result == WAIT_OBJECT_0 || result == WAIT_FAILED) break;
            force = result == WAIT_OBJECT_0 + 1;
            if (result == WAIT_OBJECT_0 + 2) {
                if (!FindNextChangeNotification(handles[2])) {
                    FindCloseChangeNotification(handles[2]);
                    handles[2] = INVALID_HANDLE_VALUE;
                }
                // Editors often truncate, write and rename within the same save.
                if (WaitForSingleObject(stop, 175) == WAIT_OBJECT_0) break;
            }
            read = true;
        }
        if (handles[2] != INVALID_HANDLE_VALUE) FindCloseChangeNotification(handles[2]);
    }

    std::wstring path;
    HWND window = nullptr;
    HANDLE stop = nullptr;
    std::thread worker;
    std::mutex mutex;
    std::optional<Reload> pending;
};

std::unique_ptr<ConfigMonitor> monitor;
}

void startConfigMonitor(const Config& config) { monitor = std::make_unique<ConfigMonitor>(config); }
void stopConfigMonitor() { monitor.reset(); }
const Config* activeConfig() { return monitor ? &monitor->active : nullptr; }
void requestConfigReload() {
    if (monitor && monitor->reload) SetEvent(monitor->reload);
}
}
