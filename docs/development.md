# Building and testing Still Terminal

[Project home](../README.md) · [Source map and threading](ownership.md) · [Packaging and releases](releases.md) · [Repository guidelines](../AGENTS.md)

Run commands in PowerShell 7 from the repository root. Start with a [Release build](#build-from-source), then [select tests](#run-tests) for the affected code. For specialized changes, see [dependency updates](#validate-a-dependency-update) and [benchmarks](#measure-startup-and-rendering).

## Build from source

| Tool | Requirement |
| --- | --- |
| Visual Studio or Visual Studio Build Tools | **Desktop development with C++**, MSVC tools for x64 or ARM64, and Windows SDK 10.0.26100.0 or later with C++23 support in MSVC |
| CMake | 3.24 or newer with Visual Studio 2022, or 4.2 or newer with Visual Studio 2026 |
| Git for Windows | Provides Git Bash for the integration test |

The script verifies the pinned Ghostty VT and ConPTY dependencies, builds Release, and runs CTest.

```powershell
.\scripts\build.ps1
.\build\Release\Still.exe
```

The default target is x64. On Windows 11 ARM64, use `.\scripts\build.ps1 -Architecture arm64` to build and test under `build\arm64`. Cross-compiling on x64 requires the MSVC ARM64 tools and `-SkipTests`. Package verification runs the application, so package on the target architecture.

Use `-WarningsAsErrors` to match Windows CI's compiler warning checks. Use a fresh `-BuildDirectory` under `build\` when switching Visual Studio versions or replacing an incompatible CMake cache. Pass that directory to CTest and use its `Release\Still.exe` to launch the build.

```powershell
.\scripts\build.ps1 -BuildDirectory build\vs-fresh -WarningsAsErrors
```

Set `STILL_TEST_PWSH` to the PowerShell 7 executable or app execution alias to exercise history, editing and directory navigation in `shell-integration`. To test optional directory ranking, put `zoxide.exe` on PATH and set `STILL_TEST_ZOXIDE=1`. The test uses a temporary database.

## Run tests

Use CTest from the same CMake installation as the build. Run the full suite or select the window regression tests.

```powershell
ctest --test-dir build -C Release --output-on-failure
ctest --test-dir build -C Release -R window-regressions --output-on-failure
```

| Area | CTest entries |
| --- | --- |
| Module boundaries and installer preferences | `ownership-boundaries`, `installer-contract` |
| Queue, workspace, frame timing, clipboard policy and terminal events | `components` |
| Shells, launch profiles, and prompt integration | `git-bash-integration`, `cli-profiles`, `shell-integration` |
| Configuration parsing and reload | `config-fuzz`, `settings-reload` |
| Clipboard and window interaction | `clipboard-paste`, `window-regressions` |
| Native Codex CLI interaction | `codex-interaction` |
| Terminal graphics and window composition | `graphics-transport`, `graphics-window`, `inline-pdf`, `inline-video`, `slow-image-jobs` |
| Snapshot encoding, restore and memory budgets | `snapshots` |
| Runtime loading and session shutdown | `ghostty-loading`, `shutdown-deadline` |

For release script changes, run the [isolated signing tests](releases.md#test-the-workflow-locally). For installer changes, also [verify the package and installation lifecycle](releases.md#package-a-release).

Set `STILL_TEST_BASH` to the full path of Git for Windows' `bin\bash.exe` to select a specific installation. Set `STILL_TEST_INLINE_VIDEO` to a local video file to include Media Foundation playback in `inline-video`. Without a fixture, CTest reports this case as skipped. PDF decoding and slow image jobs have independent timeouts.

To check Codex CLI startup and quit, set `STILL_TEST_CODEX` to the full path of a native Windows Codex CLI executable and run `git-bash-integration`. With that variable set, you can also check image paste on a private Windows clipboard. The preview check requires a Codex CLI release that sends Kitty previews.

```powershell
.\build\Release\still-smoke.exe --private-clipboard
.\build\Release\still-smoke.exe --private-clipboard-preview
ctest --test-dir build -C Release -R '^codex-interaction$' --output-on-failure
```

`codex-interaction` uses a temporary Codex home and a loopback Responses fixture. It checks multiline CJK draft input, committed Unicode text, reply images in Fullscreen, the image or its label in Scrollback, OSC 777 completion notifications, resize, fullscreen wheel scrolling, output selection, and the PowerShell prompt after Codex exits. It skips when `STILL_TEST_CODEX` is unset.

### Check visible changes

Check the default dark theme, Windows high contrast, keyboard navigation, and applicable hover, focus, and disabled states. For terminal UI, also exercise typing, multiline paste with a trailing newline, and interactive split resizing.

For a failing ARM64 CTest run, download `still-window-diagnostics-arm64` within three days. Match the process ID in the last `[settings-reload pid=...]` line of `LastTest.log` to the Windows Error Reporting minidump, if present. Open the dump in WinDbg with the included executable and PDB on the image and symbol paths. A failed assertion or timeout may produce only the log.

Set `STILL_TEST_HEADER_SCREENSHOTS` to an existing directory to save the dark and system-color title bars from `window-regressions`. GPU readback captures the header before desktop composition. Inspect the running Release build on the desktop to verify Mica Alt on the main caption and Mica on Settings in both Still themes. Resize and move between monitors, check the Snap flyout over maximize, and verify an opaque terminal background. Check system colors with contrast enabled and with transparency disabled. The Windows x64 PR job attaches the offscreen screenshots to its CI run. For a release candidate, also record a desktop smoke test on Windows 11 24H2 (build 26100) and a newer Windows 11 release, including session shutdown.

Set `STILL_TEST_NOTIFICATION_SCREENSHOTS` to an existing directory to capture the pending notification marker in a split pane in both themes.

Set `STILL_TEST_PALETTE_SCREENSHOT` to an absolute `.bmp` path under `build/` to capture the filtered tab transfer commands. The window suite also writes a sibling `-high-contrast.bmp`, plus `tabs.bmp` and `tabs-high-contrast.bmp` for the checked and disabled tab commands. It displays the real popup without activating it. Verify foreground activation, keyboard selection and cross-monitor moves separately on an interactive desktop.

Set `STILL_TEST_IMAGE_VIEWER_PREVIEW_FILE` to an absolute local image path and `STILL_TEST_IMAGE_VIEWER_SCREENSHOT` to a `.bmp` path under `build/` to capture the image viewer in both themes during `window-regressions`.

To capture settings and import previews, set `STILL_TEST_SETTINGS_SCREENSHOTS` to an existing absolute directory under `build/` and run `settings-reload`. The test captures `font-conflict.bmp` with an unsaved draft and a concurrent file edit. It saves the Advanced page and import dialogs as `config-file.bmp`, `config-system.bmp`, `import-preview.bmp` and `import-system.bmp` alongside other settings views. Check Ctrl+F, Enter, Down, Esc, tab order and the shared preview on Appearance, Font and Workspace. Switching pages while a button command is queued must leave the new page untouched. The system-color captures simulate contrast mode inside the test process.

### Run static analysis and fuzz testing

Windows CI runs the configuration fuzz test on both runners. The Windows x64 job also runs MSVC static analysis and builds the fuzz test with AddressSanitizer. To reproduce that job locally, install Visual Studio's **C++ AddressSanitizer** component and run the build from an x64 Visual Studio developer shell.

```powershell
.\scripts\build.ps1 -BuildDirectory build\analysis -WarningsAsErrors -Analyze -FuzzAddressSanitizer
```

The fuzz test covers OSC 7 directory reports, command-line options, INI files and UTF-8 TOML parsing and edits. To reproduce a failure or run more cases, pass the reported seed and case count to the fuzz executable.

```powershell
.\build\analysis\Release\still-config-fuzz.exe 127355 200000
```

## Prepare a pull request

[Windows CI](../.github/workflows/windows-ci.yml) runs release script tests and the shared [Windows build](../.github/workflows/windows-build.yml) on pull requests and pushes to `main`. A new run cancels older runs for the same pull request. Both architectures run CTest, package the application and test the installer lifecycle.

Base each change on a new branch from the latest `main` and target `main` in the pull request. Describe the change and the verification you ran, link related issues, and attach screenshots for visible UI changes. Check Windows CI before requesting review. [Repository guidelines](../AGENTS.md)

## Validate a dependency update

Start with the checked-in [Ghostty VT pin](../ghostty-dependency.json) or [ConPTY pin](../conpty-dependency.json). Add the candidate's license and notice files under `licenses/<component>/<version>/` and update [the payload manifest](../installer/payload.txt) if its file list changes.

On the branch containing those changes, run **Windows build** manually and select `ghostty` or `conpty`. Supply the upstream version and verified hashes for both architectures. Ghostty uses separate archives. ConPTY shares one NuGet package and needs both OpenConsole.exe hashes. Maintain the [ARM64 Ghostty](../ghostty-dependency-arm64.json) and [ARM64 ConPTY](../conpty-dependency-arm64.json) pins alongside the x64 pins. The workflow builds and packages against the candidate and runs tests and the installer lifecycle check.

For the same check locally, use [dependency-candidate.ps1](../scripts/dependency-candidate.ps1) to write a separate candidate manifest. Pass it to `build.ps1 -Package` using `-GhosttyManifest` or `-ConptyManifest` and use fresh build and package directories. Review the results before updating the checked-in pin.

## Measure startup and rendering

Build Release and run from the repository root in an interactive Windows desktop session with PowerShell 7 installed. Keep the terminal on the same monitor and keep the comparison windows unobstructed. The archived [0.0.2 report](https://github.com/katzzy/Still/blob/v0.0.2/docs/performance.md) and [Chinese translation](https://github.com/katzzy/Still/blob/v0.0.2/docs/performance.zh-CN.md) describe that release only. For a regression check, measure both revisions on the same machine.


### UI work and rendering

```powershell
.\scripts\benchmark.ps1 -Count 10 -Updates 60 -Scenario Startup,Sparse,Full,Scroll,SmallScroll -OutputFile build\performance.json
.\scripts\benchmark-ui.ps1
```

- `benchmark.ps1` records the first frame, shell readiness and rendering updates on hardware and WARP. Use `-Executable` to select a build, `-Backend` for one renderer and `-TraceStages` for per-stage timings.
- `benchmark-ui.ps1` saves window regression counters in `build\ui-metrics.csv`. Check redraw requests during hover, layout passes during divider moves and the cost of refreshing one pane versus four. The snapshot timings exclude GPU presentation and shell scheduling.

### Rendering experiments

Set `$env:STILL_EXPERIMENTAL_LAYERS = '1'` before launching Still or running the benchmark to try separate chrome, divider and overlay surfaces on windows with a DWM backdrop. Remove the variable to restore the default. Check a split with search open and after closing search. Verify that the title strip alone shows the backdrop.

To compare UI and worker presentation, run the Release window tests from a fresh PowerShell session.

```powershell
$env:STILL_BENCHMARK_RENDER_THREAD = '1'
ctest --test-dir build -C Release -R graphics-window -V
$env:STILL_FORCE_WARP = '1'
ctest --test-dir build -C Release -R graphics-window -V
Remove-Item Env:STILL_FORCE_WARP
Remove-Item Env:STILL_BENCHMARK_RENDER_THREAD
```

The probe alternates two immutable 160 × 44 frames with a one-cell difference on a hidden test window. It measures submission through Present return with one frame in flight, including worker handoff. Each mode warms up ten times and reports median and P95 for 120 submissions. These timings exclude VT, shell scheduling, scanout and real input. Check the reported backend before comparing results.

### Compare terminals

To measure only the local hardware and WARP paths, use `-StillOnly`. For a baseline comparison, run the same workload against each revision with the matching configuration format. Builds before TOML v2 need their INI benchmark profile. Keep the keyboard and mouse idle while the input probe owns the foreground.

```powershell
.\scripts\compare-terminals.ps1 -StillOnly -Count 5 -InputSamples 20 -OutputFile build\still-input.json
```

For a comparison with other terminals, install Alacritty and Windows Terminal with the `wt.exe` alias. Close Windows Terminal and run from another host so the comparison measures a dedicated process. Match the Windows Terminal profile to 12 pt Cascadia Mono with `-WindowsTerminalProfile`. Both benchmark scripts default to a 160 × 44 grid. Use `-Size` or `-Shell` to override the grid or PowerShell executable.

Run the input test with 64-bit PowerShell and leave the keyboard and mouse idle. It brings each window to the foreground, sends F8 and waits for the color change on screen. After two warm-ups per launch it pools the samples for median, P95 and P99. These times include desktop sampling and exclude physical keyboard and panel latency.

```powershell
.\scripts\compare-terminals.ps1 -Count 10 -InputSamples 20 -IncludeSharedConpty -OutputFile build\comparison-input.json
.\scripts\compare-terminals.ps1 -Count 10 -Batches 100 -IncludeSharedConpty -OutputFile build\comparison-region.json
.\scripts\compare-terminals.ps1 -Count 10 -Batches 100 -IncludeSharedConpty -FullViewport -OutputFile build\comparison-viewport.json
.\scripts\compare-terminals.ps1 -Count 10 -Batches 100 -IncludeSharedConpty -FullViewport -BatchDelayMs 0 -OutputFile build\comparison-burst.json
```

The three streaming runs exercise a fixed scroll region, the full viewport and a burst without batch delays. Compare `FinalWriteToVisibleMedianMs` and `FinalWriteToVisibleP95Ms` alongside CPU cycles and working set. Each launch contributes one latency sample per terminal. At ten launches, P95 is the slowest sample. Use `-Count 100` for a larger sample.

`-IncludeSharedConpty` adds an isolated Alacritty run with Still's pinned ConPTY under `build/`. The script verifies the loaded DLL and host. The installed terminals keep their own runtimes.
