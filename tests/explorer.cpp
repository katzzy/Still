#include <windows.h>
#include <shlobj.h>
#include <wrl/implements.h>
#include <filesystem>
#include <bit>
#include <cstdio>
#include <initializer_list>

using namespace Microsoft::WRL;

class FolderSite final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IServiceProvider> {
public:
    ComPtr<IShellView> view;
    HRESULT STDMETHODCALLTYPE QueryService(REFGUID service, REFIID iid, void** result) override {
        return service == SID_SFolderView ? view->QueryInterface(iid, result) : E_NOINTERFACE;
    }
};

bool launch(IExplorerCommand* command, IShellItemArray* items) {
    const auto name = L"Local\\StillExplorerTest-" + std::to_wstring(GetCurrentProcessId());
    const auto ready = CreateEventW(nullptr, FALSE, FALSE, name.c_str());
    if (!ready) return false;
    const bool ok = SetEnvironmentVariableW(L"STILL_TEST_LAUNCH_EVENT", name.c_str()) &&
                    SUCCEEDED(command->Invoke(items, nullptr)) && WaitForSingleObject(ready, 5000) == WAIT_OBJECT_0;
    SetEnvironmentVariableW(L"STILL_TEST_LAUNCH_EVENT", nullptr);
    CloseHandle(ready);
    return ok;
}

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
    if (!GetModuleFileNameW(nullptr, file, MAX_PATH)) return false;
    wcscpy_s(directory, std::filesystem::path(file).parent_path().c_str());
    for (auto path : {file, directory}) {
        ComPtr<IShellItem> item;
        ComPtr<IShellItemArray> items;
        if (FAILED(SHCreateItemFromParsingName(path, nullptr, IID_PPV_ARGS(&item))) ||
            FAILED(SHCreateShellItemArrayFromShellItem(item.Get(), IID_PPV_ARGS(&items))) ||
            FAILED(command->GetState(items.Get(), TRUE, &state)) ||
            state != static_cast<EXPCMDSTATE>(path == file ? ECS_HIDDEN : ECS_ENABLED)) return false;
        if (path == file) {
            if (SUCCEEDED(command->Invoke(items.Get(), nullptr))) return false;
            continue;
        }
        if (!launch(command.Get(), items.Get())) return false;
        ComPtr<IShellFolder> folder;
        ComPtr<IObjectWithSite> receiver;
        auto site = Make<FolderSite>();
        if (!site || FAILED(command.As(&receiver)) ||
            FAILED(item->BindToHandler(nullptr, BHID_SFObject, IID_PPV_ARGS(&folder)))) return false;
        SFV_CREATE create{sizeof(create), folder.Get()};
        if (FAILED(SHCreateShellFolderView(&create, &site->view)) ||
            FAILED(receiver->SetSite(site.Get())) || !launch(command.Get(), nullptr) ||
            FAILED(receiver->SetSite(nullptr))) return false;
    }
    return true;
}

_Use_decl_annotations_
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR arguments, int) {
    if (*arguments) {
        // The fixture occupies the sibling Still.exe path in a directory containing spaces.
        wchar_t file[MAX_PATH]{}, name[128]{};
        if (!GetModuleFileNameW(nullptr, file, MAX_PATH) ||
            !GetEnvironmentVariableW(L"STILL_TEST_LAUNCH_EVENT", name, ARRAYSIZE(name))) return 1;
        const auto expected = L"--working-directory \"" + std::filesystem::path(file).parent_path().wstring() + L"\"";
        if (expected != arguments) return 1;
        const auto ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, name);
        if (!ready) return 1;
        SetEvent(ready);
        CloseHandle(ready);
        return 0;
    }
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
