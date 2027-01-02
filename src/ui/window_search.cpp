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

void Window::toggleSearch(bool show) {
    cancelDrag();
    if (!searchBar_.show(window_, show, scale(ChromeMetrics::textSize), palette_)) return;
    if (!show) {
        resetSearch();
        SetFocus(window_);
    }
    layout();
    redraw();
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

void Window::search(bool reverse) {
    if (searching() && terminal()) showSearchResult(searchBar_.start(window_, *terminal(), reverse));
}

void Window::resetSearch() {
    searchBar_.cancel(window_, terminal());
}

void Window::showSearchResult(std::optional<std::wstring> result) {
    if (result) {
        if (copying_ && terminal()) {
            const auto& rows = terminal()->frame().rows;
            for (size_t y = 0; y < rows.size(); ++y) {
                const auto& row = rows[y];
                const auto hit = std::ranges::find(row, true, &Cell::selected);
                if (hit == row.end()) continue;
                copyCell_ = {static_cast<LONG>(hit - row.begin()), static_cast<LONG>(y)};
                break;
            }
        }
    }
    searchBar_.showResult(std::move(result));
    redraw();
}
}
