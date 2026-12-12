#pragma once

#include <windows.h>
#include <ole2.h>
#include <uiautomation.h>
#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <vector>

inline constexpr UINT AccessibilityInvoke = WM_APP + 3;
inline constexpr UINT AccessibilityScroll = WM_APP + 4;
enum AccessibleScrollAction : WPARAM {
    AccessibilityLineUp, AccessibilityLineDown, AccessibilityPageUp, AccessibilityPageDown, AccessibilitySetScroll,
};
inline constexpr WPARAM AccessibilityScrollScale = 1000000;

struct AccessibleText {
    struct Row {
        size_t start = 0;
        std::vector<size_t> columns;
        bool operator==(const Row&) const = default;
    };
    std::wstring value;
    std::vector<Row> rows;
    std::optional<std::pair<size_t, size_t>> selection;
    std::optional<size_t> caret;
    RECT viewport{};
    POINT origin{};
    int cellWidth = 1, cellHeight = 1;

    bool sameLayout(const AccessibleText& other) const;
};

struct AccessibleItem {
    enum Kind { Root, Tab, Pane, Recovery };
    Kind kind = Root;
    UINT_PTR id = 0;
    std::wstring name;
    RECT screen{};
    bool focused = false;
    bool selected = false;
    std::shared_ptr<const AccessibleText> text;
    std::wstring status;
    double scrollPercent = UIA_ScrollPatternNoScroll, scrollViewSize = 100.;
};

struct AccessibilitySnapshot {
    std::vector<AccessibleItem> items;
};

struct AccessibleState {
    std::atomic<HWND> window{nullptr};
    std::atomic<std::shared_ptr<const AccessibilitySnapshot>> snapshot;
};
using AccessibleWindow = std::shared_ptr<AccessibleState>;
void publishAccessibility(AccessibleWindow window, std::shared_ptr<AccessibilitySnapshot> snapshot);
HRESULT accessibleTextRange(const AccessibleWindow& window, UINT_PTR id,
                            const std::shared_ptr<const AccessibleText>& text, size_t start, size_t end,
                            ITextRangeProvider** result) noexcept;
HRESULT accessiblePaneProvider(const AccessibleWindow& window, UINT_PTR id,
                               IRawElementProviderSimple** result) noexcept;
LRESULT accessibleWindowObject(const AccessibleWindow& window, WPARAM wparam, LPARAM lparam);
