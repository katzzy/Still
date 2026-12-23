# Still Terminal 0.0.2-alpha.7 performance report

[简体中文](performance.zh-CN.md) · [Project home](../README.md)

[Startup](#startup) · [Rendering](#rendering) · [Input-to-display latency](#input-to-display-latency) · [Terminal comparison](#terminal-comparison) · [Reproduce](#reproduce)

Measured on December 23, 2026 with Still Terminal 0.0.2-alpha.7 x64 Release built from `b42b9a0` with the version bump. The build used MSVC 19.44.35230, Ghostty VT 1.1.0, and ConPTY 1.25.261109001.

| Environment | Configuration |
| --- | --- |
| OS | Windows 10 Pro 22H2 x64 (19045.6466) |
| CPU and memory | AMD Ryzen 9 6900HX (8 cores, 16 threads), 15.2 GiB visible to Windows |
| Graphics | AMD Radeon Graphics, driver 32.0.21045.35002 |
| Display | 1920 × 1080 at 144 Hz |
| Shell | PowerShell 7.7.1 from Microsoft Store (`pwsh.exe`) with `-NoLogo -NoProfile` |

## Startup

Each backend launched 10 times at 160 × 44 cells. Timing starts immediately before process launch. First frame ends at the first successful DXGI `Present`. PowerShell ready ends when Still receives the readiness marker over ConPTY. For 10 runs, the nearest-rank P95 is the maximum.

| Backend | First frame, median / P95 (ms) | PowerShell ready, median / P95 (ms) |
| --- | ---: | ---: |
| Hardware | 82.00 / 86.34 | 461.89 / 484.15 |
| WARP | 41.66 / 45.81 | 467.88 / 487.79 |

## Rendering

Each workload ran 10 times per backend with Still launched directly at a 160 × 44 cell grid. After a warm-up frame, PowerShell sent 60 measured updates per run and waited for a successful `Present` for each update. The single-row workload rewrites the first row. Full-grid replaces text and backgrounds. The two scroll workloads append 120 or 3 lines per update.

| Workload | Backend | Updates/s, median | Update latency, median / P95 / P99 (ms) | Paint and present, median / P95 (ms) | Million CPU cycles/update, median | Text rows redrawn |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Single row | Hardware | 126.70 | 8.23 / 8.99 / 9.16 | 0.562 / 0.821 | 2.93 | 3.09% |
| Single row | WARP | 64.33 | 15.67 / 20.30 / 20.54 | 0.609 / 0.943 | 18.43 | 3.74% |
| Full grid | Hardware | 106.43 | 9.39 / 10.65 / 11.96 | 1.115 / 1.587 | 9.05 | 97.93% |
| Full grid | WARP | 64.14 | 15.84 / 20.63 / 21.05 | 1.212 / 1.525 | 130.24 | 99.77% |
| 120-line scroll | Hardware | 110.03 | 9.18 / 11.04 / 16.68 | 1.025 / 1.540 | 7.60 | 100.00% |
| 120-line scroll | WARP | 63.67 | 15.93 / 20.62 / 21.20 | 1.046 / 1.443 | 66.27 | 100.00% |
| 3-line scroll | Hardware | 119.31 | 8.89 / 9.71 / 10.16 | 0.774 / 1.211 | 5.10 | 12.69% |
| 3-line scroll | WARP | 64.31 | 15.76 / 20.43 / 20.82 | 0.752 / 1.112 | 20.45 | 12.84% |

Across 4,800 timed updates, the benchmark recorded 0 failed presents.

Update latency runs from the shell's write to the matching successful `Present`. Paint and present covers drawing through return from `Present` for frames that draw text rows. Latency percentiles pool updates or frames across runs. Updates per second and CPU cycles per update are medians across runs. CPU cycles cover all threads in Still. The redraw percentage shows how many pane rows were drawn across frames that drew text.

## Input-to-display latency

Each of the five configurations launched 10 times in rotating order at 160 × 44 cells. Each launch included two warm-ups and 20 measured keys with a random 100–150 ms pause before each key. The table pools 200 samples per configuration.

Timing starts when Windows `SendInput` sends F8. PowerShell receives the key via `ReadKey` and switches a five-row band in the middle of the window between red and green. Timing ends when the desktop observer first reads the expected color. This includes terminal input handling, shell response, rendering, desktop composition and sampling overhead. It excludes physical keyboard and panel latency. No background output ran during the test.

| Terminal | Median (ms) | P95 (ms) | P99 (ms) |
| --- | ---: | ---: | ---: |
| Still hardware | 6.949 | 7.445 | 7.585 |
| Still WARP | 7.782 | 8.349 | 8.564 |
| Alacritty | 13.585 | 14.144 | 14.385 |
| Windows Terminal | 13.768 | 14.604 | 14.794 |
| Alacritty (Still ConPTY) | 7.031 | 7.509 | 7.591 |

Alacritty’s median input-to-display latency fell from 13.585 ms to 7.031 ms with Still’s ConPTY, within 0.082 ms of Still hardware at 6.949 ms. The ConPTY version matters when comparing terminals.

## Terminal comparison

Still hardware, Still WARP, Alacritty 0.17.0, and Windows Terminal 1.25.3131.0 launched directly at 160 × 44 cells on the same display with 12 pt Cascadia Mono. The script verified the grid at shell startup and before streaming. The additional Alacritty run used byte-identical copies of the ConPTY DLL and OpenConsole host pinned by Still. Both load paths were checked before each stream. Each configuration ran 10 times per workload with rotating launch order. PowerShell wrote 12,000 lines of 96-column colored text per run in batches of 120. The paced workloads requested an 8 ms sleep between batches. The burst workload wrote batches without a fixed delay.

The workload records PowerShell readiness by writing a file after reading the initial grid. The desktop observer samples for a band of colored cells across the center of the viewport. Throughput measures from the first stream write to the first observation of that marker. Marker latency measures from the final write to that same observation. CPU cycles cover the terminal process from the workload gate opening to marker detection, and working set is sampled when the marker appears. Windows Terminal starts in a fresh process for each run.

| Workload | Terminal | PowerShell ready, median (ms) | Lines/s, median | Marker latency P95 (ms) | Million CPU cycles, median | Working set, median (MiB) |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 40-row region, paced | Still hardware | 448.91 | 7565.49 | 23.61 | 759.02 | 59.0 |
| 40-row region, paced | Still WARP | 445.85 | 7577.47 | 38.14 | 4822.05 | 61.1 |
| 40-row region, paced | Alacritty | 609.91 | 1554.40 | 23.97 | 9300.47 | 113.7 |
| 40-row region, paced | Windows Terminal | 718.59 | 7586.89 | 23.92 | 1027.86 | 105.4 |
| 40-row region, paced | Alacritty (Still ConPTY) | 610.08 | 7603.26 | 20.17 | 1702.92 | 145.2 |
| Full viewport, paced | Still hardware | 447.04 | 7565.58 | 33.66 | 734.75 | 59.2 |
| Full viewport, paced | Still WARP | 447.52 | 7522.36 | 40.95 | 5045.23 | 60.9 |
| Full viewport, paced | Alacritty | 608.83 | 7483.27 | 22.82 | 3323.76 | 145.1 |
| Full viewport, paced | Windows Terminal | 714.96 | 7605.32 | 24.00 | 981.38 | 105.4 |
| Full viewport, paced | Alacritty (Still ConPTY) | 612.94 | 7575.34 | 22.47 | 1703.31 | 145.3 |
| Full viewport, burst | Still hardware | 451.98 | 68214.26 | 33.51 | 196.42 | 59.5 |
| Full viewport, burst | Still WARP | 452.69 | 64159.52 | 32.47 | 823.06 | 60.7 |
| Full viewport, burst | Alacritty | 613.55 | 17867.56 | 30.82 | 2692.76 | 141.9 |
| Full viewport, burst | Windows Terminal | 718.24 | 69436.27 | 27.31 | 268.72 | 105.8 |
| Full viewport, burst | Alacritty (Still ConPTY) | 610.61 | 68170.28 | 23.44 | 771.81 | 131.8 |

Compared with the [alpha.4 report](https://github.com/katzzy/Still/blob/b42b9a0dceae64a4935777b9c801a3c2c991c355/docs/performance.md), Still hardware’s median full-viewport burst throughput rose from 60,387 to 68,214 lines/s. Marker P95 changed from 33.44 ms to 33.51 ms. The two measurements took place on different dates. We did not rerun the older build alongside this one.

## Reproduce

Build x64 Release and run the benchmarks in an interactive Windows desktop session. Keep the window on the same display and leave the comparison windows unobstructed. [Benchmark and comparison commands](development.md#measure-startup-and-rendering)
