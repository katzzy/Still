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
    settings_schema::Page page = settings_schema::Page::General;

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
