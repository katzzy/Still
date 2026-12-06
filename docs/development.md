# Building and releasing Still Terminal

[Home](../README.md) · [简体中文首页](../README.zh-CN.md)

## Prerequisites

- Windows x64 and Visual Studio or Visual Studio Build Tools with **Desktop development with C++**, including MSVC x64 and a Windows SDK.
- CMake 3.24 or newer for Visual Studio 2022. Use CMake 4.2 or newer for Visual Studio 2026.
- Git for Windows for the Git Bash integration test.
- Inno Setup 6.3 or newer to build the installer and PowerShell 7 to run the package verifier.

## Build and test

From the repository root, run the build script in PowerShell.

```powershell
.\scripts\build.ps1
```

If Windows PowerShell blocks local scripts, use `powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File scripts\build.ps1`. This applies the policy to that process.

The script selects a Visual Studio generator, downloads and verifies the pinned Ghostty VT archive and Microsoft ConPTY NuGet package, and builds `build\Release\Still.exe` with its runtime files. It runs CTest by default. If you change Visual Studio versions or have an incompatible CMake cache, use a fresh output directory.

```powershell
.\scripts\build.ps1 -BuildDirectory build\vs-fresh
```

To repeat the tests after a build, use the same CMake installation’s CTest. Set `STILL_TEST_BASH` to a Git for Windows `bin\bash.exe` to select a specific Git Bash installation. Set `STILL_TEST_CODEX` to the absolute path of an installed Codex CLI executable to include its sign-in-screen and quit check with a temporary Codex configuration directory.

With `STILL_TEST_CODEX` set, run `.\build\Release\still-smoke.exe --private-clipboard` to check Win32 Unicode and HTML clipboard formats and Codex image attachment. The probe creates a private Windows clipboard and uses a local Codex test configuration.

Use `--private-clipboard-preview` with a Codex release that supports Kitty previews to verify it sends thumbnail pixels with Still's default configuration.

Use `still-smoke.exe --image-command <Still.exe> <large.png>` to check that a large PNG remains visible after two consecutive native previews in the same PowerShell 7 pane. The source-only PowerShell protocol fixture can be tested with `--image-script <show-image.ps1> <large.png>`.

```powershell
ctest --test-dir build -C Release --output-on-failure
```

| CTest entry | Coverage |
| --- | --- |
| `git-bash-integration` | Shell launch and I/O, representative terminal applications, and native and VT input paths |
| `ghostty-loading` | Runtime dependency loading and failure handling |
| `window-regressions` | Rendering, tab and pane behavior, input, search, paste, and window lifecycle |
| `shutdown-deadline` | Deadline for quitting when a session stalls during shutdown |

For a TUI change, also check interactive typing and keybindings, multiline paste with a trailing newline, selection and scrolling while output arrives, and resizing a split. Exercise both inline and alternate-screen layouts when the app offers them.

## Package and verify

The packaging command builds and tests the application, then creates the portable ZIP, installer, and `SHA256SUMS-<version>.txt`. The version comes from `CMakeLists.txt`. Use a fresh output directory for each version because the verifier expects one checksum manifest per directory.

```powershell
.\scripts\build.ps1 -Package -OutputDirectory dist\candidate
pwsh -File .\scripts\verify-package.ps1 -Directory dist\candidate
```

The portable package contains the executable, its runtime files, licenses, sample configuration, and the documentation linked from the README. The verifier checks the package hashes, extracts the ZIP to a path containing spaces and non-ASCII characters, and runs the dependency check.

To verify Explorer integration, configuration preservation, and uninstall cleanup, run the installer lifecycle test in a disposable Windows user profile. Add `-PreviousInstaller <path>` to test an upgrade.

```powershell
pwsh -File .\scripts\verify-package.ps1 -Directory dist\candidate -InstallLifecycle
```

For signed packages, supply `-SigningThumbprint <thumbprint>`, `-SignTool <path>`, and `-TimestampUrl <url>` to the packaging command along with `-RequireSigned`. The build signs the application and installer before computing package hashes. Pass `-RequireSigned` to the verifier to require valid signatures.

## Validate a dependency update

Run **Windows CI** manually and choose `ghostty` or `conpty`. Supply the upstream release version plus independently verified archive and runtime DLL hashes. A ConPTY candidate also needs the hash of `OpenConsole.exe`. The workflow changes one input manifest for the candidate build and runs the native input, rendering, packaging, and disposable-profile installer checks. Push and pull request builds continue to use the checked-in pins.

For a local run, pass the same values to `scripts/dependency-candidate.ps1` with a fresh `-OutputFile`. Supply that file to `scripts/build.ps1 -Package` as `-GhosttyManifest` or `-ConptyManifest`. Use fresh build and package directories, and use `-DependencyDirectory` to isolate the download cache if needed. Run `verify-package.ps1` on the package output. Review the upstream changes and hashes before updating only the matching checked-in manifest. Reverting that manifest and rebuilding restores the previous release combination.

## Source map

| Area | Location |
| --- | --- |
| Process entry and HWND message dispatch | `src/main.cpp`, `src/window.cpp` |
| Header, split geometry, and hit testing | `src/window_layout.cpp`, `src/window_geometry.cpp` |
| Window keyboard, mouse, and IME routing | `src/window_input.cpp` |
| Tabs, panes, and session lifetime | `src/window_sessions.cpp` |
| Window rendering, UIA snapshots, and frame benchmarks | `src/window_view.cpp`, `src/window_benchmark.cpp` |
| Clipboard and dialogs | `src/window_dialogs.cpp` |
| Shell sessions, ConPTY, and Ghostty VT | `src/terminal.cpp` |
| Session keyboard encoding and runtime diagnostics | `src/keyboard.cpp`, `src/diagnostics.cpp` |
| Direct3D 11, Direct2D, and DirectWrite rendering | `src/graphics.cpp` |
| INI parsing, shell lookup, and environment | `src/config.cpp` |
| Windows UI Automation providers | `src/accessibility.cpp` |
| Regression scenarios and Windows CI | `tests/` and `.github/workflows/windows-ci.yml` |

## Measure startup and rendering

```powershell
.\scripts\benchmark.ps1 -Count 10 -OutputFile build\startup.json
.\scripts\benchmark.ps1 -Count 10 -Stress -OutputFile build\stress.json
```

The script measures the first presented frame and when Git Bash can execute a command. `-Stress` adds a stream of terminal output and measures input-to-echo presentation latency, failed presents, and the longest gap between presents. Use `-Executable` for a build outside the default output directory, `-CleanBash` to skip Bash startup files, and `-Warp` to force software rendering. Record the OS, shell version, executable, and benchmark options with any results you share.
