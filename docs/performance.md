# Still Terminal 0.0.1 performance report

[简体中文](performance.zh-CN.md) · [Project home](../README.md)

[Startup](#startup) · [Rendering](#rendering) · [Alacritty comparison](#alacritty-comparison) · [Reproduce](#reproduce)

Measured on December 14, 2026 with Still Terminal 0.0.1 x64 Release. The application source was from commit `689e0eb`. The build used MSVC 19.44.35230, Ghostty VT 1.0.2, and ConPTY 1.25.261109001.

| Environment | Configuration |
| --- | --- |
| OS | Windows 10 Pro 22H2 x64 (19045.6466) |
| CPU and memory | AMD Ryzen 9 6900HX (8 cores, 16 threads), 15.2 GiB visible to Windows |
| Graphics | AMD Radeon Graphics, driver 32.0.21045.29003 |
| Display | GameViewer virtual display, 2800 × 1840 at 144 Hz |
| Shell | Windows PowerShell 5.1.19041.6456 with `-NoLogo -NoProfile` |

## Startup

Each backend ran 10 times at the default window size. Timing starts immediately before process launch. First frame ends at the first successful DXGI `Present`. PowerShell ready ends when Still receives the readiness marker over ConPTY. For 10 runs, the nearest-rank P95 is the maximum.

| Backend | First frame, median / P95 (ms) | PowerShell ready, median / P95 (ms) |
| --- | ---: | ---: |
| Hardware | 105.70 / 151.28 | 270.17 / 335.83 |
| WARP | 48.04 / 53.72 | 263.33 / 286.12 |

## Rendering

Each workload ran 10 times per backend with Still maximized to a 230 × 61 cell grid. After a warm-up frame, PowerShell sent 60 measured updates per run and waited for a successful `Present` for each update. The single-row workload rewrites the first row. Full-grid replaces text and backgrounds. The two scroll workloads append 120 or 3 lines per update.

| Workload | Backend | Updates/s, median | Update latency, median / P95 / P99 (ms) | Paint and present, median / P95 (ms) | Million CPU cycles/update, median | Text rows redrawn |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Single row | Hardware | 64.45 | 15.66 / 20.35 / 20.98 | 0.655 / 0.876 | 3.42 | 2.95% |
| Single row | WARP | 64.07 | 14.87 / 19.50 / 20.39 | 0.719 / 1.143 | 122.54 | 2.79% |
| Full grid | Hardware | 61.61 | 15.79 / 21.02 / 23.86 | 1.213 / 1.843 | 26.90 | 98.72% |
| Full grid | WARP | 38.19 | 25.59 / 33.34 / 41.61 | 2.009 / 4.247 | 757.76 | 73.85% |
| 120-line scroll | Hardware | 64.08 | 15.64 / 20.86 / 21.48 | 0.982 / 1.438 | 14.06 | 100.00% |
| 120-line scroll | WARP | 60.25 | 15.24 / 22.85 / 28.90 | 1.326 / 2.289 | 268.12 | 98.62% |
| 3-line scroll | Hardware | 64.34 | 15.46 / 20.63 / 21.30 | 0.758 / 1.088 | 7.98 | 9.57% |
| 3-line scroll | WARP | 64.06 | 14.93 / 20.16 / 21.17 | 1.310 / 1.877 | 251.04 | 98.36% |

Across 4,800 timed updates, the benchmark recorded 0 failed presents. For 3-line scrolling, hardware and WARP redrew 9.57% and 98.36% of text rows, respectively.

Update latency runs from the shell's write to the matching successful `Present`. Paint and present covers drawing through return from `Present` for frames that draw text rows. Latency percentiles pool updates or frames across runs. Updates per second and CPU cycles per update are medians across runs. CPU cycles cover all threads in Still. The redraw percentage shows how many pane rows were drawn across frames that drew text.

## Alacritty comparison

Still hardware, Still WARP, and Alacritty 0.17.0 ran on the same display. The script matched and verified a 251 × 68 grid with 12 pt Consolas. Each terminal ran 10 times per workload with rotating launch order. PowerShell wrote 12,000 colored lines at 96 columns. Paced runs requested an 8 ms sleep between 120-line batches. The burst run skipped those sleeps.

PowerShell readiness is measured when the workload script writes its ready file. The desktop observer samples for the final clear-screen color marker. Throughput measures from the first stream write to the first observation of that marker. Marker latency measures from the final write to that same observation. CPU cycles and working set cover the terminal process.

| Workload | Terminal | PowerShell ready, median (ms) | Lines/s, median | Marker latency P95 (ms) | Million CPU cycles, median | Working set, median (MiB) |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 40-row region, paced | Still hardware | 331.43 | 7510.28 | 37.49 | 1227.40 | 81.0 |
| 40-row region, paced | Still WARP | 263.97 | 7475.03 | 33.59 | 15393.91 | 105.0 |
| 40-row region, paced | Alacritty | 483.62 | 839.56 | 25.57 | 18830.50 | 155.1 |
| Full viewport, paced | Still hardware | 326.68 | 7500.15 | 38.16 | 1206.34 | 81.2 |
| Full viewport, paced | Still WARP | 263.07 | 7476.10 | 39.68 | 16959.43 | 106.3 |
| Full viewport, paced | Alacritty | 482.17 | 6541.33 | 24.83 | 4572.45 | 204.8 |
| Full viewport, burst | Still hardware | 295.89 | 67898.37 | 36.93 | 549.86 | 81.3 |
| Full viewport, burst | Still WARP | 254.10 | 53388.58 | 34.86 | 2583.29 | 105.8 |
| Full viewport, burst | Alacritty | 477.81 | 14878.50 | 25.49 | 3529.09 | 204.3 |

## Reproduce

Build x64 Release and run the benchmarks in an interactive Windows desktop session. Keep the window on the same display and leave the comparison windows unobstructed. [Benchmark and comparison commands](development.md#measure-startup-and-rendering)
