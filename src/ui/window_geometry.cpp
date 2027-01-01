#include "window.h"
#include "win32_resource.h"

#include <charconv>
#include <cmath>
#include <filesystem>

namespace still {
namespace {
std::wstring windowSizePath() {
    return configFilePath(std::filesystem::path(configPath()).replace_filename(L"state\\window-size").wstring());
}

SIZE readWindowSize() {
    const Win32Handle file(CreateFileW(windowSizePath().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    char text[32];
    DWORD length = 0;
    if (!file || !ReadFile(file.get(), text, sizeof(text), &length, nullptr) || length == sizeof(text)) return {};
    SIZE size{};
    const auto end = text + length;
    const auto width = std::from_chars(text, end, size.cx);
    if (width.ec != std::errc{} || width.ptr == end || *width.ptr != ' ') return {};
    const auto height = std::from_chars(width.ptr + 1, end, size.cy);
    if (height.ec != std::errc{} || height.ptr != end ||
        size.cx < 1 || size.cy < 1 || size.cx > 32767 || size.cy > 32767) return {};
    return size;
}
}

void Window::applyStartupSize(std::optional<WindowGrid> grid) {
    SIZE size{};
    RECT window{}, client{};
    if (grid && graphicsReady_ && GetWindowRect(window_, &window) && GetClientRect(window_, &client)) {
        size.cx = grid->columns * graphics_.cellWidth() + horizontalTextPadding() + scrollbarWidth()
            + (window.right - window.left) - client.right;
        size.cy = grid->rows * graphics_.cellHeight() + 2 * padding() + header()
            + (window.bottom - window.top) - client.bottom;
    } else if (rememberSize_) {
        const auto saved = readWindowSize();
        size = {scale(saved.cx), scale(saved.cy)};
    }
    if (!size.cx || !size.cy) return;
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor)) return;
    const auto& work = monitor.rcWork;
    const LONG maxWidth = work.right - work.left, maxHeight = work.bottom - work.top;
    const LONG width = std::clamp(size.cx, std::min<LONG>(scale(400), maxWidth), maxWidth);
    const LONG height = std::clamp(size.cy, std::min<LONG>(scale(230), maxHeight), maxHeight);
    SetWindowPos(window_, nullptr, work.left + (maxWidth - width) / 2, work.top + (maxHeight - height) / 2,
                 width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

void Window::saveWindowSize() const {
    if (!rememberSize_) return;
    WINDOWPLACEMENT placement{sizeof(placement)};
    if (!GetWindowPlacement(window_, &placement)) return;
    const auto& rect = placement.rcNormalPosition;
    const SIZE size{MulDiv(rect.right - rect.left, 96, dpi_), MulDiv(rect.bottom - rect.top, 96, dpi_)};
    if (size.cx < 1 || size.cy < 1 || size.cx > 32767 || size.cy > 32767) return;
    const auto path = windowSizePath();
    std::error_code error;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), error);
    if (error) return;
    GUID id{};
    wchar_t suffix[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, suffix, std::size(suffix))) return;
    StagedFile staged(path + suffix + L".tmp");
    const auto text = std::to_string(size.cx) + " " + std::to_string(size.cy);
    if (SUCCEEDED(staged.write(std::as_bytes(std::span(text)))) &&
        MoveFileExW(staged.path().c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) staged.committed();
}

Pane* paneAt(Pane& pane, POINT point) {
    if (!PtInRect(&pane.area, point)) return nullptr;
    if (pane.terminal || PtInRect(&pane.divider, point)) return &pane;
    if (auto* first = paneAt(*pane.first, point)) return first;
    return paneAt(*pane.second, point);
}

void Window::applyTerminalResize(const GhosttyTerminalResizeWindowGrid& request) {
    if (IsZoomed(window_) || IsIconic(window_) || sizingWindow_ || !graphicsReady_ ||
        workspace_.tabs().empty() || !workspace_.tabs()[workspace_.active()].root->terminal) return;
    const auto& pane = *workspace_.visibleRoot();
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
            + horizontalTextPadding() - (content.right - content.left);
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
        const auto columns = std::clamp((width - horizontalTextPadding()) / graphics_.cellWidth(), 1, 1000);
        const auto rows = std::clamp((height - 2 * padding()) / graphics_.cellHeight(), 1, 1000);
        const Pane::Grid grid{columns, rows, graphics_.cellWidth(), graphics_.cellHeight()};
        if (input_.gesture().dividerDrag && pane.grid == grid && !pane.terminal->resizeFailed()) return;
        pane.grid = grid;
        pane.needsSnapshot = true;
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
    area.right -= std::min<LONG>(scrollbarWidth(), std::max(0L, (area.right - area.left) / 2));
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
    headerDirty_ = true;
    int labelWidth = 0;
    const auto& tabs = workspace_.tabs();
    for (const auto& tab : tabs) tab.displayTitle = tab.label(config_.tabTitle);
    for (const auto& tab : tabs) {
        if (tab.customTitle.empty()) {
            const auto& base = tab.label(config_.tabTitle);
            size_t start = tab.folder.size() - std::min(tab.folder.size(), base.size());
            size_t number = 1;
            for (const auto& other : tabs) {
                if (&other == &tab || other.label(config_.tabTitle) != base) continue;
                if (tab.directoryLabel && other.directoryLabel && tab.folder != other.folder) {
                    while (start && other.folder.ends_with(tab.folder.substr(start))) {
                        const auto slash = start > 1 ? tab.folder.find_last_of(L"/\\", start - 2) : std::wstring::npos;
                        start = slash == std::wstring::npos ? 0 : slash + 1;
                    }
                    tab.displayTitle = tab.folder.substr(start);
                } else if (&other < &tab) ++number;
            }
            if (number > 1) tab.displayTitle += L" (" + std::to_wstring(number) + L")";
        }
        labelWidth = std::max(labelWidth, graphics_.labelWidth(tab.displayTitle));
    }
    chrome_ = layoutHeader(width, dpi_, workspace_.tabs().size(), workspace_.active(), chrome_.offset, labelWidth);
    updateTabTips();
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
    for (size_t i = 0; i < workspace_.tabs().size(); ++i) {
        const auto& tab = workspace_.tabs()[i];
        visitLeaves(*tab.root, [&](Pane& pane) {
            pane.terminal->setVisible(i == workspace_.active() && (!tab.maximized || &pane == focus()));
        });
    }
    int top = header();
    if (searching()) top = searchBar_.layout(client, top, dpi_);
    if (!workspace_.tabs().empty()) layoutPane(*workspace_.visibleRoot(), sizeRect(0, top, client.right, client.bottom - top));
}

int SearchBar::layout(RECT client, int top, UINT dpi) {
    const auto scale = [dpi](int dip) { return MulDiv(dip, dpi, 96); };
    const int inputWidth = std::clamp(static_cast<int>(client.right) - scale(270), scale(100), scale(260));
    const int height = scale(ChromeMetrics::compactHeight), gap = scale(6), inset = scale(ChromeMetrics::gap);
    const int y = top + gap, lineHeight = scale(18);
    searchField_ = sizeRect(inset, y, inputWidth, height);
    const int next = searchField_.right + gap, x = next + scale(54) + gap;
    arrangeChildren({
        {searchInput_, inset * 2, y + (height - lineHeight) / 2, inputWidth - inset * 2, lineHeight},
        {searchNext_, next, y, scale(54), height},
        {searchClose_, x, y, scale(54), height}
    });
    searchResult_ = {x + scale(64), y, client.right - inset, y + height};
    return top + height + 2 * gap;
}

RECT Window::recoveryButtonRect(const Pane& pane) const {
    if (!pane.terminal || !pane.terminal->canRecover()) return {};
    const LONG left = pane.area.left + scale(19);
    const LONG top = pane.area.top + scale(ChromeMetrics::inset) + scale(31);
    const RECT button{left, top, std::min(pane.area.right - scale(10), left + scale(153)),
                      std::min(pane.area.bottom, top + scale(ChromeMetrics::compactHeight))};
    return IsRectEmpty(&button) ? RECT{} : button;
}
}
