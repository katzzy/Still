#include "window.h"

#include <cmath>

namespace still {
Pane* paneAt(Pane& pane, POINT point) {
    if (!PtInRect(&pane.area, point)) return nullptr;
    if (pane.terminal || PtInRect(&pane.divider, point)) return &pane;
    if (auto* first = paneAt(*pane.first, point)) return first;
    return paneAt(*pane.second, point);
}

void Window::applyTerminalResize(const GhosttyTerminalResizeWindowGrid& request) {
    if (IsZoomed(window_) || IsIconic(window_) || sizingWindow_ || !graphicsReady_ ||
        sessions_.tabs_.empty() || !sessions_.tabs_[sessions_.active_].root->terminal) return;
    const auto& pane = *sessions_.tabs_[sessions_.active_].root;
    RECT window{};
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetWindowRect(window_, &window) ||
        !GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor)) return;
    const auto content = paneContent(pane);
    const LONG currentWidth = window.right - window.left;
    const LONG currentHeight = window.bottom - window.top;
    LONG width = currentWidth;
    LONG height = currentHeight;
    if (request.columns != 0) {
        width += std::min<int>(request.columns, 1000) * graphics_.cellWidth()
            + padding() + std::max(0, padding() - scale(12)) - (content.right - content.left);
    }
    if (request.rows != 0)
        height += std::min<int>(request.rows, 1000) * graphics_.cellHeight() + 2 * padding()
            - (content.bottom - content.top);
    MINMAXINFO limits{};
    SendMessageW(window_, WM_GETMINMAXINFO, 0, reinterpret_cast<LPARAM>(&limits));
    const auto& work = monitor.rcWork;
    const LONG maxWidth = work.right - work.left;
    const LONG maxHeight = work.bottom - work.top;
    width = std::clamp(width, std::clamp(limits.ptMinTrackSize.x, 1L, maxWidth), maxWidth);
    height = std::clamp(height, std::clamp(limits.ptMinTrackSize.y, 1L, maxHeight), maxHeight);
    if (width == currentWidth && height == currentHeight) return;
    SetWindowPos(window_, nullptr, std::clamp(window.left, work.left, work.right - width),
                 std::clamp(window.top, work.top, work.bottom - height),
                 width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

void Window::layoutPane(Pane& pane, RECT area) {
    pane.area = area;
    if (pane.terminal) {
        const auto content = paneContent(pane);
        const int width = content.right - content.left, height = content.bottom - content.top;
        if (sizingWindow_ || width <= 0 || height <= 0) return;
        const auto columns = std::clamp((width - padding() - std::max(0, padding() - scale(12))) /
                                          graphics_.cellWidth(), 1, 1000);
        const auto rows = std::clamp((height - 2 * padding()) / graphics_.cellHeight(), 1, 1000);
        pane.terminal->resize(static_cast<uint16_t>(columns), static_cast<uint16_t>(rows),
                              graphics_.cellWidth(), graphics_.cellHeight());
        return;
    }
    const auto split = layoutSplit(area, dpi_, pane.stacked, pane.ratio);
    pane.divider = split.divider;
    layoutPane(*pane.first, split.first);
    layoutPane(*pane.second, split.second);
}

RECT Window::paneContent(const Pane& pane) const {
    auto area = pane.area;
    area.right -= std::min<LONG>(scale(12), std::max(0L, (area.right - area.left) / 2));
    return area;
}

ScrollbarLayout Window::scrollbarLayout(const Pane& pane) const {
    if (!pane.terminal) return {};
    const auto& rows = pane.terminal->publishedFrame().scrollbar;
    if (!rows.len || rows.total <= rows.len) return {};
    const LONG inset = scale(2);
    const LONG left = paneContent(pane).right;
    const RECT track{left, pane.area.top + inset,
                     pane.area.right, pane.area.bottom - inset};
    const LONG height = track.bottom - track.top;
    if (track.right - track.left <= 2 * inset || height < 2) return {};
    const LONG minimum = std::min<LONG>(scale(20), height - 1);
    const LONG length = std::clamp(std::lround(static_cast<double>(height) * rows.len / rows.total),
                                   minimum, height - 1);
    const auto last = rows.total - rows.len;
    const LONG top = track.top + std::lround(static_cast<double>(height - length) *
                                            std::min(rows.offset, last) / last);
    return {track, {track.left, top, track.right, top + length}};
}

void Window::layoutChrome(int width) {
    int labelWidth = 0;
    if (sessions_.tabs_.size() == 1) {
        const auto title = tabLabel(sessions_.tabs_[sessions_.active_]);
        labelWidth = std::max(graphics_.labelWidth(title), graphics_.labelWidth(shellName(terminal()->shell())));
    }
    chrome_ = layoutHeader(width, dpi_, sessions_.tabs_.size(), sessions_.active_, chrome_.offset, labelWidth);
}

void Window::layout() {
    RECT client{};
    if (IsIconic(window_) || !GetClientRect(window_, &client) || IsRectEmpty(&client)) {
        const auto offset = chrome_.offset;
        chrome_ = {};
        chrome_.offset = offset;
        return;
    }
    layoutChrome(client.right);
    for (size_t i = 0; i < sessions_.tabs_.size(); ++i) {
        visitLeaves(*sessions_.tabs_[i].root, [&](Pane& pane) { pane.terminal->setVisible(i == sessions_.active_); });
    }
    int top = header();
    if (searching()) {
        const int inputWidth = std::clamp(static_cast<int>(client.right) - scale(270), scale(100), scale(260));
        const int height = scale(28), gap = scale(6), inset = scale(8);
        const int y = top + gap, lineHeight = scale(18);
        searchField_ = sizeRect(inset, y, inputWidth, height);
        MoveWindow(searchInput_, inset * 2, y + (height - lineHeight) / 2,
                   inputWidth - inset * 2, lineHeight, TRUE);
        int x = searchField_.right + gap;
        MoveWindow(searchNext_, x, y, scale(54), height, TRUE);
        x += scale(54) + gap;
        MoveWindow(searchClose_, x, y, scale(54), height, TRUE);
        searchResult_ = {x + scale(64), y, client.right - inset, y + height};
        top += height + 2 * gap;
    }
    if (!sessions_.tabs_.empty()) layoutPane(*sessions_.tabs_[sessions_.active_].root, sizeRect(0, top, client.right, client.bottom - top));
}

RECT Window::recoveryButtonRect(const Pane& pane) const {
    if (!pane.terminal || !pane.terminal->canRecover()) return {};
    const LONG left = pane.area.left + scale(19);
    const LONG top = pane.area.top + scale(16) + scale(31);
    const RECT button{left, top, std::min(pane.area.right - scale(10), left + scale(153)),
                      std::min(pane.area.bottom, top + scale(28))};
    return IsRectEmpty(&button) ? RECT{} : button;
}
}
