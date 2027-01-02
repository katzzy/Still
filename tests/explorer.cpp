#include <windows.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <bit>
#include <cstdio>
#include <initializer_list>

using Microsoft::WRL::ComPtr;

bool exercise(decltype(&DllGetClassObject) activate, decltype(&DllCanUnloadNow) unload) {
    CLSID id{};
    if (FAILED(CLSIDFromString(L"{336BA62B-EB55-46B4-B72D-68C56AA47A21}", &id))) return false;
    ComPtr<IClassFactory> factory;
    ComPtr<IExplorerCommand> command;
    if (activate(CLSID_NULL, IID_PPV_ARGS(&factory)) != CLASS_E_CLASSNOTAVAILABLE ||
        FAILED(activate(id, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateInstance(nullptr, IID_PPV_ARGS(&command))) || unload() != S_FALSE)
        return false;
    EXPCMDSTATE state{};
    if (FAILED(command->GetState(nullptr, FALSE, &state)) || state != ECS_HIDDEN ||
        SUCCEEDED(command->Invoke(nullptr, nullptr))) return false;
    wchar_t file[MAX_PATH]{}, directory[MAX_PATH]{};
    if (!GetModuleFileNameW(nullptr, file, MAX_PATH) || !GetWindowsDirectoryW(directory, MAX_PATH)) return false;
    for (auto path : {file, directory}) {
        ComPtr<IShellItem> item;
        ComPtr<IShellItemArray> items;
        if (FAILED(SHCreateItemFromParsingName(path, nullptr, IID_PPV_ARGS(&item))) ||
            FAILED(SHCreateShellItemArrayFromShellItem(item.Get(), IID_PPV_ARGS(&items))) ||
            FAILED(command->GetState(items.Get(), TRUE, &state)) ||
            state != static_cast<EXPCMDSTATE>(path == file ? ECS_HIDDEN : ECS_ENABLED)) return false;
        if (path == file && SUCCEEDED(command->Invoke(items.Get(), nullptr))) return false;
    }
    return true;
}

int wmain() {
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    const auto module = LoadLibraryExW(L"StillExplorer.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
    if (!module) return 1;
    const auto activate = std::bit_cast<decltype(&DllGetClassObject)>(GetProcAddress(module, "DllGetClassObject"));
    const auto unload = std::bit_cast<decltype(&DllCanUnloadNow)>(GetProcAddress(module, "DllCanUnloadNow"));
    const bool ok = activate && unload && exercise(activate, unload) && unload() == S_OK;
    FreeLibrary(module);
    CoUninitialize();
    if (!ok) std::fputs("Explorer command activation, folder filtering or unload failed\n", stderr);
    return ok ? 0 : 1;
}
