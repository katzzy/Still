#pragma once

#include "theme.h"
#include <initializer_list>
#include <windows.h>

namespace still {
COLORREF winColor(uint32_t color);
bool highContrastEnabled();
bool chromeAnimationsEnabled(const ChromePalette& palette);
struct ChildBounds {
    HWND window;
    int x, y, width, height;
};
void arrangeChildren(std::initializer_list<ChildBounds> children);
// Reuse a top-down 32-bit surface during drag, scroll and selection tracking.
class ChromeBuffer {
public:
    ChromeBuffer() = default;
    ChromeBuffer(const ChromeBuffer&) = delete;
    ChromeBuffer& operator=(const ChromeBuffer&) = delete;
    ~ChromeBuffer();
    HDC prepare(HDC target, int width, int height);
    uint32_t* pixels() const { return pixels_; }
private:
    HDC dc_{};
    HBITMAP bitmap_{};
    uint32_t* pixels_{};
    int width_ = 0, height_ = 0;
};
enum class FrameMaterial { Solid, Mica, MicaAlt };

class DialogChrome {
public:
    void attach(HWND dialog, const ThemeColors& theme, bool highContrast, FrameMaterial material = FrameMaterial::Solid);
    void update(const ThemeColors& theme, bool highContrast);
    int height() const;
private:
    void arrange();
    void applyFrame();
    ChromeBuffer captionBuffer_;
    FrameMaterial material_ = FrameMaterial::Solid;
    bool backdrop_ = false;
    void paint(HWND control, HDC dc);
    static LRESULT CALLBACK dispatch(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                                     UINT_PTR id, DWORD_PTR data);
    static LRESULT CALLBACK controlProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                                        UINT_PTR id, DWORD_PTR data);
    HWND dialog_{}, caption_{}, maximize_{}, close_{};
    ChromePalette palette_;
    bool active_ = false, maximized_ = false, maximizeHot_ = false;
};

inline constexpr UINT ThemeChanged = WM_APP + 41;
inline constexpr wchar_t ThemeListener[] = L"Still.ThemeListener";
inline constexpr UINT EditMenuChosen = WM_APP + 42;
void styleChromeEdit(HWND edit, const ChromePalette& palette);
void styleChromeCheckbox(HWND box, const ChromePalette& palette);
void styleChromeButton(HWND button);
void trackChromeHover(HWND control);
void styleChromeLabel(HWND label);
enum class ScrollControl { Edit, Menu, Dropdown };
void styleChromeScroll(HWND control, const ChromePalette& palette, ScrollControl kind = ScrollControl::Edit);
void setDialogIcon(HWND dialog);
bool styleWindowFrame(HWND window, const ChromePalette& palette, FrameMaterial material);
void paintWindowFrame(HWND window, const ChromePalette& palette);
void adjustChromeClient(HWND window, WPARAM wparam, LPARAM lparam);
int chromeHitTest(HWND window, POINT point, int height, int target);
void drawDialogButton(const DRAWITEMSTRUCT& button, const ChromePalette& palette, bool primary);
bool chromeButtonHovered(HWND button);
void drawChromeButton(const DRAWITEMSTRUCT& button, COLORREF surface, COLORREF fill, COLORREF edge, COLORREF ink);
}
