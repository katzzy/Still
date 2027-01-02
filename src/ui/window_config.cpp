#include "window.h"
#include "diagnostics.h"
#include "resources.h"
#include "win32_resource.h"

#include <atomic>
#include <filesystem>
#include <mutex>
#include <thread>
#include <system_error>
#include <utility>

namespace still {
namespace {
constexpr UINT ConfigChanged = WM_APP + 1, ConfigStopped = WM_APP + 2;

struct Reload {
    std::optional<Config> config;
    std::wstring status;
    bool warning = false;
    std::vector<ShortcutBinding> bindings;
    uint64_t generation = 0;
};

std::optional<Config> parseWindowConfig(const ConfigDocument& document, std::wstring& error,
                                        std::vector<ShortcutBinding>& bindings) {
    auto config = parseConfig(document, error, true, configPaths().root);
    if (!config) return std::nullopt;
    bindings = readBindings(config->shortcuts, &error);
    if (!error.empty()) return std::nullopt;
    return config;
}

using ResourceStamp = std::map<std::filesystem::path, std::pair<std::filesystem::file_time_type, uintmax_t>>;

ResourceStamp resourceStamp(const std::filesystem::path& directory) {
    namespace fs = std::filesystem;
    ResourceStamp stamp;
    const ConfigPaths paths{directory};
    const auto fonts = paths.fonts();
    for (const auto& folder : {paths.themes(), paths.keymaps(), fonts}) {
        std::error_code ec;
        size_t count = 0;
        for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
            if (++count > 4096) break;
            if (it.depth() || folder != fonts) it.disable_recursion_pending();
            const auto ext = resourceKey(it->path().extension().wstring());
            if (ext != L".ini" && ext != L".ttf" && ext != L".otf") continue;
            if (it->is_regular_file(ec)) {
                const auto time = it->last_write_time(ec);
                if (!ec) stamp[it->path()] = {time, it->file_size(ec)};
            }
            if (ec) break;
        }
    }
    return stamp;
}

class ConfigService final : public ConfigMonitor {
public:
    explicit ConfigService(const Config& config) : active(config), path(configPath()) {
        constexpr auto name = L"StillTerminal.ConfigService";
        WNDCLASSW type{};
        type.lpfnWndProc = procedure;
        type.hInstance = instance;
        type.lpszClassName = name;
        RegisterClassW(&type);
        window.reset(CreateWindowExW(0, name, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance, this));
        stop.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        reload.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (!window || !stop || !reload) return;
        running = true;
        try {
            worker = std::thread([this] {
                try {
                    watch();
                } catch (...) {
                    diagnoseException(DiagnosticOperation::WindowMessage);
                    running = false;
                    PostMessageW(window.get(), ConfigStopped, 0, 0);
                }
            });
        } catch (const std::system_error&) {
            running = false;
            diagnoseException(DiagnosticOperation::WindowMessage);
        }
    }

    const Config& current() const override { return active; }

    bool requestReload() override {
        if (!running) return false;
        // A settings save supersedes any in-flight parse, even before the worker wakes.
        ++generation;
        if (SetEvent(reload.get())) return true;
        diagnose(DiagnosticOperation::WindowMessage, DiagnosticDomain::Win32, GetLastError());
        return false;
    }

    ~ConfigService() override {
        if (stop) SetEvent(stop.get());
        if (worker.joinable()) worker.join();
        window.reset();
    }

    Config active;

#ifdef STILL_WINDOW_TESTS
    bool testSupersededReload() override {
        auto stale = active;
        stale.padding = active.padding == 1 ? 2 : 1;
        const auto expected = active.padding;
        queue({std::move(stale), {}, false, {}, generation.load()});
        if (!requestReload()) return false;
        SendMessageW(window.get(), ConfigChanged, 0, 0);
        return active.padding == expected;
    }
#endif

private:
    bool applying = false;
    Win32Handle reload;
    std::atomic_uint64_t generation{0};
    std::atomic_bool running{false};
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) try {
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        } else if (message == ConfigStopped) {
            constexpr auto warning = L"Configuration monitoring stopped. Restart Still Terminal to reload settings.";
            Window::showConfigStatus(warning);
            refreshSettings(warning);
            return 0;
        } else if (message == ConfigChanged) {
            auto& monitor = *reinterpret_cast<ConfigService*>(GetWindowLongPtrW(window, GWLP_USERDATA));
            std::optional<Reload> result;
            {
                std::lock_guard lock(monitor.mutex);
                result = std::exchange(monitor.pending, std::nullopt);
            }
            if (result && result->generation == monitor.generation) {
                if (monitor.applying) {
                    monitor.requestReload();
                    return 0;
                }
                struct ApplyScope {
                    bool& applying;
                    ~ApplyScope() { applying = false; }
                } scope{monitor.applying};
                monitor.applying = true;
                if (result->config) {
                    if (!Window::applyConfig(*result->config, &monitor.active, &result->bindings)) {
                        result->status = L"Settings could not be applied. Check the terminal font, then choose Reload now to retry.";
                        result->warning = true;
                    }
                }
                if (result->generation != monitor.generation) return 0;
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
        if (result.generation != generation) return;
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
        ResourceStamp resources;
        std::wstring lastError;
        bool hadFile = false;
        bool read = true;
        bool force = true;
        ULONGLONG nextPoll = 0;

        for (;;) {
            if (!handles[2]) {
                const auto notification = FindFirstChangeNotificationW(configFilePath(directory).c_str(), TRUE,
                    FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);
                if (notification != INVALID_HANDLE_VALUE) handles[2] = change.value = notification;
            }
            if (read) {
                try {
                    auto revision = generation.load();
                    std::wstring error;
                    auto document = readConfigDocument(path, error);
                    for (int attempt = 0; !document && attempt < 3; ++attempt) {
                        if (WaitForSingleObject(stop.get(), 100) == WAIT_OBJECT_0) break;
                        document = readConfigDocument(path, error);
                    }
                    auto stamp = resourceStamp(directory);
                    if (document && (document->exists || !hadFile)) {
                        const bool created = document->exists && !hadFile;
                        hadFile = document->exists;
                        if (force || created || stamp != resources || !bytes || *bytes != document->bytes || !lastError.empty()) {
                            if (!generation.compare_exchange_strong(revision, revision + 1)) continue;
                            ++revision;
                            resources = std::move(stamp);
                            bytes = document->bytes;
                            std::vector<ShortcutBinding> bindings;
                            auto config = parseWindowConfig(*document, error, bindings);
                            const bool valid = config.has_value();
                            if (valid || error != lastError || force) {
                                std::wstring status = document->exists ? L"Configuration loaded." :
                                    L"config.toml has not been created. Save settings to create it.";
                                const auto warning = valid ? config->resourceWarning() : std::optional(error);
                                queue({std::move(config), warning.value_or(status), warning.has_value(), std::move(bindings), revision});
                            }
                            lastError = error;
                        }
                    } else {
                        bytes.reset();
                        if (document) error = L"config.toml is missing. The current settings are still active.";
                        if (error != lastError || force) {
                            if (!generation.compare_exchange_strong(revision, revision + 1)) continue;
                            queue({{}, error, true, {}, revision + 1});
                        }
                        lastError = error;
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
            if (result == WAIT_FAILED)
                throw std::system_error(static_cast<int>(GetLastError()), std::system_category());
            if (result == WAIT_OBJECT_0) return;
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

std::unique_ptr<ConfigMonitor> startConfigMonitor(const Config& config) {
    return std::make_unique<ConfigService>(config);
}

ConfigMonitor* Window::configMonitor(HWND owner) {
    auto* window = WindowManager::lookup(GetAncestor(owner, GA_ROOTOWNER));
    return window ? window->manager_.monitor.get() : nullptr;
}

const Config* activeConfig(HWND owner) {
    const auto* monitor = Window::configMonitor(owner);
    return monitor ? &monitor->current() : nullptr;
}

bool requestConfigReload(HWND owner) {
    auto* monitor = Window::configMonitor(owner);
    return monitor && monitor->requestReload();
}
}
