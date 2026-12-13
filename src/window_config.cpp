#include "window.h"
#include "diagnostics.h"
#include "win32_resource.h"

#include <filesystem>
#include <mutex>
#include <thread>
#include <system_error>
#include <utility>

namespace still {
namespace {
constexpr UINT ConfigChanged = WM_APP + 1;

struct Reload {
    std::optional<Config> config;
    std::wstring status;
    bool warning = false;
    std::vector<ShortcutBinding> bindings;
};

std::optional<Config> parseWindowConfig(const ConfigDocument& document, std::wstring& error,
                                        std::vector<ShortcutBinding>& bindings) {
    auto config = parseConfig(document, error);
    if (!config) return std::nullopt;
    bindings = readBindings(config->shortcuts, &error);
    if (!error.empty()) return std::nullopt;
    return config;
}

class ConfigMonitor {
public:
    explicit ConfigMonitor(const Config& config) : active(config), path(configPath()) {
        constexpr auto name = L"StillTerminal.ConfigMonitor";
        WNDCLASSW type{};
        type.lpfnWndProc = procedure;
        type.hInstance = instance;
        type.lpszClassName = name;
        RegisterClassW(&type);
        window.reset(CreateWindowExW(0, name, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance, this));
        stop.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        reload.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (window && stop && reload) worker = std::thread([this] {
            try {
                watch();
            } catch (...) {
                diagnoseException(DiagnosticOperation::WindowMessage);
            }
        });
    }

    ~ConfigMonitor() {
        if (stop) SetEvent(stop.get());
        if (worker.joinable()) worker.join();
        window.reset();
    }

    Config active;
    Win32Handle reload;

private:
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) try {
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
                    if (!Window::applyConfig(*result->config, &monitor.active, &result->bindings)) {
                        result->status = L"Settings could not be applied. Check the terminal font, then choose Reload now to retry.";
                        result->warning = true;
                    }
                }
                Window::showConfigStatus(result->warning ? result->status : L"");
                if (!result->status.empty()) refreshSettings(result->status);
            }
            return 0;
        }
        return DefWindowProcW(window, message, wparam, lparam);
    } catch (...) {
        diagnoseException(DiagnosticOperation::WindowMessage);
        return message == WM_NCCREATE ? FALSE : 0;
    }

    void queue(Reload result) {
        std::lock_guard lock(mutex);
        pending = std::move(result);
        if (!PostMessageW(window.get(), ConfigChanged, 0, 0))
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category());
    }

    void watch() {
        const auto directory = std::filesystem::path(path).parent_path().wstring();
        struct ChangeNotification {
            HANDLE value = nullptr;
            ~ChangeNotification() { reset(); }
            void reset() {
                if (value) FindCloseChangeNotification(std::exchange(value, nullptr));
            }
        } change;
        HANDLE handles[] = {stop.get(), reload.get(), nullptr};
        std::optional<std::string> bytes;
        std::wstring lastError;
        bool hadFile = false;
        bool read = true;
        bool force = true;
        ULONGLONG nextPoll = 0;

        for (;;) {
            if (!handles[2]) {
                const auto notification = FindFirstChangeNotificationW(configFilePath(directory).c_str(), FALSE,
                    FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);
                if (notification != INVALID_HANDLE_VALUE) handles[2] = change.value = notification;
            }
            if (read) {
                try {
                    std::wstring error;
                    auto document = readConfigDocument(path, error);
                    for (int attempt = 0; !document && attempt < 3; ++attempt) {
                        if (WaitForSingleObject(stop.get(), 100) == WAIT_OBJECT_0) break;
                        document = readConfigDocument(path, error);
                    }
                    if (document && document->exists) {
                        hadFile = true;
                        if (force || !bytes || *bytes != document->bytes || !lastError.empty()) {
                            bytes = document->bytes;
                            std::vector<ShortcutBinding> bindings;
                            auto config = parseWindowConfig(*document, error, bindings);
                            const bool valid = config.has_value();
                            if (valid || error != lastError || force)
                                queue({std::move(config), valid ? L"Configuration loaded." : error, !valid, std::move(bindings)});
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
                    force = false;
                } catch (...) {
                    diagnoseException(DiagnosticOperation::WindowMessage);
                    bytes.reset();
                }
                read = false;
                nextPoll = GetTickCount64() + 3000;
            }

            const auto now = GetTickCount64();
            const auto delay = static_cast<DWORD>(nextPoll > now ? nextPoll - now : 0);
            const auto result = WaitForMultipleObjects(handles[2] ? 3 : 2, handles, FALSE, delay);
            if (result == WAIT_OBJECT_0 || result == WAIT_FAILED) break;
            force = result == WAIT_OBJECT_0 + 1;
            if (result == WAIT_OBJECT_0 + 2 && handles[2]) {
                if (!FindNextChangeNotification(handles[2])) {
                    change.reset();
                    handles[2] = nullptr;
                }
                // Editors often truncate, write and rename within the same save.
                if (WaitForSingleObject(stop.get(), 175) == WAIT_OBJECT_0) break;
            }
            read = true;
        }
    }

    std::wstring path;
    struct DestroyMonitorWindow {
        void operator()(HWND handle) const { DestroyWindow(handle); }
    };
    std::unique_ptr<std::remove_pointer_t<HWND>, DestroyMonitorWindow> window;
    Win32Handle stop;
    std::thread worker;
    std::mutex mutex;
    std::optional<Reload> pending;
};

std::unique_ptr<ConfigMonitor> monitor;
}

Config readStartupConfig(std::wstring& error) {
    const auto document = readConfigDocument(configPath(), error);
    if (document) {
        std::vector<ShortcutBinding> bindings;
        if (auto config = parseWindowConfig(*document, error, bindings)) return std::move(*config);
    }
    std::wstring unused;
    return parseConfig(ConfigDocument{}, unused).value_or(Config{});
}

void startConfigMonitor(const Config& config) { monitor = std::make_unique<ConfigMonitor>(config); }
void stopConfigMonitor() { monitor.reset(); }
const Config* activeConfig() { return monitor ? &monitor->active : nullptr; }
void requestConfigReload() {
    if (monitor && monitor->reload) SetEvent(monitor->reload.get());
}
}
