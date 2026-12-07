# Still Terminal performance report

[简体中文](performance.zh-CN.md)

Measured on December 7, 2026, with the Still Terminal 0.4.2 x64 Release working tree based on `d9bdfe7`, using MSVC 19.44.35230, Ghostty VT 1.0.2, and ConPTY 1.25.261109001.

| Environment | Configuration |
| --- | --- |
| OS | Windows 10 Pro 22H2 x64 (19045.6466) |
| CPU and memory | AMD Ryzen 9 6900HX (8 cores, 16 threads), 15.2 GiB of physical memory visible to Windows |
| Hardware graphics | AMD Radeon Graphics, driver 32.0.21045.29003 |
| Shell | System Windows PowerShell 5.1.19041.6456, started with `-NoLogo -NoProfile` |

## Rendering

Each scenario used 10 launches per backend with the order alternating between pairs. Still used an isolated configuration and a maximized window with a 210 × 51 cell grid. Each run included one warm-up frame and 60 measured updates. PowerShell numbered its updates and waited for a successful DXGI `Present` containing the matching sequence number before sending the next one.

- **Single-row updates** keep the filled grid stable and rewrite its first row.
- **Full-grid updates** replace text and true-color backgrounds throughout the grid.
- **Scrolling** appends 120 colored lines per update, alternating the text and palette so the newly visible rows change.

| Scenario | Backend | Updates/s, median | Update latency, median / P95 | Paint and present, median / P95 | Text rows redrawn | Failed presents |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Single row | Hardware | 64.25 | 15.90 / 20.51 ms | 0.473 / 0.641 ms | 2.78% | 0 |
| Single row | WARP | 64.45 | 15.59 / 20.20 ms | 0.513 / 0.752 ms | 3.43% | 0 |
| Full grid | Hardware | 64.10 | 15.88 / 20.58 ms | 0.921 / 1.239 ms | 99.76% | 0 |
| Full grid | WARP | 61.35 | 15.99 / 21.76 ms | 1.182 / 1.612 ms | 96.98% | 0 |
| Scrolling | Hardware | 64.24 | 15.85 / 20.56 ms | 0.805 / 1.038 ms | 98.04% | 0 |
| Scrolling | WARP | 64.27 | 15.54 / 20.04 ms | 0.903 / 1.249 ms | 98.04% | 0 |

For full-grid updates, hardware used 91% fewer CPU cycles per update and lowered update latency P99 from 27.97 ms to 21.18 ms. Both backends scrolled at about 7,710 lines per second, with hardware using 90% fewer CPU cycles per update. Single-row updates reused about 97% of text rows on both backends, including occasional pane-surface rebuilds in the measured row counts.

Update latency runs from PowerShell's write to the successful `Present` with the matching update. Updates per second is the median per run, including the shell, ConPTY, frame scheduling, and acknowledgements. Paint and present measures the time on Still's UI thread from the start of graphics drawing through the return of `Present`, for frames that drew text rows. It includes any waiting in that call. The row percentage divides text rows passed to drawing by the number of available rows across those frames. It measures row reuse while Still continues to composite the pane bitmap. Latency percentiles pool the measured updates or frames for each scenario and backend.

Present intervals measure the time between successive confirmed updates. CPU cycles cover all threads of `Still.exe`, from the warm-up acknowledgement to the last measured present. The table reports the median cycles per update across runs.

| Scenario | Backend | Update latency P99 | Confirmed present interval P95 | Median million CPU cycles per update |
| --- | --- | ---: | ---: | ---: |
| Single row | Hardware | 20.96 ms | 20.70 ms | 2.70 |
| Single row | WARP | 20.77 ms | 20.62 ms | 32.17 |
| Full grid | Hardware | 21.18 ms | 20.75 ms | 18.75 |
| Full grid | WARP | 27.97 ms | 21.36 ms | 213.05 |
| Scrolling | Hardware | 20.91 ms | 20.76 ms | 11.29 |
| Scrolling | WARP | 20.41 ms | 20.59 ms | 108.46 |

## Alacritty comparison

Still hardware, Still WARP, and Alacritty 0.17.0 ran the same Windows PowerShell workload. Each configuration ran 10 times per scroll mode with rotating launch order. Each maximized window used Consolas at 12 pt. PowerShell sent 12,000 lines, 96 columns wide, followed by a unique background color. The observer polled the center pixel of the visible desktop window. Stream time and throughput include the fixed shell pacing and desktop observation. Completion latency runs from the last marker write to the first desktop observation of its color. CPU cycles and working set cover only the terminal process. The displayed grid dimensions vary with each application's font and window layout.

### Fixed 40-row scroll region

| Terminal | Grid | PowerShell ready, median | Lines/s, median | Final marker latency P95 | Median million CPU cycles | Median working set |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Still hardware | 210 × 51 | 218.83 ms | 7,546.92 | 30.86 ms | 969.37 | 58.8 MiB |
| Still WARP | 210 × 51 | 211.21 ms | 7,495.27 | 34.75 ms | 6,405.15 | 67.8 MiB |
| Alacritty | 240 × 56 | 361.67 ms | 1,101.55 | 16.25 ms | 13,184.10 | 114.4 MiB |

The median time spent in the shell's write loop was about 1.58 seconds for either Still backend and 10.89 seconds for Alacritty. The loop includes the fixed pacing, console writes, and any backpressure from the terminal stack.

### Full viewport scroll

| Terminal | Grid | PowerShell ready, median | Lines/s, median | Final marker latency P95 | Median million CPU cycles | Median working set |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Still hardware | 210 × 51 | 217.94 ms | 7,486.10 | 32.36 ms | 959.98 | 59.9 MiB |
| Still WARP | 210 × 51 | 212.30 ms | 7,493.16 | 36.59 ms | 6,435.36 | 69.3 MiB |
| Alacritty | 240 × 56 | 364.03 ms | 7,443.66 | 23.19 ms | 3,638.95 | 167.5 MiB |

All three configurations sustained about 7,400–7,500 lines per second through the full viewport. At that rate, Still hardware used 74% fewer terminal-process CPU cycles than Alacritty. Alacritty had the lowest final-marker P95 in both scroll modes. The large throughput difference appeared with the fixed scroll region.

## Startup

Ten launches per backend used the default window size. Both milestones are measured from immediately before process launch. First frame records the first successful DXGI `Present`. PowerShell ready records receipt of the script's readiness marker over ConPTY. P95 uses the nearest rank and equals the maximum with 10 launches.

| Backend | First frame, median / P95 | PowerShell ready, median / P95 |
| --- | ---: | ---: |
| Hardware | 87.33 / 92.87 ms | 203.80 / 218.22 ms |
| WARP | 43.11 / 49.49 ms | 206.52 / 213.49 ms |

## Reproduce

Build x64 Release and run the benchmarks on an interactive Windows desktop. Keep the window on the same monitor and leave the comparison windows unobstructed throughout the run. See the [benchmark and comparison commands](development.md#measure-startup-and-rendering).
