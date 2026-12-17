#include "accessibility.h"

#include <algorithm>
#include <iterator>
#include <cmath>
#include <wrl/client.h>
#include <new>

namespace {
class Provider final : public IRawElementProviderFragmentRoot, public IRawElementProviderFragment,
                       public IRawElementProviderSimple,
                       public IInvokeProvider, public ITextProvider, public IScrollProvider {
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
        else if (iid == __uuidof(ITextProvider) && kind_ == AccessibleItem::Pane)
            *output = static_cast<ITextProvider*>(this);
        else if (iid == __uuidof(IScrollProvider) && kind_ == AccessibleItem::Pane)
            *output = static_cast<IScrollProvider*>(this);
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
        if (!result) return E_POINTER;
        *result = nullptr;
        if (pattern == UIA_TextPatternId && kind_ == AccessibleItem::Pane)
            return QueryInterface(__uuidof(ITextProvider), reinterpret_cast<void**>(result));
        if (pattern == UIA_ScrollPatternId && kind_ == AccessibleItem::Pane)
            return QueryInterface(__uuidof(IScrollProvider), reinterpret_cast<void**>(result));
        if (pattern == UIA_InvokePatternId && (kind_ == AccessibleItem::Tab || kind_ == AccessibleItem::Recovery))
            return QueryInterface(__uuidof(IInvokeProvider), reinterpret_cast<void**>(result));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID property, VARIANT* result) noexcept override {
        VariantInit(result);
        const auto snapshot = currentSnapshot();
        if (!snapshot) return UIA_E_ELEMENTNOTAVAILABLE;
        const auto item = find(*snapshot);
        if (item == snapshot->items.end()) return UIA_E_ELEMENTNOTAVAILABLE;
        switch (property) {
        case UIA_NamePropertyId:
            result->bstrVal = SysAllocString(item->name.c_str());
            if (!result->bstrVal) return E_OUTOFMEMORY;
            result->vt = VT_BSTR;
            break;
        case UIA_ItemStatusPropertyId:
            result->bstrVal = SysAllocString(item->status.c_str());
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
        const auto snapshot = currentSnapshot();
        if (!snapshot) return UIA_E_ELEMENTNOTAVAILABLE;
        const auto item = find(*snapshot);
        const auto end = snapshot->items.end();
        if (item == end) return UIA_E_ELEMENTNOTAVAILABLE;
        if (kind_ == AccessibleItem::Root) {
            if (snapshot->items.size() < 2) return S_OK;
            if (direction == NavigateDirection_FirstChild) return fragment(snapshot->items[1], result);
            if (direction == NavigateDirection_LastChild) return fragment(snapshot->items.back(), result);
        } else {
            if (direction == NavigateDirection_Parent) return fragment(snapshot->items.front(), result);
            if (direction == NavigateDirection_NextSibling && std::next(item) != end)
                return fragment(*std::next(item), result);
            if (direction == NavigateDirection_PreviousSibling && item != std::next(snapshot->items.begin()))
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
        const auto snapshot = currentSnapshot();
        if (!snapshot) return UIA_E_ELEMENTNOTAVAILABLE;
        const auto item = find(*snapshot);
        if (item == snapshot->items.end()) return UIA_E_ELEMENTNOTAVAILABLE;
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
        const auto snapshot = currentSnapshot();
        if (!snapshot) return UIA_E_ELEMENTNOTAVAILABLE;
        POINT point{static_cast<LONG>(x), static_cast<LONG>(y)};
        for (auto item = snapshot->items.rbegin(); item != snapshot->items.rend(); ++item)
            if (PtInRect(&item->screen, point)) return fragment(*item, result);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFocus(IRawElementProviderFragment** result) noexcept override {
        *result = nullptr;
        const auto snapshot = currentSnapshot();
        if (!snapshot) return UIA_E_ELEMENTNOTAVAILABLE;
        for (const auto& item : snapshot->items) if (item.focused) return fragment(item, result);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Invoke() noexcept override { return action(); }

    HRESULT STDMETHODCALLTYPE Scroll(ScrollAmount horizontal, ScrollAmount vertical) noexcept override {
        if (horizontal != ScrollAmount_NoAmount) return UIA_E_INVALIDOPERATION;
        switch (vertical) {
        case ScrollAmount_NoAmount: return S_OK;
        case ScrollAmount_LargeDecrement: return scrollAction(AccessibilityPageUp);
        case ScrollAmount_SmallDecrement: return scrollAction(AccessibilityLineUp);
        case ScrollAmount_LargeIncrement: return scrollAction(AccessibilityPageDown);
        case ScrollAmount_SmallIncrement: return scrollAction(AccessibilityLineDown);
        }
        return E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE SetScrollPercent(double horizontal, double vertical) noexcept override {
        if (horizontal != UIA_ScrollPatternNoScroll) return UIA_E_INVALIDOPERATION;
        if (vertical == UIA_ScrollPatternNoScroll) return S_OK;
        if (!std::isfinite(vertical) || vertical < 0 || vertical > 100) return E_INVALIDARG;
        return scrollAction(AccessibilitySetScroll +
                            static_cast<WPARAM>(std::lround(vertical * AccessibilityScrollScale / 100.)));
    }
    HRESULT STDMETHODCALLTYPE get_HorizontalScrollPercent(double* result) noexcept override {
        if (!result) return E_POINTER;
        *result = UIA_ScrollPatternNoScroll;
        return window_->window ? S_OK : UIA_E_ELEMENTNOTAVAILABLE;
    }
    HRESULT STDMETHODCALLTYPE get_HorizontalViewSize(double* result) noexcept override {
        if (!result) return E_POINTER;
        *result = 100.;
        return window_->window ? S_OK : UIA_E_ELEMENTNOTAVAILABLE;
    }
    HRESULT STDMETHODCALLTYPE get_HorizontallyScrollable(BOOL* result) noexcept override {
        if (!result) return E_POINTER;
        *result = FALSE;
        return window_->window ? S_OK : UIA_E_ELEMENTNOTAVAILABLE;
    }
    HRESULT STDMETHODCALLTYPE get_VerticalScrollPercent(double* result) noexcept override {
        return scrollProperty(&AccessibleItem::scrollPercent, result);
    }
    HRESULT STDMETHODCALLTYPE get_VerticalViewSize(double* result) noexcept override {
        return scrollProperty(&AccessibleItem::scrollViewSize, result);
    }
    HRESULT STDMETHODCALLTYPE get_VerticallyScrollable(BOOL* result) noexcept override {
        if (!result) return E_POINTER;
        double percent = UIA_ScrollPatternNoScroll;
        const auto status = get_VerticalScrollPercent(&percent);
        *result = percent != UIA_ScrollPatternNoScroll;
        return status;
    }

    HRESULT STDMETHODCALLTYPE get_DocumentRange(ITextRangeProvider** result) noexcept override {
        if (!result) return E_POINTER;
        *result = nullptr;
        const auto text = currentText();
        return text ? accessibleTextRange(window_, id_, text, 0, text->value.size(), result)
                    : UIA_E_ELEMENTNOTAVAILABLE;
    }
    HRESULT STDMETHODCALLTYPE GetVisibleRanges(SAFEARRAY** result) noexcept override {
        if (!result) return E_POINTER;
        *result = nullptr;
        Microsoft::WRL::ComPtr<ITextRangeProvider> range;
        const auto status = get_DocumentRange(range.GetAddressOf());
        return FAILED(status) ? status : arrayForRange(range.Get(), result);
    }
    HRESULT STDMETHODCALLTYPE GetSelection(SAFEARRAY** result) noexcept override {
        if (!result) return E_POINTER;
        *result = nullptr;
        const auto text = currentText();
        if (!text) return UIA_E_ELEMENTNOTAVAILABLE;
        if (text->selection.empty() && !text->caret) return S_OK;
        const auto count = text->selection.empty() ? 1 : static_cast<LONG>(text->selection.size());
        auto array = SafeArrayCreateVector(VT_UNKNOWN, 0, count);
        if (!array) return E_OUTOFMEMORY;
        const auto caret = text->caret.value_or(0);
        for (LONG index = 0; index < count; ++index) {
            const auto [start, end] = text->selection.empty() ? std::pair{caret, caret} : text->selection[index];
            Microsoft::WRL::ComPtr<ITextRangeProvider> provider;
            auto status = accessibleTextRange(window_, id_, text, start, end, provider.GetAddressOf());
            if (SUCCEEDED(status)) status = SafeArrayPutElement(array, &index, static_cast<IUnknown*>(provider.Get()));
            if (FAILED(status)) {
                SafeArrayDestroy(array);
                return status;
            }
        }
        *result = array;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_SupportedTextSelection(SupportedTextSelection* result) noexcept override {
        if (!result) return E_POINTER;
        *result = SupportedTextSelection_Multiple;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE RangeFromChild(IRawElementProviderSimple*, ITextRangeProvider** result) noexcept override {
        if (!result) return E_POINTER;
        *result = nullptr;
        return E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE RangeFromPoint(UiaPoint point, ITextRangeProvider** result) noexcept override {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (!std::isfinite(point.x) || !std::isfinite(point.y)) return E_INVALIDARG;
        const auto text = currentText();
        if (!text) return UIA_E_ELEMENTNOTAVAILABLE;
        size_t offset = 0;
        if (!text->rows.empty()) {
            const auto row = static_cast<size_t>(std::clamp((point.y - text->origin.y) / text->cellHeight,
                                                            0.0, double(text->rows.size() - 1)));
            const auto& columns = text->rows[row].columns;
            const auto column = static_cast<size_t>(std::clamp((point.x - text->origin.x) / text->cellWidth,
                                                               0.0, double(columns.size() - 1)));
            offset = columns[column];
        }
        return accessibleTextRange(window_, id_, text, offset, offset, result);
    }

private:
    static HRESULT arrayForRange(ITextRangeProvider* range, SAFEARRAY** result) noexcept {
        auto array = SafeArrayCreateVector(VT_UNKNOWN, 0, range ? 1 : 0);
        if (!array) return E_OUTOFMEMORY;
        if (range) {
            LONG index = 0;
            const auto status = SafeArrayPutElement(array, &index, static_cast<IUnknown*>(range));
            if (FAILED(status)) {
                SafeArrayDestroy(array);
                return status;
            }
        }
        *result = array;
        return S_OK;
    }
    std::shared_ptr<const AccessibilitySnapshot> currentSnapshot() const noexcept {
        auto snapshot = window_->snapshot.load();
        if (!window_->window) return {};
        return snapshot;
    }
    std::shared_ptr<const AccessibleText> currentText() const noexcept {
        const auto snapshot = currentSnapshot();
        if (!snapshot) return {};
        const auto item = find(*snapshot);
        return item == snapshot->items.end() ? nullptr : item->text;
    }
    std::vector<AccessibleItem>::const_iterator find(const AccessibilitySnapshot& snapshot) const noexcept {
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
    HRESULT scrollProperty(double AccessibleItem::*property, double* result) const noexcept {
        if (!result) return E_POINTER;
        *result = 0.;
        const auto snapshot = currentSnapshot();
        if (!snapshot) return UIA_E_ELEMENTNOTAVAILABLE;
        const auto item = find(*snapshot);
        if (item == snapshot->items.end()) return UIA_E_ELEMENTNOTAVAILABLE;
        *result = (*item).*property;
        return S_OK;
    }
    HRESULT scrollAction(WPARAM action) const noexcept {
        double percent = UIA_ScrollPatternNoScroll;
        const auto status = scrollProperty(&AccessibleItem::scrollPercent, &percent);
        if (FAILED(status)) return status;
        if (percent == UIA_ScrollPatternNoScroll) return UIA_E_INVALIDOPERATION;
        const auto window = window_->window.load();
        return window && PostMessageW(window, AccessibilityScroll, action, id_) ? S_OK : UIA_E_ELEMENTNOTAVAILABLE;
    }
    AccessibleWindow window_;
    AccessibleItem::Kind kind_;
    UINT_PTR id_;
    std::atomic<ULONG> references_{1};
};
}

bool AccessibleText::sameLayout(const AccessibleText& other) const {
    return EqualRect(&viewport, &other.viewport) && origin.x == other.origin.x && origin.y == other.origin.y &&
           cellWidth == other.cellWidth && cellHeight == other.cellHeight && rows == other.rows;
}

HRESULT accessiblePaneProvider(const AccessibleWindow& window, UINT_PTR id,
                               IRawElementProviderSimple** result) noexcept {
    if (!result) return E_POINTER;
    *result = nullptr;
    if (!window->window) return UIA_E_ELEMENTNOTAVAILABLE;
    *result = new (std::nothrow) Provider(window, AccessibleItem::Pane, id);
    return *result ? S_OK : E_OUTOFMEMORY;
}

void publishAccessibility(AccessibleWindow window, std::shared_ptr<AccessibilitySnapshot> snapshot) {
    const auto previous = window->snapshot.load();
    struct Change { UINT_PTR id; bool text; bool selection; bool focus; };
    std::vector<Change> changes;
    const bool listening = UiaClientsAreListening();
    for (auto& item : snapshot->items) {
        if (item.kind != AccessibleItem::Pane) continue;
        const AccessibleItem* old = nullptr;
        if (previous) {
            const auto match = std::find_if(previous->items.begin(), previous->items.end(),
                [&](const auto& candidate) { return candidate.kind == item.kind && candidate.id == item.id; });
            if (match != previous->items.end()) old = &*match;
        }
        const auto oldText = old ? old->text : nullptr;
        const auto text = item.text;
        const bool changed = text && (!oldText || text->value != oldText->value);
        const bool selection = text && (oldText ? text->selection != oldText->selection || text->caret != oldText->caret
                                                : !text->selection.empty() || text->caret.has_value());
        if (oldText && text && !changed && !selection && text->sameLayout(*oldText)) item.text = oldText;
        const bool focused = item.focused && (!old || !old->focused);
        if (listening && (changed || selection || focused)) changes.push_back({item.id, changed, selection, focused});
    }
    window->snapshot = snapshot;
    for (const auto& change : changes) {
        Microsoft::WRL::ComPtr<IRawElementProviderSimple> provider;
        if (FAILED(accessiblePaneProvider(window, change.id, provider.GetAddressOf()))) continue;
        if (change.focus) UiaRaiseAutomationEvent(provider.Get(), UIA_AutomationFocusChangedEventId);
        if (change.text) UiaRaiseAutomationEvent(provider.Get(), UIA_Text_TextChangedEventId);
        if (change.selection) UiaRaiseAutomationEvent(provider.Get(), UIA_Text_TextSelectionChangedEventId);
    }
    if (!listening || !previous) return;
    for (const auto& item : snapshot->items) {
        if (item.kind != AccessibleItem::Tab) continue;
        const auto old = std::find_if(previous->items.begin(), previous->items.end(),
            [&](const auto& candidate) { return candidate.kind == item.kind && candidate.id == item.id; });
        if (old == previous->items.end() || old->status == item.status) continue;
        Microsoft::WRL::ComPtr<IRawElementProviderSimple> provider;
        provider.Attach(new (std::nothrow) Provider(window, item.kind, item.id));
        if (!provider) continue;
        VARIANT before{}, after{};
        before.vt = after.vt = VT_BSTR;
        before.bstrVal = SysAllocString(old->status.c_str());
        after.bstrVal = SysAllocString(item.status.c_str());
        if (before.bstrVal && after.bstrVal)
            UiaRaiseAutomationPropertyChangedEvent(provider.Get(), UIA_ItemStatusPropertyId, before, after);
        VariantClear(&before);
        VariantClear(&after);
    }
}

LRESULT accessibleWindowObject(const AccessibleWindow& window, WPARAM wparam, LPARAM lparam) {
    if (static_cast<LONG>(lparam) != UiaRootObjectId) return 0;
    auto provider = new (std::nothrow) Provider(window, AccessibleItem::Root, 0);
    if (!provider) return 0;
    const auto result = UiaReturnRawElementProvider(window->window.load(), wparam, lparam, provider);
    provider->Release();
    return result;
}
