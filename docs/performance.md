# Still Terminal performance report

[简体中文](performance.zh-CN.md) · [Project home](../README.md)

[Rendering](#rendering) · [Alacritty comparison](#alacritty-comparison) · [Frame scheduling](#frame-scheduling-experiment) · [Hardware rendering paths](#hardware-rendering-paths) · [Startup](#startup) · [Reproduce](#reproduce)

These are historical measurements. The version numbers identify the builds used in each run. The December 7, 2026 rendering and startup baseline used a Still Terminal 0.4.2 x64 Release working tree based on `d9bdfe7`. The December 12 follow-up used Still Terminal 0.4.8-alpha.4 (`d2d4ae8`). Both builds used MSVC 19.44.35230, Ghostty VT 1.0.2, and ConPTY 1.25.261109001.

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

The December 12, 2026 comparison used Still Terminal 0.4.8-alpha.4 (`d2d4ae8`) and Alacritty 0.17.0. Still hardware, Still WARP, and Alacritty each ran 10 times per workload with rotating launch order. All three used 12 pt Consolas and a measured **210 × 49** character grid on the same monitor. The script configures Alacritty from the maximized Still grid and verifies each terminal's actual grid before sampling. PowerShell sent 12,000 lines, 96 columns wide. By default it called `Start-Sleep -Milliseconds 8` after each batch of 120 lines and cleared the screen with a distinct background color at the end. The observer polled the center pixel of the visible desktop window. Throughput includes shell pacing and desktop observation. Final marker latency starts just before the last write. CPU cycles and working set cover the terminal process.

### Fixed 40-row scroll region

| Terminal | Grid | PowerShell ready, median | Lines/s, median | Final marker latency P95 | Median million CPU cycles | Median working set |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Still hardware | 210 × 49 | 205.72 ms | 7,513.23 | 33.75 ms | 913.14 | 59.0 MiB |
| Still WARP | 210 × 49 | 202.94 ms | 7,524.30 | 35.63 ms | 6,261.17 | 67.4 MiB |
| Alacritty | 210 × 49 | 341.01 ms | 1,282.25 | 23.01 ms | 10,565.05 | 116.7 MiB |

With the matched grid, Still hardware delivered about 5.9 times Alacritty's throughput. This measurement includes console writes and backpressure from the terminal stack.

### Full viewport scroll

| Terminal | Grid | PowerShell ready, median | Lines/s, median | Final marker latency P95 | Median million CPU cycles | Median working set |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Still hardware | 210 × 49 | 205.52 ms | 7,553.39 | 34.54 ms | 931.47 | 59.3 MiB |
| Still WARP | 210 × 49 | 204.25 ms | 7,512.18 | 35.85 ms | 6,105.41 | 68.2 MiB |
| Alacritty | 210 × 49 | 337.73 ms | 7,483.76 | 21.83 ms | 3,477.19 | 158.3 MiB |

With pacing, all three configurations sustained around 7,500 lines per second. Still hardware used about 73% fewer terminal-process CPU cycles than Alacritty. When the final marker changed the background of five central rows, its P95 was 36.48 ms for Still hardware, 37.27 ms for WARP, and 29.83 ms for Alacritty.

With no batch sleeps and the same local marker, Still hardware, WARP, and Alacritty delivered about **68,536, 61,507, and 17,420 lines/s**, respectively. Final marker P95 was **31.71, 36.53, and 22.52 ms**. Throughput measures the batch from the start of writing through the first desktop observation of its final marker.

## Frame scheduling experiment

An instrumented build of 0.4.8-alpha.4 ran 10 launches per backend and scenario, with 60 acknowledged updates per launch and a 189 × 42 grid. With the default scheduler, the median time from arming the frame timer to its callback was 16.5–17.0 ms across the six groups. `Present` and frame cleanup took a median of 0.07–0.30 ms. The alternative requests a redraw as soon as the UI thread receives an output notification.

| Scenario | Backend | Write to `Present` return P95, default → immediate | Million CPU cycles/update, default → immediate |
| --- | --- | ---: | ---: |
| Single row | Hardware | 21.22 → 7.14 ms | 3.58 → 3.53 |
| Single row | WARP | 21.04 → 6.71 ms | 28.92 → 28.92 |
| Full grid | Hardware | 21.50 → 14.00 ms | 16.13 → 14.74 |
| Full grid | WARP | 21.56 → 19.42 ms | 173.12 → 273.44 |
| Scrolling | Hardware | 21.18 → 14.08 ms | 11.36 → 14.33 |
| Scrolling | WARP | 20.99 → 13.78 ms | 101.34 → 179.09 |

In the matched-grid paced stream with the local marker, immediate redraw reduced desktop-observed marker P95 from 36.48 to 29.17 ms on hardware and from 37.27 to 28.03 ms on WARP. Terminal CPU cycles increased by 62% and 224%, respectively. With no batch sleeps, hardware marker P95 rose from 31.71 to 46.30 ms and WARP throughput fell from about 61,507 to 53,872 lines/s. The immediate-redraw path and benchmark switch were removed after the experiment.

A separate PresentMon capture matched 180 default and 130 immediate-redraw hardware scrolling updates to displayed frames. In that subset, write-to-display P95 rose from 34.27 to 41.20 ms even though the `Present` call returned sooner in the application trace. The capture matched only part of the A/B run and is reported separately from the complete application timings.

## Hardware rendering paths

The hardware backend keeps a pane bitmap for incremental drawing. When at least 90% of rows need repainting, it draws directly into the swap chain and repopulates the retained bitmap when later updates can reuse it. Short scrolls compare moved rows with their previous contents, then remap the retained bitmap and paint exposed or modified rows. Both optimizations are enabled by default, and the swap chain presents full frames.

After removing dirty presentation, both backends completed the single-row, full-grid, 120-line scroll, and 3-line scroll scenarios with zero failed presents at 189 × 42. Each scenario and backend ran three times with 60 updates per run. The 3-line scroll redrew 13.37% of text rows on hardware and 97.62% on WARP.

The optimization follows Ghostty's separation of terminal state from reusable drawing data. Ghostty uses Metal buffers on macOS, while Still uses a Direct2D bitmap to reuse rendered rows. [Ghostty renderer](https://github.com/ghostty-org/ghostty/blob/main/src/renderer/generic.zig) · [Ghostty Metal backend](https://github.com/ghostty-org/ghostty/blob/main/src/renderer/Metal.zig)

### Historical comparison

This 0.4.8-alpha.4 experiment tested direct drawing, short-scroll reuse, and the subsequently removed DXGI dirty presentation together. The results reflect all three changes combined. The grid was 189 × 42. Each group ran five times with 90 updates per launch. PresentMon matched all 450 updates per group to frames. GPU active time is PresentMon's `msGPUActive`.

| Scenario | GPU active time, median, legacy → updated | GPU active time P95, legacy → updated | Write to display P95, legacy → updated |
| --- | ---: | ---: | ---: |
| Single row | 0.567 → 0.304 ms | 1.550 → 1.283 ms | 34.56 → 34.73 ms |
| Full grid | 0.764 → 0.727 ms | 1.305 → 1.327 ms | 34.53 → 34.66 ms |
| Scroll 120 lines per update | 0.705 → 0.483 ms | 1.380 → 1.108 ms | 34.49 → 34.37 ms |
| Scroll 3 lines per update | 0.684 → 0.456 ms | 1.169 → 1.074 ms | 34.68 → 34.55 ms |

Short scrolling reduced the proportion of text rows redrawn from about 98% to 12.69% and reduced median terminal CPU cycles per update by about 13%. Write-to-display P95 moved by less than 0.2 ms in each scenario. [PresentMon metric reference](https://github.com/GameTechDev/PresentMon/blob/main/README-ConsoleApplication.md)

The matched-grid, full-viewport burst was repeated five times per terminal at 210 × 49. Still hardware, WARP, and Alacritty delivered about 68,451, 61,617, and 17,261 lines/s. Final marker P95 was 31.77, 33.06, and 27.17 ms, respectively.

## Startup

Ten launches per backend used the default window size. Both milestones are measured from immediately before process launch. First frame records the first successful DXGI `Present`. PowerShell ready records receipt of the script's readiness marker over ConPTY. P95 uses the nearest rank and equals the maximum with 10 launches.

| Backend | First frame, median / P95 | PowerShell ready, median / P95 |
| --- | ---: | ---: |
| Hardware | 87.33 / 92.87 ms | 203.80 / 218.22 ms |
| WARP | 43.11 / 49.49 ms | 206.52 / 213.49 ms |

The 0.4.8-alpha.4 follow-up also ran 10 startup launches per backend. Median hardware and WARP first-frame times were 82.66 and 38.38 ms. Median PowerShell readiness times were 209.38 and 204.55 ms.

## Reproduce

Build x64 Release and run the benchmarks on an interactive Windows desktop. Keep the window on the same monitor and leave the comparison windows unobstructed throughout the run. See the [benchmark and comparison commands](development.md#measure-startup-and-rendering).
