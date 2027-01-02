#pragma once

#include "settings_schema.h"
#include <commctrl.h>
#include <windowsx.h>

namespace still {
struct Control {
    HWND window;
    RECT position;
};

struct SettingsPageHost {
    std::vector<Control> fixed, pageControls;
    std::vector<HWND> fields;
    std::vector<std::wstring> initial;
    std::span<const settings_schema::Field> specs;
    WPARAM generation = 1;

    void clear(size_t keep = 0) {
        ++generation;
        while (pageControls.size() > keep) {
            DestroyWindow(pageControls.back().window);
            pageControls.pop_back();
        }
        fields.clear();
        initial.clear();
        specs = {};
    }

    bool current(HWND dialog, HWND sender, WPARAM ticket) const {
        return ticket == generation && sender && GetParent(sender) == dialog &&
               GetDlgItem(dialog, GetDlgCtrlID(sender)) == sender;
    }
};

struct SettingsNavigation {
    HWND list = nullptr;
    int hotPage = LB_ERR;
    std::array<bool, std::size(settings_schema::pages)> changed{};
    settings_schema::Page page = settings_schema::Page::General;

    using Page = settings_schema::Page;
    HWND search = nullptr, empty = nullptr;

    static bool matches(const wchar_t* value, const std::wstring& query) {
        if (query.empty()) return true;
        std::wstring text(value);
        std::erase(text, L'&');
        return FindStringOrdinal(FIND_FROMSTART, text.c_str(), -1, query.c_str(), -1, TRUE) >= 0;
    }

    static int matchingField(Page candidate, const std::wstring& query) {
        const auto fields = settings_schema::pageFields(candidate);
        for (size_t i = 0; i < fields.size(); ++i)
            if (matches(fields[i].label, query) || matches(fields[i].key, query)) return static_cast<int>(i);
        return -1;
    }

    void filter(const std::wstring& query) {
        using namespace settings_schema;
        static constexpr const wchar_t* terms[] = {
            L"shell launch", L"theme colors colour ANSI preset export", L"Git Bash permissions copy",
            L"history", L"font profile typography", L"shortcuts actions record disable",
            L"tabs notifications", L"permissions", L"config file config.toml import legacy INI reload defaults", L"version updates"
        };
        static_assert(std::size(terms) == std::size(pages));
        hotPage = LB_ERR;
        SendMessageW(list, LB_RESETCONTENT, 0, 0);
        for (size_t i = 0; i < std::size(pages); ++i) {
            const auto candidate = static_cast<Page>(i);
            if (!matches(pages[i], query) && !matches(terms[i], query) && matchingField(candidate, query) < 0 &&
                !(candidate == Page::Appearance && std::ranges::any_of(ThemeColorFields, [&](const auto& field) {
                    return matches(field.label, query) || matches(field.key, query);
                }))) continue;
            const auto row = SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(pages[i]));
            if (row < 0) continue;
            SendMessageW(list, LB_SETITEMDATA, row, i);
            if (candidate == page) SendMessageW(list, LB_SETCURSEL, row, 0);
        }
        const bool found = SendMessageW(list, LB_GETCOUNT, 0, 0) > 0;
        ShowWindow(empty, found ? SW_HIDE : SW_SHOWNA);
        ShowWindow(list, found ? SW_SHOWNA : SW_HIDE);
    }

    void select(Page target) const {
        const auto count = SendMessageW(list, LB_GETCOUNT, 0, 0);
        for (int i = 0; i < count; ++i) {
            if (SendMessageW(list, LB_GETITEMDATA, i, 0) == static_cast<LRESULT>(target)) {
                SendMessageW(list, LB_SETCURSEL, i, 0);
                return;
            }
        }
        SendMessageW(list, LB_SETCURSEL, static_cast<WPARAM>(-1), 0);
    }

    void attach(HWND control) {
        list = control;
        SetWindowSubclass(list, navigationProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
    }

    static LRESULT CALLBACK navigationProcedure(HWND list, UINT message, WPARAM wparam, LPARAM lparam,
                                                 UINT_PTR id, DWORD_PTR data) {
        auto& settings = *reinterpret_cast<SettingsNavigation*>(data);
        if (message == WM_MOUSEMOVE || message == WM_MOUSELEAVE) {
            int next = LB_ERR;
            if (message == WM_MOUSEMOVE) {
                const auto hit = SendMessageW(list, LB_ITEMFROMPOINT, 0, lparam);
                RECT row{};
                if (!HIWORD(hit) && SendMessageW(list, LB_GETITEMRECT, LOWORD(hit), reinterpret_cast<LPARAM>(&row)) != LB_ERR &&
                    PtInRect(&row, {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)})) next = LOWORD(hit);
            }
            if (next != settings.hotPage) {
                if (settings.hotPage == LB_ERR) {
                    TRACKMOUSEEVENT leave{sizeof(leave), TME_LEAVE, list, 0};
                    TrackMouseEvent(&leave);
                }
                for (int index : {settings.hotPage, next}) {
                    RECT row{};
                    if (index != LB_ERR && SendMessageW(list, LB_GETITEMRECT, index, reinterpret_cast<LPARAM>(&row)) != LB_ERR)
                        InvalidateRect(list, &row, FALSE);
                }
                settings.hotPage = next;
            }
        }
        if (message == WM_NCDESTROY) RemoveWindowSubclass(list, navigationProcedure, id);
        return DefSubclassProc(list, message, wparam, lparam);
    }
};
}
