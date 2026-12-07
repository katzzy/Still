#include "accessibility.h"

#include <algorithm>
#include <new>
#include <string_view>
#include <wrl/client.h>

namespace {
using Microsoft::WRL::ComPtr;

class __declspec(uuid("f587d2a4-9089-4b5b-92ef-7506718e3c55")) TextRange final : public ITextRangeProvider {
public:
    TextRange(const AccessibleWindow& window, UINT_PTR id, const std::shared_ptr<const AccessibleText>& text,
              size_t start, size_t end) : window_(window), id_(id), text_(text), start_(start), end_(end) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) noexcept override {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (iid != IID_IUnknown && iid != __uuidof(ITextRangeProvider) && iid != __uuidof(TextRange))
            return E_NOINTERFACE;
        *result = static_cast<ITextRangeProvider*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() noexcept override {
        const auto remaining = --references_;
        if (!remaining) delete this;
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE Clone(ITextRangeProvider** result) noexcept override {
        return make(start_, end_, result);
    }
    HRESULT STDMETHODCALLTYPE Compare(ITextRangeProvider* range, BOOL* result) noexcept override {
        if (!result) return E_POINTER;
        ComPtr<ITextRangeProvider> keepAlive;
        const auto* other = peer(range, keepAlive);
        *result = other && start_ == other->start_ && end_ == other->end_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CompareEndpoints(TextPatternRangeEndpoint endpoint, ITextRangeProvider* range,
                                                TextPatternRangeEndpoint otherEndpoint, int* result) noexcept override {
        if (!result) return E_POINTER;
        ComPtr<ITextRangeProvider> keepAlive;
        const auto* other = peer(range, keepAlive);
        if (!other) return E_INVALIDARG;
        *result = static_cast<int>(offset(endpoint)) - static_cast<int>(other->offset(otherEndpoint));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE ExpandToEnclosingUnit(TextUnit unit) noexcept override {
        const auto bounds = enclosing(unit, start_);
        start_ = bounds.first;
        end_ = bounds.second;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE FindAttribute(TEXTATTRIBUTEID attribute, VARIANT value, BOOL,
                                            ITextRangeProvider** result) noexcept override {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (value.vt == VT_BOOL && ((attribute == UIA_IsReadOnlyAttributeId && value.boolVal == VARIANT_TRUE) ||
                                    (attribute == UIA_IsHiddenAttributeId && value.boolVal == VARIANT_FALSE)))
            return Clone(result);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE FindText(BSTR text, BOOL backward, BOOL ignoreCase,
                                       ITextRangeProvider** result) noexcept override {
        if (!result) return E_POINTER;
        *result = nullptr;
        const std::wstring_view needle(text ? text : L"", SysStringLen(text));
        if (needle.empty() || needle.size() > end_ - start_) return S_OK;
        const auto haystack = std::wstring_view(text_->value).substr(start_, end_ - start_);
        if (!ignoreCase) {
            const auto match = backward ? haystack.rfind(needle) : haystack.find(needle);
            if (match != haystack.npos) return make(start_ + match, start_ + match + needle.size(), result);
        } else {
            int length = 0;
            const auto match = FindNLSStringEx(LOCALE_NAME_INVARIANT,
                (backward ? FIND_FROMEND : FIND_FROMSTART) | NORM_IGNORECASE, haystack.data(),
                static_cast<int>(haystack.size()), needle.data(), static_cast<int>(needle.size()),
                &length, nullptr, nullptr, 0);
            if (match >= 0) return make(start_ + match, start_ + match + length, result);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetAttributeValue(TEXTATTRIBUTEID attribute, VARIANT* result) noexcept override {
        if (!result) return E_POINTER;
        VariantInit(result);
        if (attribute == UIA_IsReadOnlyAttributeId || attribute == UIA_IsHiddenAttributeId) {
            result->vt = VT_BOOL;
            result->boolVal = attribute == UIA_IsReadOnlyAttributeId ? VARIANT_TRUE : VARIANT_FALSE;
            return S_OK;
        }
        const auto status = UiaGetReservedNotSupportedValue(&result->punkVal);
        if (SUCCEEDED(status)) result->vt = VT_UNKNOWN;
        return status;
    }
    HRESULT STDMETHODCALLTYPE GetBoundingRectangles(SAFEARRAY** result) noexcept override try {
        if (!result) return E_POINTER;
        *result = nullptr;
        std::vector<double> values;
        for (size_t y = 0; y < text_->rows.size(); ++y) {
            const auto& columns = text_->rows[y].columns;
            const auto firstOffset = std::max(start_, columns.front());
            const auto lastOffset = std::min(end_, columns.back());
            if (firstOffset >= lastOffset) continue;
            auto first = std::upper_bound(columns.begin(), columns.end(), firstOffset) - 1;
            while (first != columns.begin() && *first == *(first - 1)) --first;
            const auto last = std::lower_bound(columns.begin(), columns.end(), lastOffset);
            const LONG x1 = text_->origin.x + static_cast<LONG>(first - columns.begin()) * text_->cellWidth;
            const LONG x2 = text_->origin.x + static_cast<LONG>(last - columns.begin()) * text_->cellWidth;
            const LONG y1 = text_->origin.y + static_cast<LONG>(y) * text_->cellHeight;
            const LONG y2 = std::min(y1 + text_->cellHeight, text_->viewport.bottom);
            values.insert(values.end(), {double(x1), double(y1),
                double(std::min(x2, text_->viewport.right) - x1), double(y2 - y1)});
        }
        auto array = SafeArrayCreateVector(VT_R8, 0, static_cast<ULONG>(values.size()));
        if (!array) return E_OUTOFMEMORY;
        for (LONG index = 0; index < static_cast<LONG>(values.size()); ++index) {
            const auto status = SafeArrayPutElement(array, &index, &values[index]);
            if (FAILED(status)) {
                SafeArrayDestroy(array);
                return status;
            }
        }
        *result = array;
        return S_OK;
    } catch (...) { return E_OUTOFMEMORY; }
    HRESULT STDMETHODCALLTYPE GetEnclosingElement(IRawElementProviderSimple** result) noexcept override {
        return accessiblePaneProvider(window_, id_, result);
    }
    HRESULT STDMETHODCALLTYPE GetText(int maxLength, BSTR* result) noexcept override {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (maxLength < -1) return E_INVALIDARG;
        auto count = maxLength < 0 ? end_ - start_ : std::min(end_ - start_, static_cast<size_t>(maxLength));
        if (count && count < end_ - start_ && IS_SURROGATE_PAIR(text_->value[start_ + count - 1],
                                                               text_->value[start_ + count]))
            --count;
        *result = SysAllocStringLen(text_->value.data() + start_, static_cast<UINT>(count));
        return *result ? S_OK : E_OUTOFMEMORY;
    }

    HRESULT STDMETHODCALLTYPE Move(TextUnit unit, int count, int* moved) noexcept override {
        if (!moved) return E_POINTER;
        *moved = 0;
        if (!count) return S_OK;
        const bool nonempty = start_ != end_;
        auto position = nonempty ? enclosing(unit, start_).first : start_;
        *moved = moveOffset(unit, count, position, nonempty ? lastUnitStart(unit) : text_->value.size());
        start_ = position;
        end_ = nonempty ? enclosing(unit, position).second : position;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE MoveEndpointByUnit(TextPatternRangeEndpoint endpoint, TextUnit unit,
                                                int count, int* moved) noexcept override {
        if (!moved) return E_POINTER;
        auto position = offset(endpoint);
        *moved = moveOffset(unit, count, position, text_->value.size());
        setOffset(endpoint, position);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE MoveEndpointByRange(TextPatternRangeEndpoint endpoint, ITextRangeProvider* range,
                                                 TextPatternRangeEndpoint otherEndpoint) noexcept override {
        ComPtr<ITextRangeProvider> keepAlive;
        const auto* other = peer(range, keepAlive);
        if (!other) return E_INVALIDARG;
        setOffset(endpoint, other->offset(otherEndpoint));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Select() noexcept override { return UIA_E_NOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE AddToSelection() noexcept override { return UIA_E_NOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE RemoveFromSelection() noexcept override { return UIA_E_NOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE ScrollIntoView(BOOL) noexcept override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetChildren(SAFEARRAY** result) noexcept override {
        if (!result) return E_POINTER;
        *result = SafeArrayCreateVector(VT_UNKNOWN, 0, 0);
        return *result ? S_OK : E_OUTOFMEMORY;
    }

private:
    const TextRange* peer(ITextRangeProvider* range, ComPtr<ITextRangeProvider>& keepAlive) const noexcept {
        if (!range || FAILED(range->QueryInterface(__uuidof(TextRange),
                                                   reinterpret_cast<void**>(keepAlive.GetAddressOf())))) return nullptr;
        const auto* other = static_cast<const TextRange*>(keepAlive.Get());
        return other->window_ == window_ && other->id_ == id_ && other->text_ == text_ ? other : nullptr;
    }

    HRESULT make(size_t start, size_t end, ITextRangeProvider** result) const noexcept {
        return accessibleTextRange(window_, id_, text_, start, end, result);
    }
    size_t offset(TextPatternRangeEndpoint endpoint) const noexcept {
        return endpoint == TextPatternRangeEndpoint_Start ? start_ : end_;
    }
    void setOffset(TextPatternRangeEndpoint endpoint, size_t value) noexcept {
        if (endpoint == TextPatternRangeEndpoint_Start) {
            start_ = value;
            end_ = std::max(start_, end_);
        } else {
            end_ = value;
            start_ = std::min(start_, end_);
        }
    }
    std::pair<size_t, size_t> enclosing(TextUnit unit, size_t position) const noexcept {
        const auto& value = text_->value;
        if (position >= value.size()) return {value.size(), value.size()};
        if (unit == TextUnit_Character) {
            if (position && (IS_SURROGATE_PAIR(value[position - 1], value[position]) ||
                             (value[position - 1] == L'\r' && value[position] == L'\n'))) --position;
            const bool pair = position + 1 < value.size() &&
                (IS_SURROGATE_PAIR(value[position], value[position + 1]) ||
                 (value[position] == L'\r' && value[position + 1] == L'\n'));
            return {position, position + 1 + pair};
        }
        if (unit <= TextUnit_Line && !text_->rows.empty()) {
            const auto next = std::upper_bound(text_->rows.begin(), text_->rows.end(), position,
                [](size_t offset, const AccessibleText::Row& row) { return offset < row.start; });
            return {std::prev(next)->start, next == text_->rows.end() ? value.size() : next->start};
        }
        return {0, value.size()};
    }
    size_t lastUnitStart(TextUnit unit) const noexcept {
        return text_->value.empty() ? 0 : enclosing(unit, text_->value.size() - 1).first;
    }
    int moveOffset(TextUnit unit, int count, size_t& position, size_t limit) const noexcept {
        int moved = 0;
        while (moved != count) {
            const auto next = count > 0 ? std::min(enclosing(unit, position).second, limit)
                                        : position ? enclosing(unit, position - 1).first : 0;
            if (next == position) break;
            position = next;
            moved += count > 0 ? 1 : -1;
        }
        return moved;
    }

    AccessibleWindow window_;
    UINT_PTR id_;
    std::shared_ptr<const AccessibleText> text_;
    size_t start_, end_;
    std::atomic<ULONG> references_{1};
};
}

HRESULT accessibleTextRange(const AccessibleWindow& window, UINT_PTR id,
                            const std::shared_ptr<const AccessibleText>& text, size_t start, size_t end,
                            ITextRangeProvider** result) noexcept {
    if (!result) return E_POINTER;
    *result = nullptr;
    if (!text || !window->window) return UIA_E_ELEMENTNOTAVAILABLE;
    *result = new (std::nothrow) TextRange(window, id, text, start, end);
    return *result ? S_OK : E_OUTOFMEMORY;
}

