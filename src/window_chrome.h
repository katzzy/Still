#pragma once

#include "theme.h"
#include <windows.h>

namespace still {
COLORREF winColor(uint32_t color);
bool highContrastEnabled();
class DialogChrome {
public:
    void attach(HWND dialog, const ThemeColors& theme, bool highContrast);
    void update(const ThemeColors& theme, bool highContrast);
    int height() const;
private:
    void arrange();
    void paint(HWND control, HDC dc);
    static LRESULT CALLBACK dispatch(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                                     UINT_PTR id, DWORD_PTR data);
    static LRESULT CALLBACK controlProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                                        UINT_PTR id, DWORD_PTR data);
    HWND dialog_{}, caption_{}, maximize_{}, close_{};
    ChromePalette palette_;
    bool active_ = false, maximized_ = false;
};

inline constexpr UINT ThemeChanged = WM_APP + 41;
inline constexpr wchar_t ThemeListener[] = L"Still.ThemeListener";
inline constexpr UINT EditMenuChosen = WM_APP + 42;
void styleChromeEdit(HWND edit, const ChromePalette& palette);
void styleChromeButton(HWND button);
void trackChromeHover(HWND control);
void styleChromeLabel(HWND label);
enum class ScrollControl { Edit, Menu, Dropdown };
void styleChromeScroll(HWND control, const ChromePalette& palette, ScrollControl kind = ScrollControl::Edit);
void setDialogIcon(HWND dialog);
void styleWindowFrame(HWND window, const ChromePalette& palette);
void paintWindowFrame(HWND window, const ChromePalette& palette);
int frameHitTest(HWND window, POINT point);
void drawDialogButton(const DRAWITEMSTRUCT& button, const ChromePalette& palette, bool primary);
bool chromeButtonHovered(HWND button);
void drawChromeButton(const DRAWITEMSTRUCT& button, COLORREF surface, COLORREF fill, COLORREF edge, COLORREF ink);
}
