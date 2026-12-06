#pragma once

#include <windows.h>
#include <ole2.h>
#include <uiautomation.h>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

inline constexpr UINT AccessibilityQuery = WM_APP + 2;
inline constexpr UINT AccessibilityInvoke = WM_APP + 3;

struct AccessibleItem {
    enum Kind { Root, Tab, Pane, Recovery };
    Kind kind = Root;
    UINT_PTR id = 0;
    std::wstring name;
    RECT screen{};
    bool focused = false;
    bool selected = false;
};

struct AccessibilitySnapshot {
    std::vector<AccessibleItem> items;
};

struct AccessibleState {
    std::atomic<HWND> window{nullptr};
    std::mutex mutex;
    UINT_PTR next = 0;
    std::unordered_map<UINT_PTR, AccessibilitySnapshot*> requests;
};
using AccessibleWindow = std::shared_ptr<AccessibleState>;
LRESULT accessibleWindowObject(const AccessibleWindow& window, WPARAM wparam, LPARAM lparam);
