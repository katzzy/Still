# Still Terminal developer guide

[Project home](../README.md) · [简体中文首页](../README.zh-CN.md)

[Build from source](#build-from-source) · [Run tests](#run-tests) · [Static analysis and fuzz testing](#run-static-analysis-and-fuzz-testing) · [Find the code](#find-the-code) · [Publish a release](#publish-a-release) · [Package a release](#package-a-release) · [Validate a dependency update](#validate-a-dependency-update) · [Measure startup and rendering](#measure-startup-and-rendering)

Still is a native Windows x64 application written in C++20. The Win32 UI thread owns tabs, panes, input routing, and rendering. Session workers launch shells and handle ConPTY I/O, and Ghostty VT maintains the terminal state. Direct3D 11 and Direct2D render the window, with DirectWrite for text and WARP as a software fallback. Pane surfaces retain unchanged rows, and a glyph atlas reuses text rasterizations.

Each shell runs in a Windows job configured to end its process tree when the job closes. Window shutdown hands session cleanup to the workers. When all windows are closing, a five-second deadline bounds application exit if ConPTY or a session worker stalls. Open windows continue running while another window cleans up.

Sessions count toward the process limit until cleanup completes. Diagnostics record the session and the cleanup step that exceeded the deadline. Inline-media work has a four-second wait budget on the console reader. If a system decoder outlives that budget, terminal output resumes and the decoder retains its slot until it returns. Diagnostics distinguish a timeout from a request skipped because all decoder slots were occupied.

## Build from source

| Tool | Requirement |
| --- | --- |
| Visual Studio or Visual Studio Build Tools | **Desktop development with C++**, x64 MSVC, and a Windows SDK |
| CMake | 3.24 or newer with Visual Studio 2022. 4.2 or newer with Visual Studio 2026. |
| Git for Windows | Used by the Git Bash shell integration test |
| Inno Setup and PowerShell 7 | Inno Setup 6.3 or newer builds the installer. PowerShell 7 runs the package verifier. |

From the repository root, run the build in PowerShell, then launch the Release executable.

```powershell
.\scripts\build.ps1
.\build\Release\Still.exe
```

The script selects a Visual Studio generator, downloads and verifies the pinned Ghostty VT archive and Microsoft ConPTY NuGet package, builds the application and runtime files, and runs CTest. Keep local builds under `build\`. To switch Visual Studio versions or recover from an incompatible CMake cache, choose a fresh output directory.

For direct CMake builds, set `GHOSTTY_ARCHIVE` to the pinned ZIP and `CONPTY_ROOT` to the extracted Microsoft ConPTY NuGet package. CMake verifies the Ghostty archive before extraction and checks the runtime binary hashes. If an existing cache uses the legacy `GHOSTTY_ROOT` directory hint, pass `-U GHOSTTY_ROOT -DGHOSTTY_ARCHIVE=<zip-path>` when reconfiguring.

Windows CI enables `-WarningsAsErrors`. Use the same switch to reproduce its compiler warning checks locally.

```powershell
.\scripts\build.ps1 -BuildDirectory build\vs-fresh
```

If Windows PowerShell blocks local scripts, launch the build with a process-scoped execution policy.

```powershell
powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File scripts\build.ps1
```

## Run tests

Use the CTest executable from the same CMake installation as the build. Run the whole suite or select the native window scenarios.

```powershell
ctest --test-dir build -C Release --output-on-failure
ctest --test-dir build -C Release -R window-regressions --output-on-failure
```

| CTest entry | Coverage |
| --- | --- |
| `git-bash-integration` | Shell launch and I/O, representative terminal applications, and native and VT input paths |
| `cli-profiles` | Detection of installed CLI commands, custom profile precedence, and Windows script launcher arguments and working directory |
| `shell-integration` | Automatic shell integration, prompt markers, working-directory reporting, and cursor settings |
| `clipboard-paste` | Clipboard formats and paste errors on a private Windows clipboard |
| `config-fuzz` | Seeded mutations of OSC 7 directory reports, command-line options, and INI documents |
| `ghostty-loading` | Runtime dependency loading and failure handling |
| `window-regressions` | Rendering, tab and pane behavior, input, search, paste, and recovery after a lost session update |
| `settings-reload` | Startup parsing, save validation, and live reload of the same configuration files |
| `shutdown-deadline` | Isolation while another window remains open, and the deadline for quitting after the last window closes |

Set `STILL_TEST_BASH` to the full path of a Git for Windows `bin\bash.exe` to test that installation. Set `STILL_TEST_CODEX` to the full path of an installed Codex CLI executable to include its sign-in-screen and quit check using a temporary Codex configuration.

With `STILL_TEST_CODEX` set, the smoke executable can check Win32 clipboard formats and Codex image attachment on a private Windows clipboard. The preview test requires a Codex release that sends Kitty image previews.

The `graphics-transport` CTest checks capability replies through ConPTY, decoded pixels, image placement, and animation. Set `STILL_TEST_INLINE_VIDEO` to a local video file to exercise Media Foundation playback as part of this test. The `graphics-window` test checks layering and split clipping with Direct2D.

```powershell
.\build\Release\still-smoke.exe --private-clipboard
.\build\Release\still-smoke.exe --private-clipboard-preview
```

For terminal UI changes, also exercise typing and keybindings, multiline paste with a trailing newline, selection and scrolling while output arrives, and split resizing. If the application offers both inline and alternate-screen layouts, check both.

Set `STILL_TEST_HEADER_SCREENSHOTS` to an existing directory to have `window-regressions` save the rendered dark and system-color title bars. The test exercises the high-contrast drawing path with the current Windows system colors. Pull request builds attach these captures to the Windows CI run.

For release candidates, record a desktop smoke test on Windows 10 22H2 (build 19045), including launch, typing, multiline paste, split resizing, and session shutdown. The hosted Windows Server runners complement this check.

## Run static analysis and fuzz testing

Windows CI runs MSVC static analysis and instruments the configuration fuzz test with AddressSanitizer on the Windows 2022 runner. The Windows 2025 runner also runs the fuzz test. Reproduce the analysis build with the Visual Studio **C++ AddressSanitizer** component installed.

```powershell
.\scripts\build.ps1 -BuildDirectory build\analysis -WarningsAsErrors -Analyze -FuzzAddressSanitizer
ctest --test-dir build\analysis -C Release -R "^config-fuzz$" --output-on-failure
```

The default fuzz run mutates 20,000 inputs per parser using seed 127355. It checks that accepted directory reports produce stable local Windows paths and that command-line options maintain their success and error invariants. The INI cases exercise the same decoder as file loading, including BOMs, mixed line endings, and duplicate keys. They edit and decode the document again to verify the effective values and preservation of unrelated settings. To repeat a failure or try another seed, pass the seed and case count to the Release fuzz executable. Run an AddressSanitizer build from an x64 Visual Studio developer shell.

```powershell
.\build\Release\still-config-fuzz.exe 127355 200000
```

## Find the code

| Area | Location |
| --- | --- |
| Process entry and HWND message dispatch | `src/main.cpp`, `src/window.cpp` |
| Header, split geometry, and hit testing | `src/window_layout.cpp`, `src/window_geometry.cpp` |
| Window keyboard, mouse, and IME routing | `src/window_input.cpp` |
| Tabs, panes, and session lifetime | `src/window_sessions.cpp` |
| Window rendering, UIA snapshots, and frame benchmarks | `src/window_view.cpp`, `src/window_benchmark.cpp` |
| Clipboard and dialogs | `src/clipboard.cpp`, `src/window_dialogs.cpp` |
| Shell startup, ConPTY I/O, and session workers | `src/terminal_session.cpp` |
| Runtime verification and dependency loading | `src/terminal_runtime.cpp` |
| Render snapshots and shared image composition | `src/terminal_frame.cpp`, `src/graphics.cpp` |
| Graphics sequences and inline placements | `src/terminal_graphics.cpp`, `src/terminal_image_placement.cpp` |
| Kitty Windows media and indexed color, Sixel decoding, and OSC 1337 media decoding | `src/kitty_protocol.cpp`, `src/kitty_image.cpp`, `src/sixel.cpp`, `src/png.cpp`, `src/inline_media.cpp` |
| Ghostty VT state and terminal interaction | `src/terminal.cpp` |
| Session keyboard encoding and runtime diagnostics | `src/keyboard.cpp`, `src/diagnostics.cpp` |
| Direct3D 11, Direct2D, DirectWrite, and the glyph atlas | `src/graphics.cpp`, `src/text_atlas.cpp` |
| INI document decoding, editing, and saving | `src/config_document.cpp` |
| Configuration values, shell lookup, and environment | `src/config.cpp` |
| Win32 handle and temporary file ownership | `src/win32_resource.h` |
| Shell integration scripts | `scripts/still-integration.bash`, `scripts/still-integration.ps1` |
| Windows UI Automation providers and text ranges | `src/accessibility.cpp`, `src/accessibility_text.cpp` |
| Regression scenarios and Windows CI | `tests/` and `.github/workflows/windows-ci.yml` |

The window thread owns the split tree, the focused pane, and the published frame. Each pane is either a leaf with a terminal or a branch with two children. Tab focus points to one of its leaves. Session IDs stay with the terminal instance and are never transferred on restart. The window resolves an update by ID when consuming it, so queued updates for retired sessions are harmless.

ConPTY workers publish terminal changes and coalesce wakeups. When posting a window message fails, the same session stays pending and an auto-reset event wakes the window thread to dispatch it. Code that captures the Ghostty snapshot takes `terminalMutex_` before `snapshotMutex_`. Pixel conversion in the frame path runs after releasing `terminalMutex_`.

For a pull request, describe the user-visible change and how you verified it. Include screenshots for visible UI changes and check Windows CI before requesting review.

## Publish a release

Start every change on a new branch from the latest `main` and open a pull request into `main`. Windows CI builds, tests, and checks packages for those pull requests. Merge changes at the current version when you want to group them into a later release.

When a change is ready to ship on merge, bump the version in `CMakeLists.txt` in that same pull request. For changes already merged, open a pull request just for the version bump. Change the numeric `project` version when needed and set `STILL_VERSION_SUFFIX` to the desired channel and sequence. For example, `0.4.8-beta.3` can advance to `0.4.8-beta.4`, `0.4.8-rc.1`, or `0.4.8` with an empty suffix. A numeric version bump starts a new sequence. Merge one release bump at a time and let its publish job finish before merging the next bump.

The release plan also accepts a lower version when `origin` has no tags. The reset version follows the same build, test, and publication flow as a version bump, including stable release approval when the suffix is empty.

On a push to `main` in `katzzy/Still`, **Windows CI** compares the version before and after the push. Both Windows runners must pass. The publish job uses the artifacts verified on `windows-2025`, checks the package hashes and source commit, creates an annotated `v<version>` tag on that commit, uploads the four files to a draft with generated release notes, and publishes the draft. Alpha, Beta, and RC releases are marked as prereleases. A release with an empty suffix becomes the latest stable release after approval.

Before the first stable release, create a `release-stable` environment under **Settings → Environments**. Restrict deployments to `main`, add the required reviewers, and set the environment variable `STILL_STABLE_RELEASE_ENABLED` to `true`. For a repository with a single eligible maintainer, leave **Prevent self-review** off so that maintainer can approve. When the publish job pauses, use **Review deployments** in the Actions run. [GitHub environment protection rules](https://docs.github.com/en/actions/reference/workflows-and-actions/deployments-and-environments#required-reviewers)

If publishing fails, use **Re-run failed jobs** on the original version-bump run to reuse the verified artifact. The publish job can resume a draft with matching attachments. An existing tag pointing to a different commit, an attachment with a different hash, or a newer tag stops publication. If fixing a failed build requires another source commit, open a new version-bump PR with that fix. A push at the same version does not request a new release.

## Package a release

Keep release ZIPs, installers, and checksum manifests under `dist\`. Use a fresh subdirectory for each version because the verifier expects one checksum manifest per directory. The build script verifies the complete package before publishing it to a new directory. The default output is `dist\<version>`, using the version generated by CMake. To package the same version again, pass a fresh `-OutputDirectory`. Edit `installer/payload.txt` to change the files shipped in the ZIP and installer. The package verifier reads the same manifest.

Set `STILL_VERSION_SUFFIX` for a prerelease, for example `-alpha.1`. Windows file and manifest version numbers use the numeric project version. Use local packaging to inspect packages and reproduce installer issues.

```powershell
.\scripts\build.ps1 -Package -OutputDirectory dist\candidate
pwsh -File .\scripts\verify-package.ps1 -Directory dist\candidate
```

Packaging builds and tests the application, then creates the portable ZIP, installer, `SHA256SUMS-<version>.txt`, and `PROVENANCE-<version>.json`. The provenance records the source revision and working tree status, tool versions, dependency pins, signatures, and payload hashes. The portable ZIP contains the executable, runtime files, licenses, sample configuration, and both user guides. Verification checks the package hashes, PE versions, and the portable ZIP hash embedded in the installer. It then checks the expected files and runs the dependency check from a directory whose name contains spaces and non-ASCII characters. The install lifecycle also compares the installed files against the portable payload.

Both packages include the Ghostty license from the verified Windows ZIP. The versioned files under `licenses/` supply the notices for code linked into Ghostty VT and the upstream Windows Terminal license and notices. ConPTY 1.25.261109001 uses the files from the Windows Terminal [v1.25.3131.0 source tag](https://github.com/microsoft/terminal/tree/v1.25.3131.0).

`Still.exe` embeds the Regular, Bold, Italic, and Bold Italic faces from the JetBrains Mono v2.304 TrueType release archive. The source archive has SHA-256 `6f6376c6ed2960ea8a963cd7387ec9d76e3f629125bc33d1fdcd7eb7012f7bbf`. Both packages include the upstream SIL Open Font License. [JetBrains Mono release](https://github.com/JetBrains/JetBrainsMono/releases/tag/v2.304)

To verify Explorer integration, configuration preservation, and uninstall cleanup, run the installer lifecycle check from a disposable Windows user profile. Add `-PreviousInstaller <path>` to cover upgrades.

```powershell
pwsh -File .\scripts\verify-package.ps1 -Directory dist\candidate -InstallLifecycle
```

To sign the application and installer before hashing, supply `-SigningThumbprint <thumbprint>`, `-SignTool <path>`, and `-TimestampUrl <url>` with `-RequireSigned` to the build script. Pass `-RequireSigned` to the verifier to require valid signatures.

## Validate a dependency update

Run **Windows CI** manually, choose `ghostty` or `conpty`, and provide the upstream version and independently verified hashes for the archive and runtime DLL. A ConPTY update also needs the hash for `OpenConsole.exe`. The candidate workflow changes the selected manifest for that run and exercises native input, rendering, packaging, and the installer lifecycle. Push and pull request builds use the checked-in pins.

To run the same validation locally, pass the candidate details to `scripts\dependency-candidate.ps1` with a fresh `-OutputFile`. Pass that manifest to `scripts\build.ps1 -Package` using `-GhosttyManifest` or `-ConptyManifest`. Choose fresh build and package directories and, if needed, use `-DependencyDirectory` for a separate download cache. Verify the resulting package.

Before packaging a new dependency version, add its upstream license and notice files under `licenses/<component>/<version>/` and update `installer/payload.txt` if the file list changes. Run candidate CI from the branch containing those files. Review the upstream changes and hashes before updating the matching dependency manifest in the repository.

## Measure startup and rendering

See the published baseline in the performance report ([English](performance.md) · [简体中文](performance.zh-CN.md)). Build Release and run the benchmark from the repository root in an interactive Windows desktop session. It uses the system Windows PowerShell with `-NoProfile` and isolates Still's configuration under `build/`.

```powershell
.\scripts\benchmark.ps1 -Count 10 -Updates 60 -OutputFile build\performance.json
```

Each scenario alternates hardware and WARP launches. Startup measures the first successful DXGI present and the PowerShell readiness marker received over ConPTY. The rendering scenarios maximize Still and send numbered screen updates. `Sparse` rewrites one row, `Full` replaces the text and colors throughout the grid, and `Scroll` appends 120 colored lines per update. Select `SmallScroll` to add three colored lines per update while preserving the first row for the frame marker. Each update waits for its first successful present before the shell writes the next one. The rendering results include update latency through P99, present intervals, process CPU cycles per update, and the fraction of text rows drawn.

Use `-Scenario` to run selected scenarios, `-Backend Hardware` or `-Backend Warp` to run one backend, and `-Executable` to select another instrumented build. For comparable rendering results, keep the window on the same monitor and leave its size unchanged during the run. The JSON includes the grid dimensions, individual update latencies, paint-and-present timings, row counts, and the location of the event logs.

Use `-TraceStages` to measure the output marker's arrival, parsing of its ConPTY read, the frame timer, frame capture, drawing, `EndDraw`, and `Present`. The timer may start while the shell is still writing a large update. The stage trace reaches the return from `Present`.

Install Alacritty and run the comparison in an interactive session with the benchmark windows unobstructed. Each terminal streams the same Windows PowerShell output at a fixed text width on the same monitor, with Consolas at 12 pt and the same character grid. The script sizes Alacritty to match the measured grid in maximized Still and requires each terminal to report matching dimensions before it starts the workload. The observer samples the desktop for the final color marker and records the terminal process's CPU cycles and working set. Use `-Still` and `-Alacritty` to select other executables. Use `-Marker Row` to update five central rows at the end, and `-BatchDelayMs 0` to measure streaming without fixed batch sleeps.

```powershell
.\scripts\compare-alacritty.ps1 -Count 10 -Batches 100 -OutputFile build\alacritty-comparison.json
.\scripts\compare-alacritty.ps1 -Count 10 -Batches 100 -FullViewport -OutputFile build\alacritty-full-viewport.json
.\scripts\compare-alacritty.ps1 -Count 10 -Batches 100 -FullViewport -BatchDelayMs 0 -Marker Row -OutputFile build\alacritty-full-viewport-burst.json
```
