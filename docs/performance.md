# Still Terminal performance report · Output tail latency

[简体中文](performance.zh-CN.md) · [Project home](../README.md)

[Startup](#startup) · [Rendering](#rendering) · [Input-to-display latency](#input-to-display-latency) · [Terminal comparison](#terminal-comparison) · [Reproduce](#reproduce)

On December 28, 2026 we compared the local `perf/output-tail` build with its baseline `41ba2bf`. The local x64 Release build carries the version string `0.0.2-beta.1` and includes additional changes. It uses MSVC 19.44.35230, Ghostty VT 1.1.0 and ConPTY 1.25.261109001.

In 25 alternating rounds, hardware **burst marker P95 fell from 34.19 to 25.62 ms**. Median throughput rose 3.6% to 73,975 lines/s. Median terminal CPU cycles increased 4.3%. With paced full-viewport output, Still hardware trailed Windows Terminal and Alacritty using the same ConPTY at P95.

| Environment | Configuration |
| --- | --- |
| OS | Windows 10 Pro 22H2 x64 (19045.6466) |
| CPU and memory | AMD Ryzen 9 6900HX (8 cores, 16 threads), 15.2 GiB visible to Windows |
| Graphics | AMD Radeon Graphics, driver 32.0.21045.35002 |
| Display | 1920 × 1080 at 144 Hz |
| Shell | PowerShell 7.7.1 from Microsoft Store (`pwsh.exe`) with `-NoLogo -NoProfile` |

## Startup

Each backend had two dedicated launches at 160 × 44 cells. Both observations appear in launch order. Timing starts before launch and ends at the first successful DXGI `Present` or when Still receives the PowerShell readiness marker over ConPTY. Two observations cannot establish startup tail latency.

| Backend | First frame (ms) | PowerShell ready (ms) |
| --- | ---: | ---: |
| Hardware | 224.13 / 85.07 | 640.28 / 490.84 |
| WARP | 40.88 / 42.47 | 479.67 / 467.62 |

## Rendering

Each workload ran twice per backend with Still launched directly at a 160 × 44 cell grid. After a warm-up frame, PowerShell sent 50 measured updates per run and waited for a successful `Present` for each update. The single-row workload rewrites the first row. Full-grid replaces text and backgrounds. The two scroll workloads append 120 or 3 lines per update.

| Workload | Backend | Updates/s, median | Update latency, median / P95 / P99 (ms) | Paint and present, median / P95 (ms) | Million CPU cycles/update, median | Text rows redrawn |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Single row | Hardware | 152.21 | 6.79 / 6.97 / 7.06 | 4.005 / 4.571 | 2.90 | 4.23% |
| Single row | WARP | 64.41 | 15.70 / 20.55 / 20.86 | 0.599 / 0.846 | 18.52 | 4.23% |
| Full grid | Hardware | 141.12 | 6.74 / 8.32 / 12.06 | 1.137 / 2.779 | 8.81 | 97.94% |
| Full grid | WARP | 64.17 | 15.89 / 20.36 / 20.64 | 1.223 / 1.530 | 129.23 | 100.00% |
| 120-line scroll | Hardware | 151.06 | 6.74 / 6.97 / 7.02 | 1.891 / 2.961 | 6.92 | 100.00% |
| 120-line scroll | WARP | 64.86 | 15.86 / 20.52 / 20.63 | 1.042 / 1.509 | 67.08 | 100.00% |
| 3-line scroll | Hardware | 151.16 | 6.78 / 7.02 / 7.08 | 3.587 / 4.182 | 4.77 | 13.14% |
| 3-line scroll | WARP | 64.22 | 15.76 / 20.31 / 20.48 | 0.750 / 0.972 | 20.55 | 13.14% |

Across 800 timed updates, the benchmark recorded 0 failed presents. Updates/s counts successful `Present` returns and can exceed the 144 Hz display refresh rate.

Update latency runs from the shell's write to the matching successful `Present`. Paint and present covers drawing through return from `Present` for frames that draw text rows. Latency percentiles pool updates or frames across runs. Updates per second and CPU cycles per update are medians across runs. CPU cycles cover all threads in Still. The redraw percentage shows how many pane rows were drawn across frames that drew text.

## Input-to-display latency

Each configuration contributed 100 measured keys at 160 × 44 cells. Still used five launches of 20 keys each. Other terminals ran in a separate block of ten launches of ten keys. Each launch included two warm-ups and a random 100–150 ms delay before each key.

Timing starts when Windows `SendInput` sends F8. PowerShell receives the key via `ReadKey` and switches a five-row band in the middle of the window between red and green. Timing ends when the desktop observer first reads the expected color. This includes terminal input handling, shell response, rendering, desktop composition and sampling overhead. It excludes physical keyboard and panel latency. No background output ran during the test.

| Terminal | Median (ms) | P95 (ms) | P99 (ms) |
| --- | ---: | ---: | ---: |
| Baseline hardware | 7.008 | 7.599 | 7.705 |
| Still hardware | 7.032 | 7.567 | 7.672 |
| Baseline WARP | 7.755 | 8.433 | 8.525 |
| Still WARP | 7.834 | 8.371 | 8.627 |
| Alacritty | 13.602 | 14.096 | 14.496 |
| Windows Terminal | 13.968 | 14.843 | 15.060 |
| Alacritty (Still ConPTY) | 7.064 | 7.767 | 7.961 |

### Input during continuous output

A separate local script injected F8 with `keybd_event` while the bottom of the window scrolled. Each version ran twice on hardware and four times on WARP. Samples clustered near 7 and 14 ms. On WARP the share within 10 ms fell from 52.3% to 47.3%, moving the median to the slower group. Compare versions within this test only.

| Configuration | Keys | Median (ms) | Mean (ms) | P95 (ms) | ≤ 10 ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Baseline hardware | 100 | 7.59 | 10.53 | 14.46 | 51.0% |
| Still hardware | 100 | 7.55 | 10.40 | 14.49 | 52.0% |
| Baseline WARP | 220 | 8.37 | 10.74 | 15.30 | 52.3% |
| Still WARP | 220 | 13.54 | 11.15 | 15.31 | 47.3% |

## Terminal comparison

Still hardware, Still WARP, Alacritty 0.17.0, and Windows Terminal 1.25.3551.0 launched directly at 160 × 44 cells on the same display with 12 pt Cascadia Mono. The script verified the grid at shell startup and before streaming. The additional Alacritty run used byte-identical copies of the ConPTY DLL and OpenConsole host pinned by Still. Both load paths were checked before each stream. PowerShell wrote 12,000 lines of 96-column colored text per run in batches of 120. The paced workloads requested an 8 ms sleep between batches. The burst workload wrote batches without a fixed delay.

The workload records PowerShell readiness by writing a file after reading the initial grid. The desktop observer samples for a band of colored cells across the center of the viewport. Throughput measures from the first stream write to the first observation of that marker. Marker latency measures from the final write to that same observation. CPU cycles cover the terminal process from the workload gate opening to marker detection, and working set is sampled when the marker appears. Windows Terminal starts in a fresh process for each run. Marker timing starts just before the final write and includes desktop composition and sampling (requested interval 5 ms). P95 uses nearest rank, so it equals the maximum for ten runs. Other columns show medians except run counts.

### Burst output before and after the change

| Terminal | Runs | Marker P50 / P95 (ms) | Lines/s | Million CPU cycles | Working set (MiB) | Shell ready (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Baseline hardware | 25 | 20.40 / 34.19 | 71389.48 | 189.09 | 61.40 | 459.51 |
| Still hardware | 25 | 13.87 / 25.62 | 73974.53 | 197.26 | 61.50 | 458.80 |
| Baseline WARP | 25 | 23.34 / 28.22 | 65168.51 | 829.45 | 60.50 | 455.35 |
| Still WARP | 25 | 15.39 / 25.84 | 68448.22 | 833.37 | 60.40 | 454.83 |

### Burst output across terminals

These three configurations shared 50 rounds in rotating order. Ten rounds included all five configurations and 40 included only these three. Still hardware’s P95 was 1.23 ms above Alacritty with matching ConPTY and 4.45 ms below Windows Terminal.

| Terminal | Runs | Marker P50 / P95 (ms) | Lines/s | Million CPU cycles | Working set (MiB) | Shell ready (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Still hardware | 50 | 12.65 / 21.48 | 74815.30 | 194.93 | 61.40 | 466.96 |
| Alacritty (Still ConPTY) | 50 | 11.57 / 20.25 | 69390.86 | 771.49 | 131.90 | 623.84 |
| Windows Terminal | 50 | 15.88 / 25.93 | 68588.76 | 275.06 | 105.80 | 737.08 |

Pooling all burst batches includes the rounds above and additional standalone launches. Sample counts and time windows differ.

| Terminal | Runs | Marker P50 / P95 (ms) | Lines/s | Million CPU cycles | Working set (MiB) | Shell ready (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Baseline hardware | 75 | 17.26 / 34.18 | 72070.77 | 190.58 | 62.30 | 457.73 |
| Still hardware | 100 | 13.55 / 24.68 | 73883.67 | 196.07 | 61.40 | 463.15 |
| Baseline WARP | 25 | 23.34 / 28.22 | 65168.51 | 829.45 | 60.50 | 455.35 |
| Still WARP | 35 | 14.13 / 25.84 | 68448.22 | 833.64 | 60.40 | 455.29 |
| Alacritty | 10 | 18.66 / 29.51 | 17870.39 | 2708.27 | 141.85 | 620.02 |
| Windows Terminal | 50 | 15.88 / 25.93 | 68588.76 | 275.06 | 105.80 | 737.08 |
| Alacritty (Still ConPTY) | 50 | 11.57 / 20.25 | 69390.86 | 771.49 | 131.90 | 623.84 |

### Paced output

The first ten hardware runs in each workload predate a change that restricted early WARP refreshes to bulk output. Hardware scheduling was unchanged. Only the later WARP results appear below.

#### Full viewport

| Terminal | Runs | Marker P50 / P95 (ms) | Lines/s | Million CPU cycles | Working set (MiB) | Shell ready (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Baseline hardware | 10 | 18.47 / 23.80 | 7577.11 | 722.17 | 61.65 | 457.91 |
| Still hardware | 50 | 16.67 / 24.08 | 7583.34 | 717.72 | 61.60 | 458.45 |
| Baseline WARP | 10 | 20.92 / 38.37 | 7525.92 | 5000.69 | 60.80 | 454.27 |
| Still WARP | 10 | 22.69 / 38.06 | 7526.34 | 4981.89 | 61.00 | 454.65 |
| Alacritty | 10 | 17.66 / 29.93 | 7470.89 | 3316.53 | 146.60 | 633.11 |
| Windows Terminal | 10 | 17.37 / 19.73 | 7568.93 | 973.69 | 105.40 | 729.87 |
| Alacritty (Still ConPTY) | 10 | 6.27 / 20.54 | 7620.85 | 1703.33 | 146.70 | 633.72 |

#### 40-row region

| Terminal | Runs | Marker P50 / P95 (ms) | Lines/s | Million CPU cycles | Working set (MiB) | Shell ready (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Baseline hardware | 10 | 18.32 / 31.99 | 7552.57 | 710.93 | 61.10 | 456.12 |
| Still hardware | 50 | 15.81 / 22.91 | 7582.37 | 718.55 | 61.30 | 461.09 |
| Baseline WARP | 10 | 24.39 / 38.66 | 7542.51 | 4560.16 | 60.95 | 452.25 |
| Still WARP | 10 | 24.45 / 38.13 | 7530.99 | 4582.70 | 60.65 | 453.26 |
| Alacritty | 10 | 17.72 / 19.91 | 1540.14 | 9548.73 | 115.00 | 633.68 |
| Windows Terminal | 10 | 21.07 / 22.34 | 7575.27 | 1024.68 | 105.35 | 736.59 |
| Alacritty (Still ConPTY) | 10 | 16.39 / 24.02 | 7586.57 | 1705.43 | 146.35 | 635.04 |

## Reproduce

Build x64 Release and run the benchmarks in an interactive Windows desktop session. Keep the window on the same display and leave the comparison windows unobstructed. [Benchmark and comparison commands](development.md#measure-startup-and-rendering)

Rendering used `-Count 2 -Updates 50 -Scenario Startup,Sparse,Full,Scroll,SmallScroll -TraceStages`. The comparison commands cover individual workloads. The local build rotations and continuous-output input probe require separate orchestration.
