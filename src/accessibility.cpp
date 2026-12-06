#include "accessibility.h"

#include <algorithm>
#include <iterator>
#include <new>

namespace {
class Provider final : public IRawElementProviderFragmentRoot, public IRawElementProviderFragment,
                       public IRawElementProviderSimple,
                       public IInvokeProvider {
public:
    Provider(const AccessibleWindow& window, AccessibleItem::Kind kind, UINT_PTR id)
        : window_(window), kind_(kind), id_(id) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** output) noexcept override {
        if (!output) return E_POINTER;
        *output = nullptr;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IRawElementProviderSimple))
            *output = static_cast<IRawElementProviderSimple*>(this);
        else if (iid == __uuidof(IRawElementProviderFragment))
            *output = static_cast<IRawElementProviderFragment*>(this);
        else if (iid == __uuidof(IRawElementProviderFragmentRoot) && kind_ == AccessibleItem::Root)
            *output = static_cast<IRawElementProviderFragmentRoot*>(this);
        else if (iid == __uuidof(IInvokeProvider) && (kind_ == AccessibleItem::Tab || kind_ == AccessibleItem::Recovery))
            *output = static_cast<IInvokeProvider*>(this);
        if (!*output) return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() noexcept override {
        const auto count = --references_;
        if (!count) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* result) noexcept override {
        *result = ProviderOptions_ServerSideProvider;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** result) noexcept override {
        *result = nullptr;
        auto window = window_->window.load();
        if (!window) return UIA_E_ELEMENTNOTAVAILABLE;
        return kind_ == AccessibleItem::Root ? UiaHostProviderFromHwnd(window, result) : S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID pattern, IUnknown** result) noexcept override {
        *result = nullptr;
        if (pattern == UIA_InvokePatternId && (kind_ == AccessibleItem::Tab || kind_ == AccessibleItem::Recovery))
            return QueryInterface(__uuidof(IInvokeProvider), reinterpret_cast<void**>(result));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID property, VARIANT* result) noexcept override {
        VariantInit(result);
        AccessibilitySnapshot snapshot;
        const auto item = find(snapshot);
        if (item == snapshot.items.end()) return UIA_E_ELEMENTNOTAVAILABLE;
        switch (property) {
        case UIA_NamePropertyId:
            result->bstrVal = SysAllocString(item->name.c_str());
            if (!result->bstrVal) return E_OUTOFMEMORY;
            result->vt = VT_BSTR;
            break;
        case UIA_ControlTypePropertyId: {
            constexpr LONG roles[] = {UIA_WindowControlTypeId, UIA_TabItemControlTypeId,
                                      UIA_DocumentControlTypeId, UIA_ButtonControlTypeId};
            result->vt = VT_I4;
            result->lVal = roles[kind_];
            break;
        }
        case UIA_IsControlElementPropertyId:
        case UIA_IsContentElementPropertyId:
        case UIA_HasKeyboardFocusPropertyId:
        case UIA_IsKeyboardFocusablePropertyId:
        case UIA_IsEnabledPropertyId:
        case UIA_IsOffscreenPropertyId:
        case UIA_SelectionItemIsSelectedPropertyId: {
            bool value = true;
            if (property == UIA_HasKeyboardFocusPropertyId) value = item->focused;
            if (property == UIA_IsKeyboardFocusablePropertyId) value = kind_ == AccessibleItem::Pane;
            if (property == UIA_IsOffscreenPropertyId) value = IsRectEmpty(&item->screen);
            if (property == UIA_SelectionItemIsSelectedPropertyId) value = item->selected;
            result->vt = VT_BOOL;
            result->boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
            break;
        }
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection direction, IRawElementProviderFragment** result) noexcept override {
        *result = nullptr;
        AccessibilitySnapshot snapshot;
        const auto item = find(snapshot);
        const auto end = snapshot.items.end();
        if (item == end) return UIA_E_ELEMENTNOTAVAILABLE;
        if (kind_ == AccessibleItem::Root) {
            if (snapshot.items.size() < 2) return S_OK;
            if (direction == NavigateDirection_FirstChild) return fragment(snapshot.items[1], result);
            if (direction == NavigateDirection_LastChild) return fragment(snapshot.items.back(), result);
        } else {
            if (direction == NavigateDirection_Parent) return fragment(snapshot.items.front(), result);
            if (direction == NavigateDirection_NextSibling && std::next(item) != end)
                return fragment(*std::next(item), result);
            if (direction == NavigateDirection_PreviousSibling && item != std::next(snapshot.items.begin()))
                return fragment(*std::prev(item), result);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** result) noexcept override {
        *result = nullptr;
        if (kind_ == AccessibleItem::Root) return S_OK;
        auto array = SafeArrayCreateVector(VT_I4, 0, 4);
        if (!array) return E_OUTOFMEMORY;
        LONG parts[]{UiaAppendRuntimeId, kind_, static_cast<LONG>(id_), static_cast<LONG>(id_ >> 32)};
        for (LONG index = 0; index < 4; ++index) {
            const auto status = SafeArrayPutElement(array, &index, &parts[index]);
            if (FAILED(status)) { SafeArrayDestroy(array); return status; }
        }
        *result = array;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* result) noexcept override {
        *result = {};
        AccessibilitySnapshot snapshot;
        const auto item = find(snapshot);
        if (item == snapshot.items.end()) return UIA_E_ELEMENTNOTAVAILABLE;
        const auto& r = item->screen;
        *result = {double(r.left), double(r.top), double(r.right - r.left), double(r.bottom - r.top)};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** result) noexcept override {
        *result = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** result) noexcept override {
        *result = new (std::nothrow) Provider(window_, AccessibleItem::Root, 0);
        return *result ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE SetFocus() noexcept override {
        return kind_ == AccessibleItem::Pane ? action() : UIA_E_NOTSUPPORTED;
    }
    HRESULT STDMETHODCALLTYPE ElementProviderFromPoint(double x, double y, IRawElementProviderFragment** result) noexcept override {
        *result = nullptr;
        AccessibilitySnapshot snapshot;
        if (!query(snapshot)) return UIA_E_ELEMENTNOTAVAILABLE;
        POINT point{static_cast<LONG>(x), static_cast<LONG>(y)};
        for (auto item = snapshot.items.rbegin(); item != snapshot.items.rend(); ++item)
            if (PtInRect(&item->screen, point)) return fragment(*item, result);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFocus(IRawElementProviderFragment** result) noexcept override {
        *result = nullptr;
        AccessibilitySnapshot snapshot;
        if (!query(snapshot)) return UIA_E_ELEMENTNOTAVAILABLE;
        for (const auto& item : snapshot.items) if (item.focused) return fragment(item, result);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Invoke() noexcept override { return action(); }

private:
    bool query(AccessibilitySnapshot& snapshot) const noexcept {
        auto window = window_->window.load();
        if (!window) return false;
        try {
            UINT_PTR token;
            {
                std::lock_guard lock(window_->mutex);
                token = ++window_->next;
                window_->requests.emplace(token, &snapshot);
            }
            const auto result = SendMessageW(window, AccessibilityQuery, token, 0);
            std::lock_guard lock(window_->mutex);
            window_->requests.erase(token);
            return result != 0;
        } catch (...) { return false; }
    }
    std::vector<AccessibleItem>::iterator find(AccessibilitySnapshot& snapshot) const noexcept {
        if (!query(snapshot)) return snapshot.items.end();
        return std::find_if(snapshot.items.begin(), snapshot.items.end(), [&](const auto& item) {
            return item.kind == kind_ && item.id == id_;
        });
    }
    HRESULT fragment(const AccessibleItem& item, IRawElementProviderFragment** result) const noexcept {
        *result = new (std::nothrow) Provider(window_, item.kind, item.id);
        return *result ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT action() const noexcept {
        auto window = window_->window.load();
        return window && PostMessageW(window, AccessibilityInvoke, kind_, id_) ? S_OK : UIA_E_ELEMENTNOTAVAILABLE;
    }
    AccessibleWindow window_;
    AccessibleItem::Kind kind_;
    UINT_PTR id_;
    std::atomic<ULONG> references_{1};
};
}

LRESULT accessibleWindowObject(const AccessibleWindow& window, WPARAM wparam, LPARAM lparam) {
    if (static_cast<LONG>(lparam) != UiaRootObjectId) return 0;
    auto provider = new (std::nothrow) Provider(window, AccessibleItem::Root, 0);
    if (!provider) return 0;
    const auto result = UiaReturnRawElementProvider(window->window.load(), wparam, lparam, provider);
    provider->Release();
    return result;
}
