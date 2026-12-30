# Still Terminal developer guide

[Project home](../README.md) · [简体中文首页](../README.zh-CN.md) · [User guide](user-guide.md) · [Repository guidelines](../AGENTS.md)

[Build](#build-from-source) · [Verify a change](#run-tests) · [Prepare a pull request](#prepare-a-pull-request) · [Package](#package-a-release) · [Publish](#publish-a-release) · [Update dependencies](#validate-a-dependency-update) · [Benchmark](#measure-startup-and-rendering) · [Source map](#find-the-code)

## Build from source

| Tool | Requirement |
| --- | --- |
| Visual Studio or Visual Studio Build Tools | **Desktop development with C++**, MSVC tools for x64 or ARM64, and a Windows SDK |
| CMake | 3.24 or newer with Visual Studio 2022, or 4.2 or newer with Visual Studio 2026 |
| Git for Windows | Provides Git Bash for the integration test |

Run these commands in PowerShell from the repository root. The script verifies the pinned Ghostty VT and ConPTY dependencies, builds Release, and runs CTest.

```powershell
.\scripts\build.ps1
.\build\Release\Still.exe
```

The default target is x64. On Windows 11 ARM64, use `.\scripts\build.ps1 -Architecture arm64` to build and test under `build\arm64`. Cross-compiling on x64 requires the MSVC ARM64 tools and `-SkipTests`. Package verification runs the application, so package on the target architecture.

Use `-WarningsAsErrors` to match Windows CI's compiler warning checks. Use a fresh `-BuildDirectory` under `build\` when switching Visual Studio versions or replacing an incompatible CMake cache. Pass that directory to CTest and use its `Release\Still.exe` to launch the build.

```powershell
.\scripts\build.ps1 -BuildDirectory build\vs-fresh -WarningsAsErrors
```

## Run tests

Use CTest from the same CMake installation as the build. Run the full suite or select the window regression tests.

```powershell
ctest --test-dir build -C Release --output-on-failure
ctest --test-dir build -C Release -R window-regressions --output-on-failure
```

| Area | CTest entries |
| --- | --- |
| Queue, workspace, frame timing, clipboard policy and terminal events | `components` |
| Shells, launch profiles, and prompt integration | `git-bash-integration`, `cli-profiles`, `shell-integration` |
| Configuration parsing and reload | `config-fuzz`, `settings-reload` |
| Clipboard and window interaction | `clipboard-paste`, `window-regressions` |
| Native Codex CLI interaction | `codex-interaction` |
| Terminal graphics and window composition | `graphics-transport`, `graphics-window`, `inline-pdf`, `inline-video`, `slow-image-jobs` |
| Snapshot encoding, restore and memory budgets | `snapshots` |
| Runtime loading and session shutdown | `ghostty-loading`, `shutdown-deadline` |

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

Set `STILL_TEST_HEADER_SCREENSHOTS` to an existing directory to save the dark and system-color title bars from `window-regressions`. The Windows 2025 PR job attaches these screenshots to its CI run. For a release candidate, also record a desktop smoke test on Windows 10 22H2 (build 19045), including session shutdown.

Set `STILL_TEST_NOTIFICATION_SCREENSHOTS` to an existing directory to capture the pending notification marker in a split pane in both themes.

Set `STILL_TEST_IMAGE_VIEWER_PREVIEW_FILE` to an absolute local image path and `STILL_TEST_IMAGE_VIEWER_SCREENSHOT` to a `.bmp` path under `build/` to capture the image viewer in both themes during `window-regressions`.

### Run static analysis and fuzz testing

Windows CI runs the configuration fuzz test on all three runners. The Windows 2022 job also runs MSVC static analysis and builds the fuzz test with AddressSanitizer. To reproduce that job locally, install Visual Studio's **C++ AddressSanitizer** component and run the build from an x64 Visual Studio developer shell.

```powershell
.\scripts\build.ps1 -BuildDirectory build\analysis -WarningsAsErrors -Analyze -FuzzAddressSanitizer
```

The fuzz test covers OSC 7 directory reports, command-line options, and INI files. To reproduce a failure or run more cases, pass the reported seed and case count to the fuzz executable.

```powershell
.\build\analysis\Release\still-config-fuzz.exe 127355 200000
```

## Prepare a pull request

Base each change on a new branch from the latest `main` and target `main` in the pull request. Describe the change and the verification you ran, link related issues, and attach screenshots for visible UI changes. Check Windows CI before requesting review. [Repository guidelines](../AGENTS.md)

## Package a release

Install Inno Setup 6.3 or newer, or pass the path to `ISCC.exe` with `-InnoCompiler`. Build into a fresh output directory under `dist\`. Without `-OutputDirectory`, the script uses `dist\<version>` for x64 and `dist\arm64\<version>` for ARM64. Each architecture ships its own ZIP, installer, checksum list and provenance file.

```powershell
.\scripts\build.ps1 -Package -OutputDirectory dist\candidate
.\scripts\verify-package.ps1 -Directory dist\candidate
```

The build script tests the application, produces the installer, portable ZIP, checksum manifest, and provenance file, and verifies the packages before making them available in the output directory. The ZIP and installer use the same [payload manifest](../installer/payload.txt), which includes the configuration example, both user guides, and third-party notices.

The package provenance records the Release CTest run as `passed` or `skipped`. A local build can use `-Package -SkipTests` to produce packages for inspection. Publishing requires `passed` provenance from the packaged commit.

To check Explorer integration, configuration preservation, and uninstall cleanup, run the installer lifecycle test in a disposable Windows user profile. Add `-PreviousInstaller <path>` to check upgrades from an earlier installer. The default lifecycle check reinstalls the current package. When changing migration or cleanup rules, verify the prior installer and confirm the legacy files or settings exist before testing the upgrade.

```powershell
.\scripts\verify-package.ps1 -Directory dist\candidate -InstallLifecycle
```

For signed packages, pass `-SigningThumbprint`, `-SignTool`, `-TimestampUrl`, and `-RequireSigned` to the build script. Pass `-RequireSigned` to the verifier to enforce signatures.

## Publish a release

### Prepare and sign a tag

Merge the desired `CMakeLists.txt` version into `main` and check Windows CI. Use `-alpha.N`, `-beta.N` or `-rc.N` for prereleases and an empty `STILL_VERSION_SUFFIX` for stable releases. Branch pushes and version changes alone never publish a release.

From a trusted checkout with SignRelay configured as Git's OpenPGP signer, supply the exact version on `origin/main`. For example, to release 0.1.0-alpha.6, run

```powershell
.\scripts\tag-release.ps1 -Version 0.1.0-alpha.6
```

The script refreshes `origin/main`, checks the version and remote tags, signs `v<version>` with the annotation `Release v<version>`, verifies the signature and pushes only that object. After a network failure, the same command can reuse a matching verified local tag.

### Configure GitHub before the first release

1. Protect `main` and restrict creation of `v*` tags to release maintainers using repository rulesets. Block updates and deletions. A tag selects the workflow code that runs, so restrict who can create tags even with signature checks enabled.
2. Allow `v*` **tags** in `release-preview` and `release-stable`. Replace any branch-only deployment restriction. Configure [required reviewers](https://docs.github.com/en/actions/reference/workflows-and-actions/deployments-and-environments#required-reviewers) for `release-stable` and set its environment variable `STILL_STABLE_RELEASE_ENABLED` to `true`. With a single eligible maintainer, allow self-review. Approve stable deployments from **Review deployments**. The variable alone does not enforce review.
3. CI imports [the public key](../scripts/release-key.asc) and checks the exact signing fingerprint in [release-common.ps1](../scripts/release-common.ps1). To rotate keys, verify the new fingerprint independently, update both files through review and merge before signing new tags. Keep private keys off CI.

### Verify and recover

A `v*` tag push starts signature, name, version, release order and `main` ancestry checks. Windows 2022 and 2025 test x64, and Windows 11 tests ARM64. After all three pass, CI checks the same signed tag object again and publishes the verified Windows 2025 and ARM64 packages. Keep PR titles and descriptions in English for generated release notes.

Wait for publication before pushing a newer version. Use **Re-run failed jobs** on the original run to resume an incomplete draft. A changed tag or conflicting attachment stops publication. Use a higher version for source fixes and preserve public tags and attachments.

Run `pwsh -NoProfile -File tests/release.ps1` with Git and GnuPG to test against a disposable local remote under `build/`.

## Validate a dependency update

Start with the checked-in [Ghostty VT pin](../ghostty-dependency.json) or [ConPTY pin](../conpty-dependency.json). Add the candidate's license and notice files under `licenses/<component>/<version>/` and update [the payload manifest](../installer/payload.txt) if its file list changes.

On the branch containing those changes, run **Windows CI** manually and select `ghostty` or `conpty`. Supply the upstream version and verified hashes for both architectures. Ghostty uses separate archives. ConPTY shares one NuGet package and needs both OpenConsole.exe hashes. Maintain the [ARM64 Ghostty](../ghostty-dependency-arm64.json) and [ARM64 ConPTY](../conpty-dependency-arm64.json) pins alongside the x64 pins. The workflow builds and packages against the candidate and runs tests and the installer lifecycle check.

For the same check locally, use [dependency-candidate.ps1](../scripts/dependency-candidate.ps1) to write a separate candidate manifest. Pass it to `build.ps1 -Package` using `-GhosttyManifest` or `-ConptyManifest` and use fresh build and package directories. Review the results before updating the checked-in pin.

### Application-initiated Kitty clipboard transfers

Still supports user-triggered Kitty paste events in mode 5522. The application can use the event's one-time password to read Unicode text or Windows `PNG` data from the clipboard snapshot taken for that paste. Applications cannot initiate general OSC 5522 reads or writes.

The pinned libghostty-vt clipboard callbacks require a reply before they return. Still holds its terminal lock while feeding VT output, and its clipboard reads run on a worker. Clipboard permission prompts run on the window thread. Waiting in the VT callback would pause output and could deadlock if the window thread needs the terminal lock. An OSC 5522 write also needs to report the result of the actual Windows clipboard update. [Ghostty VT effects](https://lib.ghostty.org/vt/guide-effects.html) · [Kitty clipboard protocol](https://sw.kovidgoyal.net/kitty/clipboard/)

Track a libghostty-vt API that lets hosts complete or cancel clipboard requests after the callback returns. When that API is available, reuse Still's clipboard permission flow and test permission denial, timeout, focus changes, session closure, and clipboard contention.

Windows can delay a read while the clipboard owner renders its data. Still permits one native clipboard read at a time. A user paste can wait briefly for that worker, using the original clipboard sequence and focused session. The window's deadline ends its request while the native worker retains its slot until the Windows call returns.

### Session and snapshot ownership

The session worker owns ConPTY and its pipe threads. The window requests shutdown and retires the session until the worker publishes completion. `terminalMutex_` protects shared VT state, while `queueMutex_` protects queued input. Code that needs both the shared VT and render state acquires `terminalMutex_` before `snapshotMutex_`.

The window owns snapshot tabs and consumes file job results. Snapshot file workers own paths, byte buffers and staging files. The read worker also owns the first decoded screen until the window adopts it. Both the initial save and an approved replacement commit run on workers. Closing a window can abandon a pending read and defers session shutdown while a save is pending. Ghostty serialization runs on the window thread while holding the VT lock. Subsequent restore steps share a time budget per window timer tick. The restored terminal uses the snapshot allocator until teardown, when the decoder and then the terminal are released before the allocator state.

Snapshot restore shares a 768 MiB process budget across pending file buffers, Ghostty allocations and Still-owned image pixel buffers. Reservations follow the allocations through worker handoff and frame publication. The file and per-decoder limits also apply. Live scrollback, snapshot encoding buffers and renderer allocations have their own limits.

The output reader preserves protocol order while a media job is valid. Resizing or stopping a session invalidates the job and lets output continue without waiting for the native decoder to return. A decoder still holds its process-wide slot until it exits.

## Measure startup and rendering

Build Release and run from the repository root in an interactive Windows desktop session with PowerShell 7 installed. Keep the terminal on the same monitor and keep the comparison windows unobstructed. [Published measurements in English](performance.md) · [简体中文](performance.zh-CN.md)

```powershell
.\scripts\benchmark.ps1 -Count 10 -Updates 60 -Scenario Startup,Sparse,Full,Scroll,SmallScroll -OutputFile build\performance.json
.\scripts\compare-terminals.ps1 -Count 10 -InputSamples 20 -IncludeSharedConpty -OutputFile build\comparison-input.json
.\scripts\compare-terminals.ps1 -Count 10 -Batches 100 -IncludeSharedConpty -OutputFile build\comparison-region.json
.\scripts\compare-terminals.ps1 -Count 10 -Batches 100 -IncludeSharedConpty -FullViewport -OutputFile build\comparison-viewport.json
.\scripts\compare-terminals.ps1 -Count 10 -Batches 100 -IncludeSharedConpty -FullViewport -BatchDelayMs 0 -OutputFile build\comparison-burst.json
```

Run `.\scripts\benchmark-ui.ps1` to run the window regressions with interaction counters and save `build\ui-metrics.csv`. The probe counts redundant redraw requests for 100 moves inside one button, snapshot captures on hover and single-pane changes, and layouts for 40 divider moves before one paint. It compares median UI thread cycles for preparing four snapshots versus refreshing just the pane receiving output (seven batches of 200 updates). This isolates snapshot preparation and excludes GPU rendering, presentation and shell scheduling.

The Still benchmark measures first frame, shell readiness, and rendering updates with hardware and WARP. Use `-Scenario` for specific workloads, `-Backend` for one renderer, or `-TraceStages` for per-stage timings. Pass `-Executable` to select a build.

For streaming comparisons, compare both `FinalWriteToVisibleMedianMs` and `FinalWriteToVisibleP95Ms`. Each launch contributes one observation per terminal. At the default 10 launches, the nearest-rank P95 is the slowest observation. Use `-Count 100` to measure the tail over more launches. These timings include desktop composition and the interval between pixel samples.

The comparison requires Alacritty and Windows Terminal with the `wt.exe` alias available. Close Windows Terminal and run from another host so its CPU and memory samples cover a dedicated process. Still and Alacritty use 12 pt Cascadia Mono. Use a Windows Terminal profile with the same font and size, which are the defaults. Select a profile with `-WindowsTerminalProfile` if needed. [Windows Terminal command-line options](https://learn.microsoft.com/en-us/windows/terminal/command-line-arguments)

Use `-InputSamples` in a separate run with 64-bit PowerShell. Leave the keyboard and mouse idle while the script brings each window to the foreground. It sends F8 through `SendInput` and waits for PowerShell to switch a colored band at the center of the desktop window. The script checks focus and the previous color before each key, discards two warm-ups per launch, and pools the remaining samples for the median, P95 and P99. The result includes desktop sampling and excludes physical keyboard and panel latency.

Both scripts launch directly at the grid set by `-Size` (160 columns by 44 rows by default) and verify the grid reported by PowerShell at startup. They prefer a system-wide PowerShell 7 installation, then the Microsoft Store alias. Pass `-Shell` for another installation. The comparison accepts `-Still`, `-Alacritty`, and `-WindowsTerminal` to select terminal executables. In streaming mode it records when the final color marker appears on screen and samples terminal process CPU cycles and working set. `-FullViewport` switches from a fixed scroll region to the full viewport. `-BatchDelayMs 0` removes fixed batch pauses.

`-IncludeSharedConpty` adds an Alacritty run with Still's pinned ConPTY. The script stages a separate Alacritty executable and verified copies of the DLL and host under `build/`, then checks the loaded DLL and running host before timing the stream. The installed Alacritty and Windows Terminal keep their own runtime configuration.

## Find the code

Still is a native Windows x64 and ARM64 application written in C++20. Win32 handles windows and input, ConPTY connects the shells, and Ghostty VT maintains terminal state. The renderer uses Direct3D 11, Direct2D, and DirectWrite.

| Area | Start here |
| --- | --- |
| Window messages and UI state | [window.cpp](../src/window.cpp), [workspace.h](../src/workspace.h), [window_controllers.h](../src/window_controllers.h) and [frame_scheduler.h](../src/frame_scheduler.h) |
| Session coordination and ConPTY workers | [terminal_session.cpp](../src/terminal_session.cpp), [session_runtime.cpp](../src/session_runtime.cpp) and [input_queue.h](../src/input_queue.h) |
| VT state and frame publication | [terminal_core.h](../src/terminal_core.h), [terminal_frame.h](../src/terminal_frame.h) and [state ownership](ownership.md) |
| Rendering and glyphs | [graphics.cpp](../src/graphics.cpp) and [text_atlas.cpp](../src/text_atlas.cpp) |
| Theme presets, color resolution, and shared controls | [theme.h](../src/theme.h), [theme.cpp](../src/theme.cpp), [window_chrome.cpp](../src/window_chrome.cpp), and [window_layout.h](../src/window_layout.h) |
| Configuration and settings UI | [config.cpp](../src/config.cpp), [config_document.cpp](../src/config_document.cpp), and [window_settings.cpp](../src/window_settings.cpp) |
| Update checks | [updates.cpp](../src/updates.cpp) |
| Tests, installer, and CI | [tests/](../tests/), [installer/](../installer/), and [Windows CI](../.github/workflows/windows-ci.yml) |
