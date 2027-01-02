// Optional graphics-window experiment. Only immutable frames cross the thread boundary.
bool benchmarkRenderScheduling(const Config& config) {
    using Clock = std::chrono::steady_clock;
    const auto frames = [] {
        std::array<Frame, 2> pair;
        for (auto& frame : pair) {
            frame.background = 0x141b23;
            frame.rows.assign(44, std::vector<Cell>(160, Cell{L"A", 0xeeeeee, frame.background}));
            for (uint64_t i = 1; i <= 44; ++i) frame.rowStates.push_back({i});
        }
        pair[1].rows.back()[0].text = L"B";
        pair[1].rowStates.back().revision = 45;
        return pair;
    }();
    constexpr int warmup = 10, samples = 120;
    for (bool threaded : {false, true}) {
        HWND hwnd = CreateWindowExW(0, L"STATIC", nullptr, WS_POPUP, 0, 0, 1280, 720,
                                    nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!hwnd) return false;
        Win32Handle request(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        Win32Handle complete(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (!request || !complete) {
            DestroyWindow(hwnd);
            return false;
        }
        const auto render = [&](Graphics& graphics, int i) {
            if (i == 0 && !graphics.initialize(hwnd, config)) return false;
            const RECT area{0, 0, 160 * graphics.cellWidth(), 44 * graphics.cellHeight()};
            const auto& frame = frames[i % 2];
            if (!graphics.begin(area.right, area.bottom, frame.background)) return false;
            graphics.terminal(1, frame, area, 0, false, false, true);
            return graphics.end();
        };
        // DXGI can synchronously message the HWND owner during creation, presentation or teardown.
        const auto wait = [](HANDLE event) {
            while (MsgWaitForMultipleObjects(1, &event, FALSE, INFINITE, QS_SENDMESSAGE) == WAIT_OBJECT_0 + 1) {
                MSG message{};
                PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
            }
        };
        bool ok = true, software = false;
        std::array<double, samples> elapsed{};
        {
            Graphics local;
            std::jthread worker;
            if (threaded) {
                worker = std::jthread([&] {
                    const auto hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                    {
                        Graphics graphics;
                        for (int i = 0; i < warmup + samples; ++i) {
                            WaitForSingleObject(request.get(), INFINITE);
                            ok = SUCCEEDED(hr) && render(graphics, i);
                            software = graphics.software();
                            SetEvent(complete.get());
                            if (!ok) break;
                        }
                    }
                    if (SUCCEEDED(hr)) CoUninitialize();
                });
            }
            for (int i = 0; i < warmup + samples; ++i) {
                const auto start = Clock::now();
                if (threaded) {
                    SetEvent(request.get());
                    wait(complete.get());
                } else {
                    ok = render(local, i);
                    software = local.software();
                }
                if (!ok) break;
                if (i >= warmup)
                    elapsed[i - warmup] = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            }
            if (threaded) wait(worker.native_handle());
        }
        DestroyWindow(hwnd);
        if (!ok) return false;
        std::ranges::sort(elapsed);
        std::printf("render %s %s median %.3f ms p95 %.3f ms\n", software ? "WARP" : "hardware",
                    threaded ? "worker" : "UI", (elapsed[59] + elapsed[60]) / 2, elapsed[113]);
    }
    return true;
}
