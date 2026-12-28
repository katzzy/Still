#include "window.h"
#include "updates.h"

#include <cmath>
#include <utility>

namespace still {
namespace {
uint32_t systemColor(int index) {
    const auto color = GetSysColor(index);
    return (uint32_t(GetRValue(color)) << 16) | (uint32_t(GetGValue(color)) << 8) | GetBValue(color);
}

std::wstring progressStatus(TerminalProgress progress) {
    switch (progress.state) {
    case TerminalProgress::Normal: return std::to_wstring(progress.percent) + L"% complete";
    case TerminalProgress::Paused: return L"Paused at " + std::to_wstring(progress.percent) + L"%";
    case TerminalProgress::Error: return L"Error at " + std::to_wstring(progress.percent) + L"%";
    case TerminalProgress::Indeterminate: return L"In progress";
    case TerminalProgress::None: return {};
    }
    return {};
}
}

void Window::paintPane(Pane& pane, const Pane* backgroundPane, const Frame* backgroundFrame) {
    if (!pane.terminal) {
        paintPane(*pane.first, backgroundPane, backgroundFrame);
        paintPane(*pane.second, backgroundPane, backgroundFrame);
        const bool hot = PtInRect(&pane.divider, input_.hover_) != FALSE;
        graphics_.fill(bounds(pane.divider), highContrast_ ? systemColor(hot ? COLOR_HIGHLIGHT : COLOR_WINDOWTEXT) :
                       hot ? config_.accent : config_.divider);
        return;
    }
    if (pane.terminal->valid()) {
        const auto& frame = &pane == backgroundPane && backgroundFrame ? *backgroundFrame :
            pane.terminal->frame(linkHoverCell(pane));
        hasBlinkingText_ |= frame.hasBlinkingText;
        const auto content = paneContent(pane);
        graphics_.terminal(pane.terminal->id(), frame, content, padding(), !pane.terminal->readOnly() && &pane == focus() &&
                           activated_ && GetFocus() == window_, blink_, textBlink_,
                           highContrast_ ? std::optional{systemColor(COLOR_HOTLIGHT)} : std::nullopt);
        paintScrollbar(pane, frame);
        if (!IsRectEmpty(&pane.area) && &pane == focus() && sessions_.tabs_[sessions_.active_].root.get() != &pane) {
            const auto area = bounds(pane.area);
            graphics_.fill({area.left, area.top, area.right, area.top + scale(2)},
                           highContrast_ ? systemColor(COLOR_HIGHLIGHT) : config_.activePane);
        }
        if (const auto delay = pane.terminal->frameDelay())
            frameDelay_ = frameDelay_ ? std::min(frameDelay_, delay) : delay;
    }
    if (const auto* warning = pane.terminal->warning(); warning && !pane.terminal->finished()) {
        auto area = bounds(paneContent(pane));
        area.top = std::max(area.top, area.bottom - scale(28));
        graphics_.fill(area, config_.background);
        graphics_.label(warning, area, config_.foreground);
    }
    if (auto status = pane.terminal->status(); !status.empty()) {
        auto area = bounds(paneContent(pane));
        float x = area.left + scale(19), y = area.top + scale(16);
        graphics_.label(status, {x, y, area.right - scale(12), y + scale(28)}, config_.foreground);
        const auto button = recoveryButtonRect(pane);
        if (!IsRectEmpty(&button)) {
            auto label = bounds(button);
            const auto corner = static_cast<float>(scale(6));
            const bool hovered = PtInRect(&button, input_.hover_) != FALSE;
            graphics_.round(label, corner, blend(config_.background, config_.foreground, hovered ? 21 : 14));
            graphics_.roundOutline(label, corner, blend(config_.background, config_.foreground, 24));
            label.left += scale(9);
            label.right -= scale(2);
            if (label.left < label.right)
                graphics_.label(recoveryLabel(pane.terminal->recovery()), label, config_.foreground);
        }
    }
    if (pane.notificationPending) {
        const auto area = bounds(paneContent(pane));
        const float size = static_cast<float>(scale(6));
        const float right = area.right - scale(4), top = area.top + scale(4);
        graphics_.round({right - size, top, right, top + size}, size / 2,
                        highContrast_ ? systemColor(COLOR_HOTLIGHT) : config_.foreground);
    }
}

void Window::paintScrollbar(const Pane& pane, const Frame& frame) {
    const RECT gutter{paneContent(pane).right, pane.area.top, pane.area.right, pane.area.bottom};
    const auto bar = scrollbarLayout(pane);
    const bool shown = !IsRectEmpty(&bar.track);
    const auto surface = shown && highContrast_ ? systemColor(COLOR_WINDOW) : frame.background;
    graphics_.fill(bounds(gutter), surface);
    if (!shown) return;
    const bool hot = PtInRect(&bar.track, input_.hover_) || input_.scrollbarPane_ == &pane;
    const bool pressed = input_.scrollbarPane_ == &pane && !input_.scrollbarPage_;
    const bool focused = &pane == focus() && activated_ && GetFocus() == window_;
    const auto track = highContrast_ ? systemColor(COLOR_WINDOWTEXT) :
        blend(surface, frame.foreground, hot ? 19 : 10);
    const auto ink = highContrast_ ? systemColor(hot || focused ? COLOR_HIGHLIGHT : COLOR_WINDOWTEXT) :
        blend(surface, frame.foreground, pressed ? 86 : hot ? 67 : focused ? 49 : 39);
    auto lane = bar.track, thumb = bar.thumb;
    const auto inset = scale(2);
    InflateRect(&lane, -inset, 0);
    InflateRect(&thumb, -inset, 0);
    if (highContrast_) graphics_.roundOutline(bounds(lane), static_cast<float>(inset), track);
    else graphics_.round(bounds(lane), static_cast<float>(inset), track);
    graphics_.round(bounds(thumb), static_cast<float>(inset), ink);
}

void Window::paintTabProgress(RECT tab, TerminalProgress progress, uint32_t background, uint32_t foreground,
                              ULONGLONG now) {
    if (progress.state == TerminalProgress::None) return;
    auto bar = bounds(tab);
    if (highContrast_) {
        // Keep the progress track legible over the selected tab's highlight.
        auto backing = bar;
        backing.top = backing.bottom - scale(6);
        graphics_.fill(backing, systemColor(COLOR_WINDOW));
    }
    bar.left += scale(5);
    bar.right -= scale(5);
    bar.bottom -= scale(2);
    bar.top = bar.bottom - scale(2);
    const float width = bar.right - bar.left;
    if (width <= 0) return;
    const auto track = highContrast_ ? systemColor(COLOR_WINDOWTEXT) : blend(background, foreground, 21);
    const auto brightness = [](uint32_t color) {
        return 3 * ((color >> 16) & 255) + 6 * ((color >> 8) & 255) + (color & 255);
    };
    const bool light = brightness(background) > brightness(foreground);
    const auto color = highContrast_ ? systemColor(COLOR_HIGHLIGHT) :
        progress.state == TerminalProgress::Error ? (light ? 0xa02125 : 0xe88385) :
        progress.state == TerminalProgress::Paused ? (light ? 0x734b06 : 0xe4b76f) : foreground;
    graphics_.fill(bar, track);
    if (progress.state == TerminalProgress::Indeterminate) {
        float position = .5f;
        if (animateProgress_) {
            const float phase = static_cast<float>(now % 1600) / 800.f;
            position = 1.f - std::abs(phase - 1.f);
            frameDelay_ = frameDelay_ ? std::min(frameDelay_, 33u) : 33u;
        }
        bar.left += width * .7f * position;
        bar.right = bar.left + width * .3f;
    } else if (progress.percent) {
        bar.right = bar.left + width * progress.percent / 100.f;
    } else {
        return;
    }
    graphics_.fill(bar, color);
}

void Window::scheduleFrameDeadline(UINT delay) {
    KillTimer(window_, FrameDeadlineTimer);
    frameFallbackAt_ = 0;
    if (delay && !SetTimer(window_, FrameDeadlineTimer, delay, nullptr)) {
        frameFallbackAt_ = GetTickCount64() + delay;
        timerFallback = true;
    }
}

void Window::graphicsFailure() {
    graphics_.resetDevice();
    graphicsFailures_ = std::min(graphicsFailures_ + 1, 6);
    if (graphicsFailures_ >= 3) graphics_.preferSoftware();
    const UINT delay = 50u << graphicsFailures_;
    graphicsRetryAt_ = GetTickCount64() + delay;
    scheduleFrameDeadline(delay);
}

std::wstring Window::tabLabel(const Tab& tab) const {
    bool encoding = false;
    visitLeaves(*tab.root, [&](const Pane& pane) { encoding |= pane.terminal->encodingSnapshot(); });
    if (encoding) return tab.label;
    auto* source = tab.focus->terminal.get();
    auto summary = source->programSummary();
    visitLeaves(*tab.root, [&](Pane& pane) {
        if (pane.terminal.get() == tab.focus->terminal.get()) return;
        auto candidate = pane.terminal->programSummary();
        if (candidate.priority > summary.priority) {
            source = pane.terminal.get();
            summary = std::move(candidate);
        }
    });
    auto title = source->title();
    tab.label = summary.label.empty() ? std::move(title) : summary.label + L" · " + title;
    return tab.label;
}

void Window::paintHeader(int width, uint32_t background, uint32_t foreground) {
    const auto chromeBackground = highContrast_ ? systemColor(COLOR_WINDOW) : background;
    const auto chromeText = highContrast_ ? systemColor(COLOR_WINDOWTEXT) : foreground;
    const auto highlight = highContrast_ ? systemColor(COLOR_HIGHLIGHT) : 0u;
    const auto highlightText = highContrast_ ? systemColor(COLOR_HIGHLIGHTTEXT) : foreground;
    const auto muted = highContrast_ ? chromeText : config_.chromeMuted;
    graphics_.fill(bounds({0, 0, width, header()}), chromeBackground);
    const auto chromeEdge = highContrast_ ? chromeText : config_.border;
    const float corner = static_cast<float>(scale(6));
    const auto now = GetTickCount64();
    for (size_t i = 0; i < chrome_.tabs.size(); ++i) {
        const auto& tab = sessions_.tabs_[i];
        const auto& geometry = chrome_.tabs[i];
        if (IsRectEmpty(&geometry.hit)) continue;
        const bool hovered = PtInRect(&geometry.hit, input_.hover_) != FALSE;
        const bool selected = i == sessions_.active_;
        const auto tabText = selected ? highlightText : muted;
        if (selected) {
            graphics_.round(bounds(geometry.hit), corner, highContrast_ ? highlight : blend(background, config_.accent, 16));
            graphics_.roundOutline(bounds(geometry.hit), corner, chromeEdge);
        } else if (hovered) {
            if (highContrast_) graphics_.roundOutline(bounds(geometry.hit), corner, chromeEdge);
            else graphics_.round(bounds(geometry.hit), corner, blend(background, foreground, 4));
        }
        auto rect = bounds(geometry.hit);
        rect.left += scale(9);
        rect.right = IsRectEmpty(&geometry.close) ? rect.right - scale(9) : static_cast<float>(geometry.close.left);
        if (rect.right - rect.left >= scale(50)) {
            const float x = std::floor(rect.left + 0.5f) + 0.5f;
            const float y = std::floor((rect.top + rect.bottom) / 2.f) + 0.5f;
            const auto ink = selected && !highContrast_ ? blend(background, foreground, 82) : tabText;
            const bool paused = tab.progress.state == TerminalProgress::Paused;
            const bool error = tab.progress.state == TerminalProgress::Error;
            if (paused) {
                graphics_.fill({x + scale(3), y - scale(4), x + scale(5), y + scale(4)}, ink);
                graphics_.fill({x + scale(7), y - scale(4), x + scale(9), y + scale(4)}, ink);
            } else if (error) {
                graphics_.fill({x + scale(5), y - scale(5), x + scale(7), y + scale(1)}, ink);
                graphics_.fill({x + scale(5), y + scale(3), x + scale(7), y + scale(5)}, ink);
            } else {
                graphics_.roundOutline({x, y - scale(5), x + scale(12), y + scale(5)},
                                       static_cast<float>(scale(2)), ink);
                graphics_.line(x + scale(3), y - scale(2), x + scale(5), y, ink);
                graphics_.line(x + scale(5), y, x + scale(3), y + scale(2), ink);
                graphics_.line(x + scale(7), y + scale(2), x + scale(9), y + scale(2), ink);
            }
            rect.left += scale(19);
        }
        if (hasPendingNotification(*tab.root)) {
            const float y = (rect.top + rect.bottom) / 2;
            graphics_.round({rect.left, y - scale(3), rect.left + scale(6), y + scale(3)},
                            static_cast<float>(scale(3)), highContrast_ ? tabText : foreground);
            rect.left += scale(10);
        }
        graphics_.label(tabLabel(tab), rect, tabText);
        paintTabProgress(geometry.hit, tab.progress, background, foreground, now);
        if (!IsRectEmpty(&geometry.close) && (hovered || selected)) {
            const bool closeHovered = PtInRect(&geometry.close, input_.hover_) != FALSE;
            auto ink = highContrast_ ? tabText : muted;
            if (closeHovered) {
                graphics_.round(bounds(geometry.close), static_cast<float>(scale(4)),
                                highContrast_ ? (selected ? chromeBackground : highlight) : blend(background, foreground, 22));
                if (highContrast_) ink = selected ? chromeText : highlightText;
            }
            float x = (geometry.close.left + geometry.close.right) / 2.f;
            float y = (geometry.close.top + geometry.close.bottom) / 2.f;
            float radius = static_cast<float>(scale(3));
            graphics_.line(x - radius, y - radius, x + radius, y + radius, ink);
            graphics_.line(x - radius, y + radius, x + radius, y - radius, ink);
        }
    }
    const bool plusHovered = PtInRect(&chrome_.plus, input_.hover_) != FALSE;
    const bool menuHovered = PtInRect(&chrome_.shellMenu, input_.hover_) != FALSE;
    if (plusHovered || menuHovered) {
        auto hover = bounds(plusHovered ? chrome_.plus : chrome_.shellMenu);
        hover.left += 1;
        hover.top += 1;
        hover.right -= 1;
        hover.bottom -= 1;
        graphics_.round(hover, static_cast<float>(scale(4)), highContrast_ ? highlight : blend(background, foreground, 9));
    }
    const auto controls = bounds({chrome_.plus.left, chrome_.plus.top, chrome_.shellMenu.right, chrome_.shellMenu.bottom});
    graphics_.roundOutline(controls, corner, chromeEdge);
    const float divider = static_cast<float>(chrome_.shellMenu.left) + 0.5f;
    graphics_.line(divider, controls.top + scale(4), divider, controls.bottom - scale(4), chromeEdge);
    float px = (chrome_.plus.left + chrome_.plus.right) / 2.f, py = (chrome_.plus.top + chrome_.plus.bottom) / 2.f;
    float radius = static_cast<float>(scale(4));
    px = std::floor(px) + 0.5f;
    py = std::floor(py) + 0.5f;
    graphics_.line(px - radius, py, px + radius, py, plusHovered ? highlightText : muted);
    graphics_.line(px, py - radius, px, py + radius, plusHovered ? highlightText : muted);
    const float sx = (chrome_.shellMenu.left + chrome_.shellMenu.right) / 2.f;
    const float arrow = static_cast<float>(scale(3));
    graphics_.line(sx - arrow, py - arrow / 2, sx, py + arrow / 2, menuHovered ? highlightText : muted);
    graphics_.line(sx, py + arrow / 2, sx + arrow, py - arrow / 2, menuHovered ? highlightText : muted);
    if (!availableUpdate().empty()) {
        const float x = static_cast<float>(chrome_.shellMenu.right - scale(6));
        const float y = static_cast<float>(chrome_.shellMenu.top + scale(6));
        const float dot = static_cast<float>(scale(2));
        graphics_.round({x - dot, y - dot, x + dot, y + dot}, dot,
                        highContrast_ ? (menuHovered ? highlightText : chromeText) : foreground);
    }
    graphics_.label(L"‹", bounds(chrome_.previous), muted);
    graphics_.label(L"›", bounds(chrome_.next), muted);
    for (int i = 0; i < 3; ++i) {
        auto button = bounds(chrome_.caption[i]);
        float x = std::floor((button.left + button.right) / 2.f) + 0.5f;
        float y = std::floor((button.top + button.bottom) / 2.f) + 0.5f;
        float d = static_cast<float>(scale(4));
        uint32_t ink = muted;
        if (input_.captionHot_ == i) {
            const bool pressed = input_.captionPressed_ == i;
            if (highContrast_) {
                graphics_.fill(button, pressed ? chromeText : highlight);
                ink = pressed ? chromeBackground : highlightText;
            } else {
                graphics_.fill(button, i == 2 ? 0xc42b1c : blend(background, foreground, pressed ? 26 : 15));
                ink = i == 2 ? 0xffffff : foreground;
            }
        }
        if (i == 0) graphics_.line(x - d, y, x + d, y, ink);
        if (i == 1 && !IsZoomed(window_)) graphics_.outline({x - d, y - d, x + d, y + d}, ink);
        if (i == 1 && IsZoomed(window_)) {
            graphics_.line(x - d + 2, y - d - 2, x + d + 2, y - d - 2, ink);
            graphics_.line(x + d + 2, y - d - 2, x + d + 2, y + d - 2, ink);
            graphics_.outline({x - d, y - d, x + d, y + d}, ink);
        }
        if (i == 2) {
            graphics_.line(x - d, y - d, x + d, y + d, ink);
            graphics_.line(x - d, y + d, x + d, y - d, ink);
        }
    }
}

void Window::paint(HDC dc) {
    frameDelay_ = 0;
    RECT client{};
    GetClientRect(window_, &client);
    if (IsRectEmpty(&client)) return;
    const auto paintFallback = [&] {
        HBRUSH brush = CreateSolidBrush(highContrast_ ? GetSysColor(COLOR_WINDOW) : winColor(config_.background));
        if (brush) {
            FillRect(dc, &client, brush);
            DeleteObject(brush);
        }
        if (graphicsFailures_ >= 3) {
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, highContrast_ ? GetSysColor(COLOR_WINDOWTEXT) : winColor(config_.foreground));
            constexpr wchar_t error[] = L"Graphics unavailable. Still Terminal is retrying.";
            TextOutW(dc, scale(14), header() + scale(12), error, ARRAYSIZE(error) - 1);
        }
    };
    if (GetTickCount64() < graphicsRetryAt_) {
        paintFallback();
        return;
    }
    if (!graphicsReady_) {
        graphicsReady_ = graphics_.initialize(window_, config_) && graphics_.setFont(points_, dpi_);
        if (graphicsReady_) layout();
    }
    Pane* backgroundPane = sessions_.tabs_.empty() ? nullptr : sessions_.tabs_[sessions_.active_].root.get();
    while (backgroundPane && !backgroundPane->terminal) backgroundPane = backgroundPane->first.get();
    const bool benchmarking = benchmarkEnabled();
    const bool trace = benchmarking && benchmarkStagesEnabled();
    BenchmarkPaint timing;
    if (trace) timing.snapshotStart = benchmarkTick();
    const Frame* backgroundFrame = backgroundPane && backgroundPane->terminal->valid()
        ? &backgroundPane->terminal->frame(linkHoverCell(*backgroundPane)) : nullptr;
    const auto background = backgroundFrame ? backgroundFrame->background : config_.background;
    const auto foreground = backgroundFrame ? backgroundFrame->foreground : config_.foreground;
    if (benchmarking) timing.drawStart = benchmarkTick();
    if (!graphicsReady_ || !graphics_.begin(client.right, client.bottom, background)) {
        graphicsFailure();
        paintFallback();
        return;
    }
    paintHeader(client.right, config_.chromeBackground, config_.chromeForeground);
    if (searching()) {
        const float corner = static_cast<float>(scale(6));
        const auto bottom = searchField_.bottom + scale(6);
        graphics_.fill(bounds({0, header(), client.right, bottom}), searchColor(4, COLOR_WINDOW));
        const auto field = bounds(searchField_);
        graphics_.round(field, corner, searchColor(0, COLOR_WINDOW));
        const bool focused = activated_ && GetFocus() == searchInput_;
        graphics_.roundOutline(field, corner, searchColor(focused ? 66 : 24,
                                                          focused ? COLOR_HIGHLIGHT : COLOR_WINDOWTEXT));
        graphics_.label(searchStatus_, bounds(searchResult_), searchColor(78, COLOR_WINDOWTEXT));
    }
    const bool hadBlinkingText = std::exchange(hasBlinkingText_, false);
    if (!sessions_.tabs_.empty())
        paintPane(*sessions_.tabs_[sessions_.active_].root, backgroundPane, backgroundFrame);
    if (sessions_.shutdownWarning_) {
        const auto banner = bounds(sizeRect(0, client.bottom - scale(28), client.right, scale(28)));
        graphics_.fill(banner, background);
        graphics_.label(L"A terminal session is taking longer than expected to close.", banner, foreground);
    }
    if (hasBlinkingText_ != hadBlinkingText) {
        if (hasBlinkingText_) SetTimer(window_, TextBlinkTimer, 500, nullptr);
        else {
            KillTimer(window_, TextBlinkTimer);
            textBlink_ = true;
        }
    }
    if (trace) timing.drawEnd = benchmarkTick();
    const bool presented = graphics_.end(trace ? &timing.presentStart : nullptr);
    if (trace) timing.presentEnd = benchmarkTick();
    if (!presented) {
        if (benchmarking) benchmarkEvent(L"present-failed");
        graphicsFailure();
        paintFallback();
        return;
    }
    graphicsFailures_ = 0;
    graphicsRetryAt_ = 0;
    scheduleFrameDeadline(frameDelay_);
    if (benchmarking) recordBenchmarkFrame(backgroundPane, backgroundFrame, timing);
    queueAccessibility();
}

void Window::redraw() {
    InvalidateRect(window_, nullptr, FALSE);
    queueAccessibility();
}

void Window::queueAccessibility() {
    if (accessibilityObserved_ && !accessibilityPending_ && !destroyed_)
        accessibilityPending_ = SetTimer(window_, AccessibilityTimer, 100, nullptr) != 0;
}

void Window::updateAccessibility() {
    KillTimer(window_, AccessibilityTimer);
    accessibilityPending_ = false;
    if (destroyed_) return;
    auto snapshot = std::make_shared<AccessibilitySnapshot>();
    readAccessibility(*snapshot);
    publishAccessibility(accessibility_, std::move(snapshot));
}

void Window::readAccessibility(AccessibilitySnapshot& snapshot) {
    POINT origin{};
    ClientToScreen(window_, &origin);
    const bool visible = IsWindowVisible(window_) && !IsIconic(window_);
    auto screenRect = [&](RECT rectangle) {
        if (!visible || IsRectEmpty(&rectangle)) return RECT{};
        OffsetRect(&rectangle, origin.x, origin.y);
        return rectangle;
    };
    auto& root = snapshot.items.emplace_back();
    root.name = L"Still Terminal";
    if (visible) GetWindowRect(window_, &root.screen);
    for (size_t index = 0; index < sessions_.tabs_.size(); ++index) {
        const auto& tab = sessions_.tabs_[index];
        auto& item = snapshot.items.emplace_back();
        item.kind = AccessibleItem::Tab;
        item.id = tab.id;
        item.name = L"Tab " + std::to_wstring(index + 1) + L": " + tabLabel(tab);
        item.status = progressStatus(tab.progress);
        if (hasPendingNotification(*tab.root)) item.name += L", attention requested";
        item.selected = index == sessions_.active_;
        if (index < chrome_.tabs.size()) item.screen = screenRect(chrome_.tabs[index].hit);
    }
    if (sessions_.tabs_.empty()) return;
    size_t number = 0;
    visitLeaves(*sessions_.tabs_[sessions_.active_].root, [&](Pane& pane) {
        auto& item = snapshot.items.emplace_back();
        item.kind = AccessibleItem::Pane;
        item.id = pane.terminal->id();
        item.name = L"Terminal pane " + std::to_wstring(++number);
        if (pane.notificationPending) item.status = L"Attention requested";
        item.screen = screenRect(pane.area);
        item.focused = &pane == focus() && activated_ && GetFocus() == window_;
        const auto& frame = pane.terminal->publishedFrame();
        const auto& scroll = frame.scrollbar;
        if (scroll.len && scroll.total > scroll.len) {
            const auto last = scroll.total - scroll.len;
            item.scrollPercent = 100. * std::min(scroll.offset, last) / last;
            item.scrollViewSize = 100. * scroll.len / scroll.total;
        }
        if (!IsRectEmpty(&item.screen)) {
            auto text = std::make_shared<AccessibleText>();
            text->viewport = screenRect(paneContent(pane));
            text->origin = {item.screen.left + padding(), item.screen.top + padding()};
            text->cellWidth = graphics_.cellWidth();
            text->cellHeight = graphics_.cellHeight();
            constexpr size_t TextLimit = 256 * 1024;
            for (size_t y = 0; y < frame.rows.size() && text->value.size() + 2 < TextLimit; ++y) {
                if (text->origin.y + static_cast<LONG>(y) * text->cellHeight >= item.screen.bottom) break;
                if (y) text->value += L"\r\n";
                auto& output = text->rows.emplace_back();
                output.start = text->value.size();
                const auto& row = frame.rows[y];
                for (size_t x = 0; x < row.size() && text->value.size() < TextLimit; ++x) {
                    if (text->origin.x + static_cast<LONG>(x) * text->cellWidth >= text->viewport.right) break;
                    const auto& cell = row[x];
                    const auto start = text->value.size();
                    output.columns.push_back(start);
                    if (cell.width) {
                        if (cell.text.empty() || cell.text.size() > TextLimit - start) text->value += L' ';
                        else text->value += cell.text;
                    } else if (output.columns.size() > 1 && row[x - 1].width == 2) {
                        output.columns.back() = output.columns[output.columns.size() - 2];
                    }
                    const auto begin = output.columns.back();
                    const auto end = text->value.size();
                    if (cell.selected && begin < end) {
                        // A line break belongs to the selection only when both sides are selected.
                        if (!text->selection.empty() && (begin <= text->selection.back().second ||
                            (y && begin == output.start && text->selection.back().second == begin - 2))) {
                            text->selection.back().second = end;
                        } else {
                            text->selection.emplace_back(begin, end);
                        }
                    }
                }
                output.columns.push_back(text->value.size());
                if (item.focused && frame.cursor.viewport_has_value &&
                    frame.cursor.viewport_y == y) {
                    const auto caret = output.columns[std::min<size_t>(frame.cursor.viewport_x, output.columns.size() - 1)];
                    text->caret = caret;
                }
            }
            if (!text->selection.empty()) text->caret.reset();
            item.text = std::move(text);
        }
        const auto recovery = screenRect(recoveryButtonRect(pane));
        if (!IsRectEmpty(&recovery)) {
            auto& button = snapshot.items.emplace_back();
            button.kind = AccessibleItem::Recovery;
            button.id = pane.terminal->id();
            button.name = recoveryLabel(pane.terminal->recovery());
            button.screen = recovery;
        }
    });
}


}
