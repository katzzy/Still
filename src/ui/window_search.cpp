#include "window.h"

#include <algorithm>
#include <utility>

namespace still {
void SearchBar::setFont(int height) {
    LOGFONTW description{};
    description.lfHeight = -height;
    description.lfWeight = FW_NORMAL;
    wcscpy_s(description.lfFaceName, ChromeMetrics::textFace);
    const auto font = CreateFontIndirectW(&description);
    if (!font) return;
    for (auto child : {searchInput_, searchNext_, searchClose_})
        SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    if (searchFont_) DeleteObject(searchFont_);
    searchFont_ = font;
}

bool SearchBar::show(HWND owner, bool show, int height, const ChromePalette& palette) {
    if (show && !searchInput_) {
        searchInput_ = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL,
            0, 0, 0, 0, owner, reinterpret_cast<HMENU>(SearchInput), instance, nullptr);
        searchNext_ = CreateWindowExW(0, L"BUTTON", L"Find", WS_CHILD | BS_OWNERDRAW,
            0, 0, 0, 0, owner, reinterpret_cast<HMENU>(SearchNext), instance, nullptr);
        searchClose_ = CreateWindowExW(0, L"BUTTON", L"Close", WS_CHILD | BS_OWNERDRAW,
            0, 0, 0, 0, owner, reinterpret_cast<HMENU>(SearchClose), instance, nullptr);
        if (!searchInput_ || !searchNext_ || !searchClose_) {
            for (auto* child : {&searchInput_, &searchNext_, &searchClose_})
                if (*child) DestroyWindow(std::exchange(*child, nullptr));
            return false;
        }
        setFont(height);
        styleChromeEdit(searchInput_, palette);
        styleChromeButton(searchNext_);
        styleChromeButton(searchClose_);
        SendMessageW(searchInput_, EM_SETLIMITTEXT, 2048, 0);
    }
    for (auto child : {searchInput_, searchNext_, searchClose_}) if (child) ShowWindow(child, show ? SW_SHOW : SW_HIDE);
    if (show) {
        SetFocus(searchInput_);
        SendMessageW(searchInput_, EM_SETSEL, 0, -1);
    }
    return true;
}

std::wstring SearchBar::query() const {
    std::wstring query(static_cast<size_t>(GetWindowTextLengthW(searchInput_)) + 1, L'\0');
    query.resize(GetWindowTextW(searchInput_, query.data(), static_cast<int>(query.size())));
    return query;
}

std::optional<std::wstring> SearchBar::start(HWND owner, Terminal& session, bool reverse) {
    KillTimer(owner, SearchTimer);
    pendingSession_ = 0;
    auto result = session.find(query(), reverse);
    if (!result) {
        if (!SetTimer(owner, SearchTimer, 10, nullptr)) return L"Press Enter to retry";
        pendingSession_ = session.id();
    }
    return result;
}

std::optional<std::wstring> SearchBar::advance(HWND owner, Terminal& session) {
    if (!pendingSession_ || pendingSession_ != session.id()) return std::nullopt;
    auto result = session.advanceSearch();
    if (result) {
        KillTimer(owner, SearchTimer);
        pendingSession_ = 0;
    }
    return result;
}

void SearchBar::cancel(HWND owner, Terminal* session) {
    KillTimer(owner, SearchTimer);
    pendingSession_ = 0;
    if (session) session->clearSearch();
    searchStatus_.clear();
}

SearchBar::Change SearchBar::apply(Action action, HWND owner, Terminal* session, POINT* copyCell,
                                   int height, const ChromePalette& palette) {
    if (action == Action::Show || action == Action::Hide) {
        if (!show(owner, action == Action::Show, height, palette)) return Change::None;
        if (action == Action::Hide) {
            cancel(owner, session);
            SetFocus(owner);
        }
        return Change::Layout;
    }
    if (action == Action::Reset) {
        cancel(owner, session);
        return Change::None;
    }
    if (!visible() || !session) {
        if (action == Action::Advance) cancel(owner, session);
        return Change::None;
    }
    auto result = action == Action::Advance ? advance(owner, *session)
                                            : start(owner, *session, action == Action::Previous);
    if (!result && action == Action::Advance) return Change::None;
    if (result && copyCell) {
        const auto& rows = session->frame().rows;
        for (size_t y = 0; y < rows.size(); ++y) {
            const auto& row = rows[y];
            const auto hit = std::ranges::find(row, true, &Cell::selected);
            if (hit == row.end()) continue;
            *copyCell = {static_cast<LONG>(hit - row.begin()), static_cast<LONG>(y)};
            break;
        }
    }
    searchStatus_ = result ? std::move(*result) : L"Searching…";
    return Change::Paint;
}

bool SearchBar::cycleFocus(HWND current, bool reverse) {
    const std::array controls{searchInput_, searchNext_, searchClose_};
    const auto position = std::ranges::find(controls, current);
    if (!current || position == controls.end()) return false;
    const auto step = reverse ? controls.size() - 1 : 1;
    SetFocus(controls[(position - controls.begin() + step) % controls.size()]);
    return true;
}

std::optional<LRESULT> SearchBar::paint(UINT message, WPARAM wparam, LPARAM lparam,
                                        const ChromePalette& palette) const {
    if (message == WM_CTLCOLOREDIT && searchInput_ && reinterpret_cast<HWND>(lparam) == searchInput_) {
        const auto dc = reinterpret_cast<HDC>(wparam);
        SetTextColor(dc, winColor(palette.ink));
        const auto background = winColor(palette.editor(true, false, GetFocus() == searchInput_).fill);
        SetBkColor(dc, background);
        SetDCBrushColor(dc, background);
        return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
    }
    if (message == WM_DRAWITEM && lparam) {
        const auto& button = *reinterpret_cast<const DRAWITEMSTRUCT*>(lparam);
        if (button.hwndItem == searchNext_ || button.hwndItem == searchClose_) {
            drawDialogButton(button, palette, button.hwndItem == searchNext_);
            return TRUE;
        }
    }
    return std::nullopt;
}

std::optional<SearchBar::Action> SearchBar::command(WPARAM wparam) {
    if (LOWORD(wparam) == SearchNext) return Action::Next;
    if (LOWORD(wparam) == SearchClose) return Action::Hide;
    if (LOWORD(wparam) == SearchInput) {
        if (HIWORD(wparam) == EN_CHANGE) return Action::Reset;
        if (HIWORD(wparam) == EN_SETFOCUS || HIWORD(wparam) == EN_KILLFOCUS)
            InvalidateRect(searchInput_, nullptr, TRUE);
    }
    return std::nullopt;
}

void Window::applySearch(SearchBar::Action action) {
    if (action == SearchBar::Action::Show || action == SearchBar::Action::Hide) cancelDrag();
    const auto change = searchBar_.apply(action, window_, terminal(), copying_ ? &copyCell_ : nullptr,
                                         scale(ChromeMetrics::textSize), palette_);
    if (change == SearchBar::Change::Layout) layout();
    if (change != SearchBar::Change::None) redraw();
}
}
