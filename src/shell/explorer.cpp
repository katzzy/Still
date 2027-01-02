#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#pragma warning(push)
#pragma warning(disable: 4324) // SDK WRL aligns its static module storage.
#include <wrl.h>
#pragma warning(pop)
#include <memory>
#include <string>

using namespace Microsoft::WRL;
extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace {
std::wstring executable() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase), path.data(),
                                            static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) return {};
    path.resize(length);
    path.resize(path.rfind(L'\\') + 1);
    return path + L"Still.exe";
}
}

class __declspec(uuid("336BA62B-EB55-46B4-B72D-68C56AA47A21")) StillExplorerCommand final :
    public RuntimeClass<RuntimeClassFlags<ClassicCom>, IExplorerCommand, IObjectWithSite> {
    ComPtr<IUnknown> site_;

    HRESULT folder(IShellItemArray* items, IShellItem** result) {
        DWORD count = 0;
        HRESULT hr;
        if (items && FAILED(hr = items->GetCount(&count))) return hr;
        if (count == 1) return items->GetItemAt(0, result);
        if (count || !site_) return E_INVALIDARG;
        ComPtr<IFolderView> view;
        ComPtr<IPersistFolder2> current;
        if (FAILED(hr = IUnknown_QueryService(site_.Get(), SID_SFolderView, IID_PPV_ARGS(&view))) ||
            FAILED(hr = view->GetFolder(IID_PPV_ARGS(&current)))) return hr;
        PIDLIST_ABSOLUTE pidl{};
        if (FAILED(hr = current->GetCurFolder(&pidl))) return hr;
        hr = SHCreateItemFromIDList(pidl, IID_PPV_ARGS(result));
        CoTaskMemFree(pidl);
        return hr;
    }

public:
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* site) override {
        site_ = site;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetSite(REFIID iid, void** out) override {
        return site_ ? site_->QueryInterface(iid, out) : E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE GetTitle(IShellItemArray*, PWSTR* title) override {
        return SHStrDupW(L"Open Still here", title);
    }
    HRESULT STDMETHODCALLTYPE GetIcon(IShellItemArray*, PWSTR* icon) override try {
        return SHStrDupW((executable() + L",0").c_str(), icon);
    } catch (...) { return E_OUTOFMEMORY; }
    HRESULT STDMETHODCALLTYPE GetToolTip(IShellItemArray*, PWSTR*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetCanonicalName(GUID* id) override {
        *id = __uuidof(StillExplorerCommand);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetState(IShellItemArray* items, BOOL, EXPCMDSTATE* state) override {
        *state = ECS_HIDDEN;
        ComPtr<IShellItem> item;
        SFGAOF attributes{};
        constexpr SFGAOF required = SFGAO_FOLDER | SFGAO_FILESYSTEM;
        if (SUCCEEDED(folder(items, &item)) && SUCCEEDED(item->GetAttributes(required, &attributes)) &&
            (attributes & required) == required) *state = ECS_ENABLED;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Invoke(IShellItemArray* items, IBindCtx*) override try {
        ComPtr<IShellItem> item;
        HRESULT hr = folder(items, &item);
        if (FAILED(hr)) return hr;
        PWSTR raw{};
        if (FAILED(hr = item->GetDisplayName(SIGDN_FILESYSPATH, &raw))) return hr;
        std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned(raw, CoTaskMemFree);
        const auto attributes = GetFileAttributesW(raw);
        if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
            wcschr(raw, L'"') || PathIsRelativeW(raw)) return E_INVALIDARG;
        const auto app = executable();
        if (app.empty()) return E_FAIL;
        std::wstring command = L"\"" + app + L"\" --working-directory \"" + raw;
        if (command.back() == L'\\') command += L'.';
        command += L'"';
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(app.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                            &startup, &process)) return HRESULT_FROM_WIN32(GetLastError());
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return S_OK;
    } catch (...) { return E_OUTOFMEMORY; }
    HRESULT STDMETHODCALLTYPE GetFlags(EXPCMDFLAGS* flags) override {
        *flags = ECF_DEFAULT;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EnumSubCommands(IEnumExplorerCommand**) override { return E_NOTIMPL; }
};

CoCreatableClass(StillExplorerCommand);

_Use_decl_annotations_
STDAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void** out) {
    return Module<InProc>::GetModule().GetClassObject(clsid, iid, out);
}

_Use_decl_annotations_
STDAPI DllCanUnloadNow() {
    return Module<InProc>::GetModule().Terminate() ? S_OK : S_FALSE;
}
