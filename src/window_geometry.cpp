#include "window.h"

namespace still {
Pane* paneAt(Pane& pane, POINT point) {
    if (!PtInRect(&pane.area, point)) return nullptr;
    if (pane.terminal || PtInRect(&pane.divider, point)) return &pane;
    if (auto* first = paneAt(*pane.first, point)) return first;
    return paneAt(*pane.second, point);
}

void Window::layoutPane(Pane& pane, RECT area) {
    pane.area = area;
    if (pane.terminal) {
        const int width = area.right - area.left, height = area.bottom - area.top;
        if (sizingWindow_ || width <= 0 || height <= 0) return;
        const auto columns = std::clamp((width - 2 * padding()) / graphics_.cellWidth(), 1, 1000);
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

void Window::layout() {
    RECT client{};
    if (IsIconic(window_) || !GetClientRect(window_, &client) || IsRectEmpty(&client)) return;
    int labelWidth = 0;
    if (sessions_.tabs_.size() == 1) {
        const auto title = terminal()->title();
        labelWidth = std::max(graphics_.labelWidth(title), graphics_.labelWidth(shellName(terminal()->shell())));
    }
    chrome_ = layoutHeader(client.right, dpi_, sessions_.tabs_.size(), sessions_.active_, chrome_.offset, labelWidth);
    for (size_t i = 0; i < sessions_.tabs_.size(); ++i) {
        auto& tab = sessions_.tabs_[i];
        visitLeaves(*tab.root, [&](Pane& pane) { pane.terminal->setVisible(i == sessions_.active_); });
        tab.hit = chrome_.tabs[i].hit;
        tab.close = chrome_.tabs[i].close;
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

int Window::captionAt(POINT point) const {
    return chrome_.captionAt(point);
}

RECT Window::recoveryButtonRect(const Pane& pane) const {
    if (!pane.terminal || !pane.terminal->finished()) return {};
    const LONG left = pane.area.left + scale(19);
    const LONG top = pane.area.top + scale(16) + scale(31);
    const RECT button{left, top, std::min(pane.area.right - scale(10), left + scale(153)),
                      std::min(pane.area.bottom, top + scale(28))};
    return IsRectEmpty(&button) ? RECT{} : button;
}
}
