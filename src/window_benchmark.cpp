#include "window.h"

namespace still {
void Window::recordBenchmarkFrame(const Pane* backgroundPane, const Frame* backgroundFrame) {
    static bool firstFrame = false;
    if (backgroundFrame && backgroundPane->terminal->benchmarkStress()) {
        if (benchmark_.pending) {
            auto marker = std::wstring(L"STILL-INPUT-") + benchmark_.key;
            for (const auto& row : backgroundFrame->rows) {
                if (row.size() < marker.size()) continue;
                if (!std::equal(marker.begin(), marker.end(), row.begin(), [](wchar_t c, const Cell& cell) {
                    return cell.text.size() == 1 && cell.text.front() == c;
                })) continue;
                benchmarkEvent(L"stress-key-present");
                benchmark_.pending = false;
                benchmark_.key = benchmark_.key == L'a' ? L'b' : L'a';
                break;
            }
        }
        if (!benchmark_.pending) {
            const char key = static_cast<char>(benchmark_.key);
            const auto physical = key == 'a' ? GHOSTTY_KEY_A : GHOSTTY_KEY_B;
            benchmarkEvent(L"stress-key");
            benchmark_.pending = backgroundPane->terminal->key(physical, 0, GHOSTTY_KEY_ACTION_PRESS,
                                                              {&key, 1}) == PasteResult::Queued;
        }
    }
    if (!firstFrame) {
        firstFrame = true;
        benchmarkEvent(graphics_.software() ? L"frame-warp" : L"frame-hardware");
        bool matched = true;
        for (int i = 0; i < 3; ++i) {
            const auto& rect = chrome_.caption[i];
            POINT point{(rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2};
            ClientToScreen(window_, &point);
            if (handle(WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y)) != CaptionHit[i]) matched = false;
        }
        benchmarkEvent(matched ? L"caption-hit-test-ok" : L"caption-hit-test-mismatch");
        RECT outer{};
        POINT clientTop{};
        if (GetWindowRect(window_, &outer) && ClientToScreen(window_, &clientTop)) {
            const auto style = GetWindowLongPtrW(window_, GWL_STYLE);
            const bool singleBar = !(style & (WS_CAPTION | WS_SYSMENU)) &&
                                   clientTop.y == outer.top;
            benchmarkEvent(singleBar ? L"single-titlebar-ok" : L"single-titlebar-mismatch");
            if (!singleBar) {
                auto detail = L"titlebar-frame-inset-" + std::to_wstring(clientTop.y - outer.top) +
                              L"-expected-zero-style-" + std::to_wstring(style);
                benchmarkEvent(detail.c_str());
            }
        }
    }
    benchmarkEvent(L"present");
}

}
