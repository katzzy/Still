#include <windows.h>
#include <shlwapi.h>
#include <filesystem>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Management.Deployment.h>

namespace {
using namespace winrt::Windows::Management::Deployment;
using winrt::Windows::Foundation::Uri;

Uri fileUri(const std::filesystem::path& path) {
    std::wstring url(32768, L'\0');
    DWORD length = static_cast<DWORD>(url.size());
    winrt::check_hresult(UrlCreateFromPathW(path.c_str(), url.data(), &length, 0));
    return Uri(url.c_str());
}

int deploy(std::wstring_view action) {
    std::wstring module(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    if (!length || length >= module.size()) return 1;
    module.resize(length);
    const auto root = std::filesystem::path(module).parent_path();
    const auto package = root / L"Still.Identity.msix";
    PackageManager manager;
    // Never remove a registration owned by another installation or publisher.
    winrt::hstring installed;
    for (const auto& candidate : manager.FindPackagesForUser(L"")) {
        const auto id = candidate.Id();
        if (id.Name() != L"Still.Terminal.Desktop" || id.Publisher() != STILL_PUBLISHER) continue;
        if (_wcsicmp(candidate.EffectiveExternalPath().c_str(), root.c_str())) return 2;
        installed = id.FullName();
        break;
    }
    if (action == L"check") return installed.empty() ? 1 : 0;
    if (action == L"remove") {
        if (!installed.empty())
            winrt::check_hresult(manager.RemovePackageAsync(installed).get().ExtendedErrorCode());
        return 0;
    }
    if (action != L"add" || !std::filesystem::is_regular_file(package)) return 1;
    AddPackageOptions options;
    options.ExternalLocationUri(fileUri(root));
    winrt::check_hresult(manager.AddPackageByUriAsync(fileUri(package), options).get().ExtendedErrorCode());
    return 0;
}
}

int wmain(int argc, wchar_t** argv) try {
    if (argc != 2) return 1;
    winrt::init_apartment();
    const auto result = deploy(argv[1]);
    winrt::uninit_apartment();
    return result;
} catch (...) {
    return static_cast<int>(winrt::to_hresult());
}
