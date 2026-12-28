# Still Terminal 0.0.2 performance report

[简体中文](performance.zh-CN.md) · [Project home](../README.md)

[Startup](#startup) · [Rendering](#rendering) · [Input-to-display latency](#input-to-display-latency) · [Terminal comparison](#terminal-comparison) · [Reproduce](#reproduce)

Measured on December 28, 2026 with the Still 0.0.2 x64 Release build from commit `0d54d73`. The release retest covers both renderers, input with and without background output, and three streaming workloads. [Earlier output-tail study](https://github.com/katzzy/Still/blob/0cd0ef2/docs/performance.md)

Still hardware recorded **7.38 ms P95** for idle input-to-display latency and **21.57 ms P95** for burst marker latency, with median throughput of 74,805 lines/s. Its paced marker P95 was 22.56 ms for the full viewport and 25.20 ms for the 40-row region.

| Environment | Configuration |
| --- | --- |
| OS | Windows 10 Pro 22H2 x64 (19045.6466) |
| CPU and memory | AMD Ryzen 9 6900HX (8 cores, 16 threads), 15.2 GiB visible to Windows |
| Graphics and display | AMD Radeon Graphics, driver 32.0.21045.35002, 1920 × 1080 at 144 Hz |
| Toolchain and dependencies | MSVC 19.44.35230, Ghostty VT 1.1.0, ConPTY 1.25.261109001 |
| Shell | PowerShell 7.7.1 from Microsoft Store with `-NoLogo -NoProfile` |

## Startup

Each renderer had ten dedicated launches at 160 × 44 cells. Timing starts before launch and ends at the first successful DXGI `Present` or when Still receives the PowerShell readiness marker over ConPTY. P95 is the slowest of the ten launches.

| Backend | First frame P50 / P95 (ms) | PowerShell ready P50 / P95 (ms) |
| --- | ---: | ---: |
| Hardware | 81.04 / 124.49 | 469.39 / 541.43 |
| WARP | 42.43 / 43.59 | 468.70 / 486.22 |

## Rendering

Each workload ran ten times per renderer. After a warm-up frame, PowerShell sent 60 measured updates per run and waited for a successful `Present` for each update. The single-row workload rewrites the first row. Full-grid replaces text and backgrounds. The scroll workloads append 120 or 3 lines per update.

| Workload | Backend | Updates/s P50 | Update P50 / P95 / P99 (ms) | Paint and present P50 / P95 (ms) | Million CPU cycles/update P50 | Text rows redrawn |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Single row | Hardware | 149.72 | 6.78 / 7.01 / 7.12 | 4.043 / 4.578 | 2.86 | 3.90% |
| Single row | WARP | 64.39 | 15.64 / 20.50 / 20.87 | 0.586 / 0.824 | 17.15 | 3.90% |
| Full grid | Hardware | 138.38 | 6.83 / 9.15 / 13.67 | 1.173 / 3.303 | 8.98 | 97.55% |
| Full grid | WARP | 63.42 | 15.83 / 21.08 / 23.70 | 1.251 / 1.602 | 130.25 | 99.46% |
| 120-line scroll | Hardware | 147.41 | 6.76 / 7.05 / 13.99 | 1.704 / 3.570 | 7.09 | 100.00% |
| 120-line scroll | WARP | 64.42 | 15.85 / 20.89 / 21.57 | 1.075 / 1.393 | 66.56 | 100.00% |
| 3-line scroll | Hardware | 149.75 | 6.78 / 6.99 / 7.07 | 3.601 / 4.277 | 4.77 | 12.84% |
| 3-line scroll | WARP | 64.17 | 15.64 / 20.88 / 21.33 | 0.752 / 1.023 | 20.04 | 12.84% |

Across 4,800 timed updates, the benchmark recorded 0 failed presents. Update latency runs from the shell's write to the matching successful `Present`. Paint and present covers draws that repaint text through the return from `Present`. Latency percentiles pool updates or frames within each workload and renderer. Updates/s and CPU cycles per update are medians across runs. CPU cycles cover all Still threads. Text rows redrawn is the share of pane rows drawn across frames that repaint text. Updates/s counts successful `Present` returns and can exceed the panel refresh rate.

## Input-to-display latency

Each configuration contributed 100 measured keys across ten launches, with two warm-up keys per launch and a random 100–150 ms delay before each key. Windows `SendInput` sends F8, PowerShell receives it via `ReadKey`, and a five-row band changes color. The measurement ends when the desktop observer first reads the expected color. It includes the shell response, rendering, desktop composition and sampling overhead. Physical keyboard and panel latency are outside the measurement.

| Terminal | P50 (ms) | P95 (ms) | P99 (ms) |
| --- | ---: | ---: | ---: |
| Still (hardware) | 7.037 | 7.381 | 7.523 |
| Still (WARP) | 7.768 | 8.369 | 8.489 |
| Alacritty | 13.692 | 14.269 | 14.535 |
| Windows Terminal | 13.840 | 14.508 | 14.920 |
| Alacritty (Still ConPTY) | 7.107 | 7.621 | 7.714 |

### Input during continuous output

A separate local probe injected F8 with `keybd_event` while a PowerShell thread job rewrote the bottom eight rows with a requested 2 ms sleep between writes. It recorded the transition to green and reset the marker after each sample. Each renderer ran four launches with two warm-ups and 55 measured keys per launch. The probe requested a random 150–220 ms pause before each key. Compare renderers within this probe because its input and sampling paths differ from the idle comparison.

| Backend | Keys | P50 (ms) | Mean (ms) | P95 (ms) | P99 (ms) | ≤ 10 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Hardware | 220 | 7.425 | 10.365 | 14.496 | 27.811 | 55.9% |
| WARP | 220 | 14.126 | 11.469 | 15.137 | 15.472 | 42.7% |

## Terminal comparison

Still, Alacritty 0.17.0, and Windows Terminal 1.25.3551.0 used 12 pt Cascadia Mono at 160 × 44 cells on the same display. Alacritty also ran with byte-identical copies of the ConPTY DLL and OpenConsole host pinned by Still, with both module paths verified before each stream. All five configurations ran once per round in rotating order.

PowerShell wrote 12,000 lines of 96-column colored text in batches of 120. Burst used no fixed delay. Paced output requested an 8 ms sleep between batches. Throughput runs from the first stream write until the desktop observer detects the final marker. Marker latency starts immediately before the final write and includes composition and pixel sampling, with a requested 5 ms sampling interval. CPU cycles cover the terminal process from the workload gate to marker detection. The working set is sampled at detection. Shell readiness is measured from launch until PowerShell writes the startup grid to a file. Windows Terminal starts in a fresh process for each run.

Throughput, CPU cycles, working set, and shell readiness are medians. The nearest-rank P95 is observation 24 of 25 in the burst workload and the maximum of ten in each paced workload. The streaming comparison recorded 0 marker retries across all configurations.

### Burst output

| Terminal | Runs | Marker P50 / P95 (ms) | Lines/s | Million CPU cycles | Working set (MiB) | Shell ready (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Still (hardware) | 25 | 13.05 / 21.57 | 74804.57 | 196.57 | 61.30 | 463.61 |
| Still (WARP) | 25 | 15.30 / 20.02 | 67831.48 | 845.26 | 60.40 | 457.16 |
| Alacritty | 25 | 18.63 / 27.03 | 17830.40 | 2711.62 | 141.90 | 623.14 |
| Windows Terminal | 25 | 16.77 / 27.53 | 67829.95 | 277.30 | 105.90 | 736.51 |
| Alacritty (Still ConPTY) | 25 | 13.72 / 23.17 | 68983.75 | 773.11 | 131.90 | 626.49 |

### Paced output, full viewport

| Terminal | Runs | Marker P50 / P95 (ms) | Lines/s | Million CPU cycles | Working set (MiB) | Shell ready (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Still (hardware) | 10 | 16.24 / 22.56 | 7557.61 | 715.47 | 61.40 | 462.51 |
| Still (WARP) | 10 | 28.41 / 35.02 | 7526.74 | 4979.09 | 61.00 | 460.12 |
| Alacritty | 10 | 17.16 / 31.32 | 7475.55 | 3345.13 | 145.45 | 626.36 |
| Windows Terminal | 10 | 17.14 / 22.26 | 7581.57 | 993.66 | 105.40 | 735.83 |
| Alacritty (Still ConPTY) | 10 | 15.89 / 20.73 | 7570.01 | 1714.68 | 145.35 | 627.24 |

### Paced output, 40-row region

| Terminal | Runs | Marker P50 / P95 (ms) | Lines/s | Million CPU cycles | Working set (MiB) | Shell ready (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Still (hardware) | 10 | 16.36 / 25.20 | 7572.50 | 724.38 | 61.10 | 464.00 |
| Still (WARP) | 10 | 26.72 / 33.13 | 7517.62 | 4687.99 | 60.80 | 461.54 |
| Alacritty | 10 | 15.79 / 28.79 | 1524.83 | 9873.13 | 113.80 | 625.78 |
| Windows Terminal | 10 | 17.20 / 21.37 | 7581.12 | 1022.50 | 105.35 | 739.09 |
| Alacritty (Still ConPTY) | 10 | 10.58 / 19.69 | 7584.27 | 1715.88 | 145.20 | 629.12 |

## Reproduce

Build x64 Release and run from the repository root in an interactive Windows desktop session. Keep the comparison windows unobstructed and on the same display. [Benchmark prerequisites](development.md#measure-startup-and-rendering)

```powershell
.\scripts\benchmark.ps1 -Count 10 -Updates 60 -Scenario Startup,Sparse,Full,Scroll,SmallScroll -TraceStages -OutputFile build\performance.json
.\scripts\compare-terminals.ps1 -Count 10 -InputSamples 10 -IncludeSharedConpty -OutputFile build\comparison-input.json
.\scripts\compare-terminals.ps1 -Count 25 -Batches 100 -IncludeSharedConpty -FullViewport -BatchDelayMs 0 -OutputFile build\comparison-burst.json
.\scripts\compare-terminals.ps1 -Count 10 -Batches 100 -IncludeSharedConpty -FullViewport -OutputFile build\comparison-viewport.json
.\scripts\compare-terminals.ps1 -Count 10 -Batches 100 -IncludeSharedConpty -OutputFile build\comparison-region.json
```

The continuous-output input measurement uses the separate desktop probe described above. For the idle input run, a local copy of the comparison script used a foreground activation helper before sending keys. It kept the workload, `SendInput` timestamps, and desktop sampling from the repository script.
