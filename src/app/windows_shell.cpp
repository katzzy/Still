#include "windows_shell.h"

#include <shobjidl.h>
#include <propkey.h>
#include <propvarutil.h>
#include <wrl/client.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.UI.Notifications.h>
#include <filesystem>

namespace still {
namespace {
using Microsoft::WRL::ComPtr;
using namespace winrt::Windows::UI::Notifications;
using winrt::Windows::Data::Xml::Dom::XmlDocument;
constexpr wchar_t appId[] = L"Still.Terminal.Desktop";
constexpr wchar_t uninstallKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\{F964EE3B-623A-49E3-B96C-89358BDA17A3}_is1";
std::wstring installedApp;

HRESULT addTask(IObjectCollection* tasks, const wchar_t* app, const wchar_t* title, const wchar_t* arguments) {
    ComPtr<IShellLinkW> link;
    ComPtr<IPropertyStore> properties;
    HRESULT hr;
    if (FAILED(hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) ||
        FAILED(hr = link->SetPath(app)) || FAILED(hr = link->SetArguments(arguments)) ||
        FAILED(hr = link->SetIconLocation(app, 0)) || FAILED(hr = link.As(&properties))) return hr;
    PROPVARIANT value{};
    if (FAILED(hr = InitPropVariantFromString(title, &value))) return hr;
    hr = properties->SetValue(PKEY_Title, value);
    PropVariantClear(&value);
    if (FAILED(hr) || FAILED(hr = properties->Commit())) return hr;
    return tasks->AddObject(link.Get());
}

XmlDocument toastContent(std::wstring_view title, std::wstring_view message) {
    XmlDocument xml;
    xml.LoadXml(L"<toast><visual><binding template='ToastGeneric'><text/><text/></binding></visual></toast>");
    auto lines = xml.GetElementsByTagName(L"text");
    lines.Item(0).InnerText(title.empty() || message.empty() ? std::wstring_view(L"Still Terminal") : title);
    lines.Item(1).InnerText(message.empty() ? title : message);
    return xml;
}
}

void initializeShellIdentity() noexcept try {
    // A portable copy must never replace the installed application's tasks or notifications.
    std::wstring path(32768, L'\0'), location(32768, L'\0');
    DWORD bytes = static_cast<DWORD>(location.size() * sizeof(wchar_t));
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size() ||
        RegGetValueW(HKEY_CURRENT_USER, uninstallKey, L"InstallLocation", RRF_RT_REG_SZ, nullptr,
                     location.data(), &bytes) != ERROR_SUCCESS) return;
    path.resize(length);
    const auto expected = std::filesystem::path(location.c_str()) / L"Still.exe";
    if (!_wcsicmp(expected.c_str(), path.c_str()) && SUCCEEDED(SetCurrentProcessExplicitAppUserModelID(appId)))
        installedApp = std::move(path);
} catch (...) {
    // Shell integration is optional.
}

bool removeJumpTasks() noexcept {
    if (installedApp.empty()) return true;
    ComPtr<ICustomDestinationList> list;
    return SUCCEEDED(CoCreateInstance(CLSID_DestinationList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&list))) &&
           SUCCEEDED(list->DeleteList(appId));
}

void publishJumpTasks(const SessionConfig& config) noexcept try {
    if (installedApp.empty()) return;
    ComPtr<IObjectCollection> tasks;
    if (FAILED(CoCreateInstance(CLSID_EnumerableObjectCollection, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&tasks)))) return;
    if (FAILED(addTask(tasks.Get(), installedApp.c_str(), L"New window", L""))) return;
    for (const auto shell : BuiltinShells) {
        if (!availableShellPath(shell, config, true)) continue;
        const auto argument = std::wstring(L"--shell ") + shellKey(shell);
        if (FAILED(addTask(tasks.Get(), installedApp.c_str(), shellName(shell), argument.c_str()))) return;
    }
    ComPtr<ICustomDestinationList> list;
    ComPtr<IObjectArray> removed;
    UINT slots{};
    if (FAILED(CoCreateInstance(CLSID_DestinationList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&list))) ||
        FAILED(list->SetAppID(appId)) || FAILED(list->BeginList(&slots, IID_PPV_ARGS(&removed)))) return;
    if (FAILED(list->AddUserTasks(tasks.Get())) || FAILED(list->CommitList())) list->AbortList();
} catch (...) {
    // A disabled shell or unavailable profile must not interrupt startup.
}

bool deliverToast(std::wstring_view title, std::wstring_view message) noexcept try {
    if (installedApp.empty()) return false;
    const auto notifier = ToastNotificationManager::CreateToastNotifier(appId);
    // A denied notification must never be retried through the tray.
    if (notifier.Setting() != NotificationSetting::Enabled) return true;
    notifier.Show(ToastNotification(toastContent(title, message)));
    return true;
} catch (...) {
    return false;
}

#ifdef STILL_WINDOW_TESTS
bool testWindowsShell() try {
    const auto xml = toastContent(L"<app>", L"A & B</text><text>extra");
    const auto lines = xml.GetElementsByTagName(L"text");
    if (lines.Length() != 2 || lines.Item(0).InnerText() != L"<app>" ||
        lines.Item(1).InnerText() != L"A & B</text><text>extra") return false;
    ComPtr<IObjectCollection> tasks;
    ComPtr<IShellLinkW> link;
    wchar_t path[MAX_PATH]{}, argument[64]{};
    return GetModuleFileNameW(nullptr, path, MAX_PATH) &&
           SUCCEEDED(CoCreateInstance(CLSID_EnumerableObjectCollection, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&tasks))) &&
           SUCCEEDED(addTask(tasks.Get(), path, L"Command Prompt", L"--shell cmd")) &&
           SUCCEEDED(tasks->GetAt(0, IID_PPV_ARGS(&link))) &&
           SUCCEEDED(link->GetArguments(argument, ARRAYSIZE(argument))) &&
           std::wstring_view(argument) == L"--shell cmd" && installedApp.empty();
} catch (...) {
    return false;
}
#endif
}
