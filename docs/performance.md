# Still Terminal 0.0.2-alpha.4 performance report

[简体中文](performance.zh-CN.md) · [Project home](../README.md)

[Startup](#startup) · [Rendering](#rendering) · [Terminal comparison](#terminal-comparison) · [Reproduce](#reproduce)

Measured on December 18, 2026 with Still Terminal 0.0.2-alpha.4 x64 Release built from `c5a8c33` with the startup sizing change applied. The build used MSVC 19.44.35230, Ghostty VT 1.1.0, and ConPTY 1.25.261109001.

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
| Hardware | 109.27 / 136.08 | 525.00 / 584.91 |
| WARP | 62.88 / 65.83 | 527.41 / 595.79 |

## Rendering

Each workload ran 10 times per backend with Still launched directly at a 160 × 44 cell grid. After a warm-up frame, PowerShell sent 60 measured updates per run and waited for a successful `Present` for each update. The single-row workload rewrites the first row. Full-grid replaces text and backgrounds. The two scroll workloads append 120 or 3 lines per update.

| Workload | Backend | Updates/s, median | Update latency, median / P95 / P99 (ms) | Paint and present, median / P95 (ms) | Million CPU cycles/update, median | Text rows redrawn |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Single row | Hardware | 64.41 | 19.55 / 20.39 / 20.89 | 0.573 / 0.946 | 3.13 | 3.90% |
| Single row | WARP | 64.37 | 19.32 / 20.43 / 20.89 | 0.596 / 0.896 | 17.85 | 3.90% |
| Full grid | Hardware | 64.17 | 19.33 / 20.77 / 21.36 | 1.003 / 1.364 | 16.46 | 100.00% |
| Full grid | WARP | 63.56 | 19.29 / 20.77 / 27.83 | 1.234 / 1.607 | 140.41 | 99.57% |
| 120-line scroll | Hardware | 64.06 | 19.38 / 20.86 / 21.36 | 0.950 / 1.292 | 12.01 | 100.00% |
| 120-line scroll | WARP | 63.54 | 19.14 / 20.60 / 22.39 | 1.093 / 1.445 | 86.95 | 97.73% |
| 3-line scroll | Hardware | 64.18 | 19.55 / 20.86 / 21.36 | 0.720 / 0.996 | 5.81 | 12.84% |
| 3-line scroll | WARP | 64.31 | 19.07 / 20.52 / 20.88 | 1.193 / 1.509 | 77.16 | 97.73% |

Across 4,800 timed updates, the benchmark recorded 0 failed presents.

Update latency runs from the shell's write to the matching successful `Present`. Paint and present covers drawing through return from `Present` for frames that draw text rows. Latency percentiles pool updates or frames across runs. Updates per second and CPU cycles per update are medians across runs. CPU cycles cover all threads in Still. The redraw percentage shows how many pane rows were drawn across frames that drew text.

## Terminal comparison

Still hardware, Still WARP, Alacritty 0.17.0, and Windows Terminal 1.25.3131.0 launched directly at 160 × 44 cells on the same display with 12 pt Cascadia Mono. The script verified the grid at shell startup and before streaming. The additional Alacritty run used byte-identical copies of the ConPTY DLL and OpenConsole host pinned by Still. Both load paths were checked before each stream. Each configuration ran 10 times per workload with rotating launch order. PowerShell wrote 12,000 lines of 96-column colored text per run in batches of 120. The paced workloads requested an 8 ms sleep between batches. The burst workload wrote batches without a fixed delay.

The workload records PowerShell readiness by writing a file after reading the initial grid. The desktop observer samples for a band of colored cells across the center of the viewport. Throughput measures from the first stream write to the first observation of that marker. Marker latency measures from the final write to that same observation. CPU cycles cover the terminal process from the workload gate opening to marker detection, and working set is sampled when the marker appears. Windows Terminal starts in a fresh process for each run.

| Workload | Terminal | PowerShell ready, median (ms) | Lines/s, median | Marker latency P95 (ms) | Million CPU cycles, median | Working set, median (MiB) |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 40-row region, paced | Still hardware | 510.50 | 7499.30 | 40.56 | 958.02 | 64.1 |
| 40-row region, paced | Still WARP | 500.21 | 7517.52 | 30.05 | 5130.14 | 63.5 |
| 40-row region, paced | Alacritty | 673.55 | 1551.17 | 26.39 | 9572.25 | 116.9 |
| 40-row region, paced | Windows Terminal | 774.91 | 7551.74 | 23.99 | 1072.65 | 100.7 |
| 40-row region, paced | Alacritty (Still ConPTY) | 679.35 | 7571.23 | 14.09 | 1740.47 | 148.3 |
| Full viewport, paced | Still hardware | 529.67 | 7501.12 | 35.17 | 980.91 | 63.8 |
| Full viewport, paced | Still WARP | 500.31 | 7470.23 | 40.72 | 4877.31 | 64.0 |
| Full viewport, paced | Alacritty | 669.13 | 7428.91 | 23.68 | 3419.70 | 148.5 |
| Full viewport, paced | Windows Terminal | 768.34 | 7541.22 | 28.86 | 1037.27 | 100.7 |
| Full viewport, paced | Alacritty (Still ConPTY) | 676.45 | 7553.38 | 14.31 | 1747.95 | 148.7 |
| Full viewport, burst | Still hardware | 526.14 | 60386.64 | 33.44 | 573.29 | 63.8 |
| Full viewport, burst | Still WARP | 509.28 | 54367.38 | 34.20 | 1358.20 | 63.9 |
| Full viewport, burst | Alacritty | 675.43 | 16848.26 | 27.29 | 2866.66 | 146.0 |
| Full viewport, burst | Windows Terminal | 794.40 | 65328.92 | 23.19 | 288.64 | 101.1 |
| Full viewport, burst | Alacritty (Still ConPTY) | 680.95 | 64501.54 | 20.00 | 826.92 | 135.5 |

With Still's ConPTY, Alacritty's median throughput rose from 1,551 to 7,571 lines/s in the paced 40-row workload and from 16,848 to 64,502 lines/s in the full-viewport burst. The paced full-viewport results were within about 2% across all five configurations.

## Reproduce

Build x64 Release and run the benchmarks in an interactive Windows desktop session. Keep the window on the same display and leave the comparison windows unobstructed. [Benchmark and comparison commands](development.md#measure-startup-and-rendering)
