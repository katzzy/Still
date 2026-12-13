#include "window.h"

#include <cwchar>

namespace still {
void Window::recordBenchmarkFrame(const Pane* backgroundPane, const Frame* backgroundFrame, const BenchmarkPaint& timing) {
    static bool firstFrame = false;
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
    if (!backgroundFrame || backgroundFrame->rows.empty() || !backgroundPane->terminal->benchmarkStress()) return;

    LARGE_INTEGER finished{};
    QueryPerformanceCounter(&finished);
    wchar_t event[128];
    const auto& row = backgroundFrame->rows.front();
    swprintf_s(event, L"workload-paint-%ls-%zu-%zu-%zu-%lld", graphics_.software() ? L"warp" : L"hardware",
               graphics_.paintedRows(), row.size(), backgroundFrame->rows.size(), finished.QuadPart - timing.drawStart);
    benchmarkEvent(event);

    constexpr std::wstring_view prefix = L"STILL-FRAME-";
    constexpr size_t digits = 4;
    if (row.size() < prefix.size() + digits ||
        !std::equal(prefix.begin(), prefix.end(), row.begin(), [](wchar_t c, const Cell& cell) {
            return cell.text.size() == 1 && cell.text.front() == c;
        })) return;

    int frame = 0;
    for (size_t i = prefix.size(); i < prefix.size() + digits; ++i) {
        const auto& text = row[i].text;
        if (text.size() != 1 || text.front() < L'0' || text.front() > L'9') return;
        frame = frame * 10 + (text.front() - L'0');
    }
    if (frame != benchmarkFrame_ + 1) return;
    if (timing.snapshotStart) {
        swprintf_s(event, L"workload-ui-%d-%lld-%lld-%lld-%lld-%lld", frame, timing.snapshotStart, timing.drawStart,
                   timing.drawEnd, timing.presentStart, timing.presentEnd);
        benchmarkEvent(event);
    }
    ULONG64 cycles = 0;
    QueryProcessCycleTime(GetCurrentProcess(), &cycles);
    swprintf_s(event, L"workload-frame-%d-%llu", frame, cycles);
    benchmarkEvent(event);
    benchmarkFrame_ = frame;
    backgroundPane->terminal->key(GHOSTTY_KEY_A, 0, GHOSTTY_KEY_ACTION_PRESS, "a");
}

}
