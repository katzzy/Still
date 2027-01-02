#include "window.h"
#include "updates.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace still {
namespace {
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

const Frame& Window::paneFrame(Pane& pane) {
    const auto hover = linkHoverCell(pane);
    const auto& previous = pane.snapshotHover;
    const bool changed = hover.has_value() != previous.has_value() ||
                         (hover && previous && (hover->x != previous->x || hover->y != previous->y));
    // frameDelay returns 1 for an expired retry, synchronized-output hold or animation.
    if (!pane.needsSnapshot && !changed && pane.terminal->frameDelay() != 1)
        return pane.terminal->publishedFrame();

    // A deferred producer can write again without posting until finishOutputFrame.
    pane.needsSnapshot = scheduler_.pending() && pane.needsSnapshot;
    pane.snapshotHover = hover;
#ifdef STILL_WINDOW_TESTS
    ++uiCounters_.snapshots;
#endif
    return pane.terminal->frame(hover);
}

void Window::paintDivider(const Pane& pane) {
    const bool hot = PtInRect(&pane.divider, input_.hover()) != FALSE;
    graphics_.fill(bounds(pane.divider), hot ? palette_.focus : palette_.divider);
}

void Window::paintPane(Pane& pane, const Pane* backgroundPane, const Frame* backgroundFrame) {
    if (!pane.terminal) {
        paintPane(*pane.first, backgroundPane, backgroundFrame);
        paintPane(*pane.second, backgroundPane, backgroundFrame);
        if (!graphics_.layered()) paintDivider(pane);
        return;
    }
    if (pane.terminal->valid()) {
        const auto& frame = &pane == backgroundPane && backgroundFrame ? *backgroundFrame :
            paneFrame(pane);
        hasBlinkingText_ |= frame.hasBlinkingText;
        const auto content = paneContent(pane);
        graphics_.terminal(pane.terminal->id(), frame, content, padding(), !pane.terminal->readOnly() && &pane == focus() &&
                           !copying_ && headerFocus_ == HeaderFocus::None && activated_ && GetFocus() == window_, blink_, textBlink_,
                           palette_.highContrast ? std::optional{palette_.link} : std::nullopt);
        paintScrollbar(pane, frame);
        if (&pane == focus() && leader_) {
            auto badge = bounds(content);
            badge.right = std::min(badge.right, badge.left + scale(192));
            badge.bottom = std::max(badge.top, badge.bottom - scale(12));
            badge.top = std::max(badge.top, badge.bottom - scale(26));
            graphics_.round(badge, static_cast<float>(scale(4)), palette_.selected);
            graphics_.label(L"Leader   ·   ? for shortcuts", badge, palette_.selectedInk, true);
        }
        if (&pane == focus() && !hints_.empty()) {
            for (size_t i = 0; i < hints_.size(); ++i) {
                auto cell = hints_[i].cell;
                auto x = content.left + padding() + cell.x * graphics_.cellWidth();
                if (cell.x >= 2 && static_cast<size_t>(cell.y) < frame.rows.size()) {
                    const auto& row = frame.rows[cell.y];
                    const auto blank = [&](int i) {
                        return static_cast<size_t>(i) < row.size() && (row[i].text.empty() || row[i].text == L" ");
                    };
                    if (blank(cell.x - 1) && blank(cell.x - 2)) x -= 2 * graphics_.cellWidth();
                }
                const auto y = content.top + padding() + cell.y * graphics_.cellHeight();
                const auto width = scale(18);
                if (x + width > content.right || y + graphics_.cellHeight() > content.bottom) continue;
                auto badge = bounds({x, y, x + width, y + graphics_.cellHeight()});
                graphics_.round(badge, static_cast<float>(scale(3)), palette_.highContrast ? palette_.selected : palette_.focus);
                graphics_.label(hintKeys.substr(i, 1), badge, palette_.highContrast ? palette_.selectedInk : palette_.window, true);
            }
        }
        if (copying_ && &pane == focus() && GetFocus() == window_) {
            const auto x = content.left + padding() + copyCell_.x * graphics_.cellWidth();
            const auto y = content.top + padding() + copyCell_.y * graphics_.cellHeight();
            const auto ink = palette_.highContrast ? palette_.ink : palette_.focus;
            if (x < content.right && y < content.bottom)
                graphics_.roundOutline(bounds({x, y, x + graphics_.cellWidth(), y + graphics_.cellHeight()}), 0.f, ink);
            const auto text = copyShape_ == CopyShape::Rectangle ? L"RECTANGLE" : copyShape_ == CopyShape::Line ?
                L"LINE" : copyShape_ == CopyShape::Character ? L"SELECT" : L"COPY";
            auto badge = bounds(content);
            badge.left = std::max(badge.left, badge.right - scale(94));
            badge.bottom = std::min(badge.bottom, badge.top + scale(24));
            if (y < badge.bottom) {
                badge.bottom = static_cast<float>(content.bottom - scale(10));
                badge.top = badge.bottom - scale(24);
            }
            graphics_.round(badge, static_cast<float>(scale(4)), palette_.selected);
            graphics_.label(text, badge, palette_.selectedInk, true);
        }
        if (!IsRectEmpty(&pane.area) && &pane == focus() && workspace_.visibleRoot() != &pane) {
            if (animateProgress_ && GetTickCount64() - pane.lastFocused < ChromeMetrics::focusDurationMs)
                graphics_.roundOutline(bounds(pane.area), 0.f, palette_.activePane);
            const auto marker = paneIndicator(pane.area, content, dpi_, padding());
            if (!IsRectEmpty(&marker)) graphics_.fill(bounds(marker), palette_.activePane);
        }
        if (const auto delay = pane.terminal->frameDelay())
            scheduler_.request(delay);
    }
    if (const auto* warning = pane.terminal->warning(); warning && !pane.terminal->finished()) {
        auto area = bounds(paneContent(pane));
        area.top = std::max(area.top, area.bottom - scale(ChromeMetrics::compactHeight));
        graphics_.fill(area, palette_.panel);
        graphics_.label(warning, area, palette_.highContrast ? palette_.ink : palette_.semantic.warning);
    }
    if (auto status = pane.terminal->status(); !status.empty()) {
        auto area = bounds(paneContent(pane));
        const auto button = recoveryButtonRect(pane);
        const float x = area.left + scale(19), y = area.top + scale(ChromeMetrics::inset);
        const auto bottom = IsRectEmpty(&button) ? y + scale(ChromeMetrics::compactHeight) :
            static_cast<float>(button.bottom + scale(ChromeMetrics::gap));
        area.bottom = std::min(area.bottom, bottom);
        graphics_.fill(area, palette_.panel);
        graphics_.label(status, {x, y, area.right - scale(ChromeMetrics::margin), y + scale(ChromeMetrics::compactHeight)}, palette_.ink);
        if (!IsRectEmpty(&button)) {
            auto label = bounds(button);
            const auto corner = static_cast<float>(scale(ChromeMetrics::panelRadius));
            const bool hovered = PtInRect(&button, input_.hover()) != FALSE;
            const auto colors = palette_.button(true, hovered, false, false, true);
            graphics_.round(label, corner, colors.fill);
            graphics_.roundOutline(label, corner, colors.edge);
            label.left += scale(ChromeMetrics::tabInset);
            label.right -= scale(2);
            if (label.left < label.right)
                graphics_.label(recoveryLabel(pane.terminal->recovery()), label, colors.ink);
        }
    }
    if (pane.notificationPending) {
        const auto area = bounds(paneContent(pane));
        const float size = static_cast<float>(scale(6));
        const float right = area.right - scale(4), top = area.top + scale(4);
        graphics_.round({right - size, top, right, top + size}, size / 2, palette_.link);
    }
}

void Window::paintScrollbar(const Pane& pane, const Frame& frame) {
    const RECT gutter{paneContent(pane).right, pane.area.top, pane.area.right, pane.area.bottom};
    const auto bar = scrollbarLayout(pane);
    const bool shown = !IsRectEmpty(&bar.track);
    const auto surface = shown ? palette_.window : frame.background;
    graphics_.fill(bounds(gutter), surface);
    if (!shown) return;
    const bool hot = PtInRect(&bar.track, input_.hover()) || input_.gesture().scrollbarPane == &pane;
    const bool pressed = input_.gesture().scrollbarPane == &pane && !input_.gesture().scrollbarPage;
    const bool focused = &pane == focus() && activated_ && GetFocus() == window_;
    const auto track = palette_.highContrast ? palette_.ink : hot ? palette_.hover : palette_.field;
    const auto ink = palette_.scrollThumb(hot, pressed, focused);
    auto lane = bar.track, thumb = bar.thumb;
    const auto inset = scale(2);
    InflateRect(&lane, -inset, 0);
    InflateRect(&thumb, -inset, 0);
    if (palette_.highContrast) graphics_.roundOutline(bounds(lane), static_cast<float>(inset), track);
    else graphics_.round(bounds(lane), static_cast<float>(inset), track);
    graphics_.round(bounds(thumb), static_cast<float>(inset), ink);
}

void Window::paintTabProgress(RECT tab, TerminalProgress progress, const ChromePalette& palette) {
    if (progress.state == TerminalProgress::None) return;
    auto bar = bounds(tab);
    if (palette.highContrast) {
        // Keep the progress track legible over the selected tab's highlight.
        auto backing = bar;
        backing.top = backing.bottom - scale(6);
        graphics_.fill(backing, palette.window);
    }
    bar.left += scale(5);
    bar.right -= scale(5);
    bar.bottom -= scale(2);
    bar.top = bar.bottom - scale(2);
    const float width = bar.right - bar.left;
    if (width <= 0) return;
    const auto track = palette.progressTrack;
    const auto color = palette.highContrast ? palette.focus :
        progress.state == TerminalProgress::Error ? palette.semantic.error :
        progress.state == TerminalProgress::Paused ? palette.semantic.warning : palette.ink;
    graphics_.fill(bar, track);
    if (progress.state == TerminalProgress::Indeterminate) {
        float position = .5f;
        if (animateProgress_ && !palette.highContrast) {
            const float phase = static_cast<float>(FrameScheduler::nowMs() % 1600) / 800.f;
            position = 1.f - std::abs(phase - 1.f);
            scheduler_.animate();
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

void Window::graphicsFailure() {
    graphics_.resetDevice();
    const auto delay = recovery_.failed(GetTickCount64());
    if (recovery_.preferSoftware()) graphics_.preferSoftware();
    scheduleFrameDeadline(std::chrono::milliseconds(delay));
}

void Window::compositeHeader(int width) {
    // Interactive and animated states never overwrite the stationary header.
    if (sizingWindow_ || input_.captionHot() >= 0 || input_.captionPressed() >= 0 ||
        (input_.hover().y >= 0 && input_.hover().y < header()) ||
        std::ranges::any_of(workspace_.tabs(), [](const Tab& tab) {
            return tab.progress.state == TerminalProgress::Indeterminate;
        })) {
        paintHeader(width);
        return;
    }
    if (headerDirty_ && std::ranges::any_of(workspace_.tabs(), [](const Tab& tab) { return tab.labelDirty(); }))
        layoutChrome(width);
    const bool update = !availableUpdate().empty();
    if (!graphics_.beginHeader(width, header(), headerDirty_ || headerUpdate_ != update)) return;
    headerDirty_ = false;
    paintHeader(width);
    graphics_.endHeader();
    headerUpdate_ = update;
}

void Window::paintHeader(int width) {
    const auto& palette = graphics_.composed() ? palette_ : systemChrome_;
    const auto chromeBackground = palette.window;
    const auto chromeText = palette.ink;
    const auto highlightText = palette.selectedInk;
    const auto muted = palette.muted;
    if (graphics_.composed() && !palette.highContrast) graphics_.clearHeader(width, header());
    else graphics_.fill(bounds({0, 0, width, header()}), chromeBackground);
    const auto chromeEdge = palette.edge;
    const float corner = static_cast<float>(scale(ChromeMetrics::panelRadius));
    const auto now = GetTickCount64();
    for (size_t i = 0; i < chrome_.tabs.size(); ++i) {
        const auto& tab = workspace_.tabs()[i];
        const auto& geometry = chrome_.tabs[i];
        if (IsRectEmpty(&geometry.hit)) continue;
        const auto& title = tab.displayTitle;
        const bool hovered = PtInRect(&geometry.hit, input_.hover()) != FALSE;
        const bool selected = i == workspace_.active();
        const auto colors = palette.tab(selected, hovered);
        const auto tabText = colors.ink;
        if (selected || (hovered && !palette.highContrast))
            graphics_.round(bounds(geometry.hit), corner, colors.fill);
        if (selected || (hovered && palette.highContrast))
            graphics_.roundOutline(bounds(geometry.hit), corner, colors.edge);
        auto rect = bounds(geometry.hit);
        rect.left += scale(ChromeMetrics::tabInset);
        rect.right = IsRectEmpty(&geometry.close) ? rect.right - scale(ChromeMetrics::tabInset) : static_cast<float>(geometry.close.left);
        if (rect.right - rect.left >= scale(50)) {
            const float x = std::floor(rect.left + 0.5f) + 0.5f;
            const float y = std::floor((rect.top + rect.bottom) / 2.f) + 0.5f;
            const auto ink = selected ? palette.tabGlyph : tabText;
            const bool paused = tab.progress.state == TerminalProgress::Paused;
            const bool error = tab.progress.state == TerminalProgress::Error;
            using Command = ProgramStatus::CommandState;
            const auto command = tab.progress.state == TerminalProgress::None ? tab.commandState() : Command::None;
            if (paused) {
                graphics_.fill({x + scale(3), y - scale(4), x + scale(5), y + scale(4)}, ink);
                graphics_.fill({x + scale(7), y - scale(4), x + scale(ChromeMetrics::tabInset), y + scale(4)}, ink);
            } else if (error || command == Command::Waiting) {
                graphics_.fill({x + scale(5), y - scale(5), x + scale(7), y + scale(1)}, ink);
                graphics_.fill({x + scale(5), y + scale(3), x + scale(7), y + scale(5)}, ink);
            } else if (command == Command::Snapshot || command == Command::Exited) {
                graphics_.roundOutline({x, y - scale(5), x + scale(11), y + scale(5)}, static_cast<float>(scale(1)), ink);
                if (command == Command::Snapshot)
                    graphics_.line(x + scale(2), y, x + scale(9), y, ink);
                else graphics_.fill({x + scale(3), y - scale(2), x + scale(8), y + scale(2)}, ink);
            } else if (command == Command::Succeeded && now < tab.successUntil) {
                const auto color = palette.highContrast ? tabText : palette.semantic.success;
                graphics_.line(x + scale(1), y, x + scale(5), y + scale(4), color);
                graphics_.line(x + scale(5), y + scale(4), x + scale(12), y - scale(4), color);
            } else if (command == Command::Failed) {
                const auto color = palette.highContrast ? tabText : palette.semantic.error;
                graphics_.line(x + scale(2), y - scale(4), x + scale(10), y + scale(4), color);
                graphics_.line(x + scale(2), y + scale(4), x + scale(10), y - scale(4), color);
            } else if (command == Command::Running) {
                graphics_.line(x + scale(3), y - scale(5), x + scale(11), y, ink);
                graphics_.line(x + scale(11), y, x + scale(3), y + scale(5), ink);
                graphics_.line(x + scale(3), y + scale(5), x + scale(3), y - scale(5), ink);
            } else {
                graphics_.roundOutline({x, y - scale(5), x + scale(12), y + scale(5)},
                                       static_cast<float>(scale(2)), ink);
                graphics_.line(x + scale(3), y - scale(2), x + scale(5), y, ink);
                graphics_.line(x + scale(5), y, x + scale(3), y + scale(2), ink);
                graphics_.line(x + scale(7), y + scale(2), x + scale(ChromeMetrics::tabInset), y + scale(2), ink);
            }
            rect.left += scale(19);
        }
        if (hasPendingNotification(*tab.root)) {
            const float y = (rect.top + rect.bottom) / 2;
            graphics_.round({rect.left, y - scale(3), rect.left + scale(6), y + scale(3)},
                            static_cast<float>(scale(3)), palette.highContrast ? tabText : palette.ink);
            rect.left += scale(10);
        }
        if (selected && headerFocus_ == HeaderFocus::Tabs)
            graphics_.roundOutline(bounds(geometry.hit), corner, palette.highContrast ? tabText : palette.focus);
        if (tabHints_ && i < 9 && shortcutFor(config_.shortcutStyle, bindings_, '1' + i, GHOSTTY_MODS_ALT) ==
            static_cast<ShortcutAction>(static_cast<size_t>(ShortcutAction::Tab1) + i)) {
            auto number = rect;
            number.right = number.left + scale(18);
            graphics_.round(number, static_cast<float>(scale(4)), palette.selected);
            graphics_.label(std::to_wstring(i + 1), number, palette.selectedInk, true);
            rect.left = number.right + scale(4);
        }
        graphics_.label(title, rect, tabText);
        // An encoding session can temporarily supply its previous label.
        if (tab.labelDirty()) headerDirty_ = true;
        paintTabProgress(geometry.hit, tab.progress, palette);
        if (!IsRectEmpty(&geometry.close) && (hovered || selected)) {
            const bool closeHovered = PtInRect(&geometry.close, input_.hover()) != FALSE;
            auto ink = palette.highContrast ? tabText : muted;
            if (closeHovered) {
                graphics_.round(bounds(geometry.close), static_cast<float>(scale(4)),
                                palette.highContrast && selected ? chromeBackground : palette.hover);
                if (palette.highContrast) ink = selected ? chromeText : highlightText;
            }
            float x = (geometry.close.left + geometry.close.right) / 2.f;
            float y = (geometry.close.top + geometry.close.bottom) / 2.f;
            float radius = static_cast<float>(scale(3));
            graphics_.line(x - radius, y - radius, x + radius, y + radius, ink);
            graphics_.line(x - radius, y + radius, x + radius, y - radius, ink);
        }
    }
    const bool plusHovered = PtInRect(&chrome_.plus, input_.hover()) != FALSE;
    const bool menuHovered = PtInRect(&chrome_.shellMenu, input_.hover()) != FALSE;
    if (plusHovered || menuHovered) {
        auto hover = bounds(plusHovered ? chrome_.plus : chrome_.shellMenu);
        hover.left += 1;
        hover.top += 1;
        hover.right -= 1;
        hover.bottom -= 1;
        graphics_.round(hover, static_cast<float>(scale(4)), palette.hover);
    }
    const auto controls = bounds({chrome_.plus.left, chrome_.plus.top, chrome_.shellMenu.right, chrome_.shellMenu.bottom});
    graphics_.roundOutline(controls, corner, chromeEdge);
    if (headerFocus_ == HeaderFocus::NewTab || headerFocus_ == HeaderFocus::Profiles)
        graphics_.roundOutline(bounds(headerFocus_ == HeaderFocus::NewTab ? chrome_.plus : chrome_.shellMenu),
                               corner, palette.highContrast ? palette.ink : palette.focus);
    const float divider = static_cast<float>(chrome_.shellMenu.left) + 0.5f;
    graphics_.line(divider, controls.top + scale(4), divider, controls.bottom - scale(4), chromeEdge);
    graphics_.icon(L'\uE710', bounds(chrome_.plus), plusHovered ? highlightText : muted);
    graphics_.icon(L'\uE70D', bounds(chrome_.shellMenu), menuHovered ? highlightText : muted);
    if (!availableUpdate().empty()) {
        const float x = static_cast<float>(chrome_.shellMenu.right - scale(6));
        const float y = static_cast<float>(chrome_.shellMenu.top + scale(6));
        const float dot = static_cast<float>(scale(2));
        graphics_.round({x - dot, y - dot, x + dot, y + dot}, dot,
                        palette.highContrast ? (menuHovered ? highlightText : chromeText) : palette.semantic.success);
    }
    graphics_.icon(L'\uE76B', bounds(chrome_.previous), muted);
    graphics_.icon(L'\uE76C', bounds(chrome_.next), muted);
    for (int i = 0; i < 3; ++i) {
        auto button = bounds(chrome_.caption[i]);
        const auto colors = palette.caption(CaptionHit[i] == HTCLOSE, input_.captionHot() == i,
                                            input_.captionPressed() == i && input_.captionHot() == i, activated_);
        if (input_.captionHot() == i) graphics_.fill(button, colors.fill);
        const auto& rect = chrome_.caption[i];
        drawCaptionGlyph(CaptionHit[i], i == 1 && IsZoomed(window_), (rect.left + rect.right) / 2,
            (rect.top + rect.bottom) / 2, scale(ChromeMetrics::glyphRadius), scale(ChromeMetrics::restoreOffset),
            [&](int x, int y, int endX, int endY) {
                graphics_.line(x + .5f, y + .5f, endX + .5f, endY + .5f, colors.ink);
            },
            [&](int left, int top, int right, int bottom) {
                graphics_.outline({left + .5f, top + .5f, right + .5f, bottom + .5f}, colors.ink);
            });
    }
}

void Window::paint(HDC dc) {
    scheduler_.beginPaint();
    RECT client{};
    GetClientRect(window_, &client);
    if (IsRectEmpty(&client)) return;
    const auto paintFallback = [&] {
        const auto previous = SetDCBrushColor(dc, winColor(palette_.panel));
        FillRect(dc, &client, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        SetDCBrushColor(dc, previous);
        if (recovery_.preferSoftware()) {
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, winColor(palette_.ink));
            constexpr wchar_t error[] = L"Graphics unavailable. Still Terminal is retrying.";
            TextOutW(dc, scale(14), header() + scale(12), error, ARRAYSIZE(error) - 1);
        }
    };
    if (recovery_.waiting(GetTickCount64())) {
        paintFallback();
        return;
    }
    if (!graphicsReady_) {
        graphicsReady_ = graphics_.initialize(window_, config_) && graphics_.setFont(points_, dpi_);
        if (graphicsReady_) layout();
    }
    Pane* backgroundPane = workspace_.tabs().empty() ? nullptr : workspace_.visibleRoot();
    while (backgroundPane && !backgroundPane->terminal) backgroundPane = backgroundPane->first.get();
    const bool benchmarking = benchmarkEnabled();
    const bool trace = benchmarking && benchmarkStagesEnabled();
    BenchmarkPaint timing;
    if (trace) timing.snapshotStart = benchmarkTick();
    const Frame* backgroundFrame = backgroundPane && backgroundPane->terminal->valid()
        ? &paneFrame(*backgroundPane) : nullptr;
    const auto background = backgroundFrame ? backgroundFrame->background : config_.background;
    if (benchmarking) timing.drawStart = benchmarkTick();
    if (!graphicsReady_ || !graphics_.begin(client.right, client.bottom, background)) {
        graphicsFailure();
        paintFallback();
        return;
    }
    using Layer = Graphics::Layer;
    if (graphics_.layered()) {
        graphics_.clearHeader(client.right, header());
        if (graphics_.beginLayer(Layer::Chrome, header())) {
            if (headerDirty_) layoutChrome(client.right);
            headerDirty_ = false;
            paintHeader(client.right);
            graphics_.endLayer(Layer::Chrome);
        }
    } else {
        compositeHeader(client.right);
    }
    const auto paintSearch = [&] {
        const auto& palette = palette_;
        const float corner = static_cast<float>(scale(ChromeMetrics::fieldRadius));
        const auto bottom = searchBar_.field().bottom + scale(6);
        graphics_.fill(bounds({0, header(), client.right, bottom}), palette.panel);
        const auto field = bounds(searchBar_.field());
        const auto colors = palette.editor(true, false, GetFocus() == searchBar_.input());
        graphics_.round(field, corner, colors.fill);
        graphics_.roundOutline(field, corner, colors.edge);
        graphics_.label(searchBar_.status(), bounds(searchBar_.result()), palette.muted);
    };
    if (!graphics_.layered() && searching()) paintSearch();
    const bool hadBlinkingText = std::exchange(hasBlinkingText_, false);
    if (!workspace_.tabs().empty())
        paintPane(*workspace_.visibleRoot(), backgroundPane, backgroundFrame);
    if (graphics_.layered() && !workspace_.tabs().empty() && !workspace_.visibleRoot()->terminal &&
        graphics_.beginLayer(Layer::Dividers, client.bottom)) {
        const auto visit = [&](auto&& self, const Pane& pane) -> void {
            if (pane.terminal) return;
            self(self, *pane.first);
            self(self, *pane.second);
            paintDivider(pane);
        };
        visit(visit, *workspace_.visibleRoot());
        graphics_.endLayer(Layer::Dividers);
    }
    const bool delayed = reaper_.delayed();
    const bool overlay = (delayed || searching()) && graphics_.beginLayer(Layer::Overlay, client.bottom);
    if (overlay && searching()) paintSearch();
    if (delayed) {
        const auto banner = bounds(sizeRect(0, client.bottom - scale(ChromeMetrics::compactHeight), client.right, scale(ChromeMetrics::compactHeight)));
        graphics_.fill(banner, palette_.panel);
        graphics_.label(L"A terminal session is taking longer than expected to close.", banner, palette_.ink);
    }
    if (overlay) graphics_.endLayer(Layer::Overlay);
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
    recovery_.presented();
    if (const auto retry = graphics_.imageRetryDelay()) scheduler_.request(retry);
    scheduleFrameDeadline(scheduler_.remaining(FrameScheduler::Clock::now()));
    if (benchmarking) recordBenchmarkFrame(backgroundPane, backgroundFrame, timing);
}

void Window::redrawPane(Pane& pane) {
    pane.needsSnapshot = true;
    redraw(Refresh::ChangedPanes);
}

void Window::redraw(Refresh refresh) {
    if (lifecycle_.retiring()) return;
#ifdef STILL_WINDOW_TESTS
    ++uiCounters_.redraws;
#endif
    if (refresh == Refresh::All) headerDirty_ = true;
    if (refresh == Refresh::All && !workspace_.tabs().empty())
        visitLeaves(*workspace_.visibleRoot(), [](Pane& pane) { pane.needsSnapshot = true; });
    InvalidateRect(window_, nullptr, FALSE);
    if (refresh != Refresh::Visual) queueAccessibility();
}

void Window::queueAccessibility() {
    if (accessibilityObserved_ && !accessibilityPending_ && !lifecycle_.retiring())
        accessibilityPending_ = SetTimer(window_, AccessibilityTimer, 100, nullptr) != 0;
}

void Window::updateAccessibility() {
    KillTimer(window_, AccessibilityTimer);
    accessibilityPending_ = false;
    if (lifecycle_.retiring()) return;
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
    for (size_t index = 0; index < workspace_.tabs().size(); ++index) {
        const auto& tab = workspace_.tabs()[index];
        auto& item = snapshot.items.emplace_back();
        item.kind = AccessibleItem::Tab;
        item.id = tab.id;
        item.name = L"Tab " + std::to_wstring(index + 1) + L": " + tab.displayTitle;
        item.status = tab.progress.state == TerminalProgress::None ? tab.details : progressStatus(tab.progress);
        if (hasPendingNotification(*tab.root)) item.name += L", attention requested";
        item.selected = index == workspace_.active();
        if (index < chrome_.tabs.size()) item.screen = screenRect(chrome_.tabs[index].hit);
    }
    if (workspace_.tabs().empty()) return;
    size_t number = 0;
    visitLeaves(*workspace_.visibleRoot(), [&](Pane& pane) {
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
