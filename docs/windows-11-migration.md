# Still 0.2 Windows 11 migration

**Resume at the [Phase 13 checkpoint](architecture-progress.md) using the [completion plan](architecture-completion.md).** The [remaining Phase 12 checks](#remaining-phase-12-acceptance-checks) carry into 13.8. Local x64 stabilization passed on Windows build 26300. Keep using `refactor/windows-11-architecture` while it is unmerged. The reference revision is `016b2de`. The 0.2 name identifies the roadmap. The project version remains `0.1.0-alpha.7` until an explicit release request.

Read [repository instructions](../AGENTS.md), [ownership](ownership.md), [architecture contracts](architecture.md), [development](development.md) and [release rules](releases.md). Check the working tree, fetch the latest main and compare the branch log before editing. Preserve subsequent work and follow the current instructions if the branch has merged.

## Decisions to keep

- Target Windows 11 24H2 (26100) and newer on native x64 and ARM64, MSVC C++23 and SDK 26100+. Keep a modular single process with internal object libraries and the existing Win32 UI thread.
- Preserve pinned Ghostty VT and bundled ConPTY, snapshot compatibility, shell integration and common CLI launch paths. Keep input ordering, VT and frame locking, bounded media jobs, session retirement and WARP recovery. A change in system ConPTY behavior does not change the bundled backend.
- Internal APIs, user configuration, command names and paths may change. **Start with the new defaults. Import legacy settings only after explicit user selection, preview and confirmation.** Leave the original INI and custom resources untouched. No automatic migration on launch, upgrade or portable use.
- Continue using Still controls, PopupMenu and native system dialogs. Keep keyboard and IME behavior, accessibility, system colors, DPI awareness and reduced motion. No UI framework replacement, D3D12 migration, persistent session daemon, cross-process tab sharing or forced switch to MSIX.
- Create small, independently verified commits. Sign each through SignRelay, verify the signature and push the work branch without tags. Update this checkpoint after each phase. PRs, release preparations, publication and history rewrites need separate requests.

## Completed work and remaining checks

| Phase | Commits | Delivered |
| --- | --- | --- |
| 0. Baseline | `33f2d45`, `ecd6a39` | Stale menu and repeated close tests, ownership contracts, local Release, UI and performance baseline |
| 1. Windows 11 | `b908d57` | SDK and C++23 requirements, installer and portable build gates, documented DWM dark mode, x64 package verification |
| 2. Modules | `a760772`, `73d0ac4` | Shared object libraries, separate ABI variants for test macros, 47 implementation files moved and direct include checks |
| 3. Application | `db44b3e` | Application loop, shutdown coordination, window enumeration, handle generation checks and lifecycle transitions including cancelled saves |
| 4. Window routing | `675afb2` | Menu, chrome and update routing, file task implementation and tests, search scheduling tied to the initiating session |
| 5. Workspace and sessions | `ed8ee07`, `4b141e8`, `26db430` | Application-owned session registry, exclusive movable pane bindings, live tab transfer, window notification and DPI rebinding, topology separated from live state |
| 6. Commands | `acf27f2`, `0cd349b` | Hierarchical command registry, keymap and guide migration, shared command state and routing, stale selection and live transfer checks |
| 7. Configuration | `46e2532`, `c1dc1ce`, `bcaea8d`, `250b586`, `47f38c7` | Pinned toml++, TOML v2, transactional reload, manual legacy import, separate data paths and edit tests |
| 8. Windows 11 design and chrome | `3d58f79`, `b4e8391`, `72f0224` | Shared typography, dimensions and motion, native caption hit tests, Mica Alt and Mica with opaque terminal rendering |
| 9. Settings | `09636d7`, `b98c27f`, `4cbd6d6` | Separate model, navigation, page host and preview, ten searchable pages, draft markers, reset and conflict handling |
| 10. Rendering | `1c823b6`, `57b3ddc`, `0d7288d` | Shared adapter devices, isolated presenters, font and DPI cache reuse, optional composition layers and scheduling benchmark |
| 11. Windows integration | `0a5f6d6`, `8001789`, `3780a9c`, `3690632` | Explorer command and launch fixture, optional signed identity, classic fallback, Jump List tasks and Windows notifications |
| 12. Stabilization | `b819fca`, `5b4553e`, `f3ef3c3`, `6e5e6fc`, `c74ff4e`, `83bafa1`, `5b85929` | Fixture split, strict INI parsing, static analysis, bilingual guides, input measurements, upgrade cleanup and bounded WARP wake |

The code still calls the window facade `Window`. Some controllers remain member functions, and the application loop still owns shared timer state. Complete the remaining separations alongside their owning phases. The module test checks direct includes and friends. It cannot prove runtime ownership.

### How to exercise Phase 5

Open two windows from one running instance. Split a tab, rename it, start a shell job and open the command palette. Filter for **move tab**. Use **Move Tab to New Window** or **Move Tab to Another Window**. The latter selects another eligible visible window in this process. The commands have no default bindings. Their current IDs are `tab.moveToNewWindow` and `tab.moveToNextWindow`.

Check split ratios, focus, shell output, keyboard input, multiline paste and interactive divider movement. Move across monitors of different scale, then close the old host. A transfer of the final tab closes the source. Pending file operations, loading snapshots or an unavailable receiver can prevent a transfer. A rejected transfer must retain the original tree. The receiving window starts without launching an extra shell.

### Phase 5 verification record

- Local x64 Release at `26db430` passed 18 of 20 CTest entries with zero failures. The optional `inline-video` and `codex-interaction` entries skipped. Three more consecutive window regression runs passed. Logs and screenshots are in `build/phase5/`.
- The window test moves a live split twice and checks object identity, receiver notifications, failed receiver preparation and source shutdown. The component test covers focus and a custom title when both workspaces retain tabs. The UI benchmark matched the four baseline counts for redraws, hover snapshots, changed pane snapshots and divider layouts.
- One earlier Kitty image click test failed during a screenshot run. It did not recur on repeat runs. The test now distinguishes normal click, application capture, modified click and keyboard restoration failures. Investigate if it recurs.
- The desktop prevented the test palette from taking foreground focus. Screenshots show the actual popup without activation in dark and system-color modes. Real foreground input, cross-monitor DPI changes, system-wide contrast switching, physical drag and paste, ARM64 and OS version boundary machines still need verification. Local package verification was last run at Phase 1.

### Phase 6 — Command registry and routing

- [commands.inc](../src/commands.inc) defines 60 bindable actions and 21 actions supplied by menus or controls. Each entry separates the display label and hierarchical ID. The ID prefix gives the category. Definitions also record context, tab number, repeat behavior and any legacy name. All three presets, the example, settings and both user guides use the new IDs.
- [window_commands.cpp](../src/ui/window_commands.cpp) handles command state and dispatch. Shortcuts, Leader, title-bar controls, menus and the palette share the same execution checks. Menu choices carry a one-use ticket and must match the originating configuration generation and focused session. A pending move cannot silently switch to another receiver. Re-resolve the sender after dispatch before touching its input state.
- Search for `tab.select` in the palette to see the checked current tab, hints and disabled rows. Try `settings.open` in the palette and shortcut editor. Test disabled bindings with `terminal.paste=none` and enable Leader with `window.leader=F12`. The session switcher and recent command ordering remain available.

### Phase 6 verification and handoff

- Local x64 Release passed 18 of 20 CTest entries with zero failures on both implementation commits. Optional `inline-video` and `codex-interaction` skipped. The first registry run exposed a legacy name in the link modifier parser. The corrected build passed resource, window and settings checks.
- Tests cover registry and legacy lookup, duplicate overrides and chord conflicts, ID search, disabled and checked states, repeat handling, stale menus, changed focus and both transfer commands. A test destroys the chosen receiver before dispatch with a different window available. Moving the last tab by shortcut exercises synchronous sender destruction.
- Three additional consecutive window regression runs passed. The UI benchmark matched the baseline counts for redraws, hover snapshots, changed pane snapshots and divider layouts. Logs and real popup captures in dark and system-color modes are under `build/phase6/`. Automated checks exercise keyboard routing, paste review and divider dragging. Physical input, foreground palette activation, system-wide contrast switching, mixed-DPI desktops and ARM64 remain unverified.

### Phase 7 — ConfigService and TOML v2

- Installer and portable builds share UTF-8 `%LOCALAPPDATA%\Still\config.toml`. The [example](../config.toml.example) uses `version = 2` and explicit tables. [toml_document.cpp](../src/config/toml_document.cpp) validates names, types, ranges and limits, records source locations and edits original byte ranges. The vendored toml++ 3.4.0 header and MIT license are SHA-256 checked by CMake.
- [ConfigService](../src/ui/window_config.cpp) watches the file and preset directories. A newer reload supersedes pending results. The UI prepares fonts and bindings for every live target, preserves zoom offsets, releases keys using the previous encoder, commits and then notifies windows. Invalid reloads leave active settings in place.
- [ConfigPaths](../src/config.h) separates `themes`, `keymaps`, `fonts`, `state`, `cache` and `logs`. Window geometry uses `state/window-size`. Cache and log directories are reserved for disk consumers. The application does not create empty directories on startup. Presets retain their INI format and inheritance. Copy custom resources manually and use hierarchical command IDs in keymap copies.
- Only **Settings → Advanced → Import legacy INI…** reads a selected legacy file such as `%LOCALAPPDATA%\Still Terminal\config.ini`. Review mapped fields, unsupported entries and conflicts before confirming. Duplicate mappings and invalid candidates block import. Source and destination changes invalidate the preview. Ordinary saves keep `config.toml.bak`, confirmed imports retain a unique `.import.bak` when replacing a file and concurrent replacements retain the displaced version. The original INI stays untouched.

### Phase 7 verification and handoff

- Local x64 Release with warnings as errors passed 18 of 20 CTest entries with zero failures. Optional `inline-video` and `codex-interaction` skipped. Both window and settings suites passed three consecutive runs. Checks include clean startup with an old INI present, UTF-8 and long paths, typed errors and locations, comments, conflicting writes, cancelled and stale previews, failed preparation, backups, resource changes, stale generations and two-window zoom retention.
- Each parser passed 200,000 fuzz cases with seed `127355`. The UI benchmark reported zero same-target redraws, zero hover snapshots, one changed-pane snapshot and one layout for 40 moves. A single hardware startup sample exercised the TOML benchmark fixture without establishing a performance baseline.
- The first package probe caught setup loading Ghostty while only Still.exe was present. Installer preferences now validate typed TOML and setup choices without loading runtime dependencies. The local ZIP and Inno Setup package passed verification with a simulated legacy file. No Windows file signature or release was requested. Logs and screenshots under `build/phase7/` include dark and system-color settings and import dialogs.
- Remaining checks require ARM64 and a disposable Windows profile for a real install, previous-version upgrade and uninstall. The automated dialog test exercises cancellation and direct confirmation of the import plan. Verify the native file picker, physical input, mixed DPI and OS-wide contrast switching on a desktop. Phase 9 moved the manual import entry to Advanced.

### Phase 8 — Windows 11 design and chrome

- [UI metrics](../src/ui_metrics.h) share Segoe UI Variable Text, Segoe Fluent Icons, a 4 DIP unit, 4/8 DIP radii, 32 DIP tab and menu targets, a 40 DIP title bar and a 160 ms pane focus cue. The cue and animated progress honor system animation preferences and high contrast. Keep the permanent active pane marker.
- [Shared chrome](../src/ui/window_chrome.cpp) owns frame margins, borders, rounded corners, resize precedence and title bar hit testing. Keep tab controls in the client area and blank space draggable. The main window and maximizable viewer expose `HTMAXBUTTON` for Snap Layouts. Settings keeps its fixed size.
- DWM supplies Mica Alt behind the main strip and Mica behind the Settings caption. The [presenter](../src/render/graphics.cpp) uses a single premultiplied DirectComposition surface below child controls. Clear the extended HWND strip as well as the GPU strip. Copy cached title pixels including alpha and keep the terminal opaque. Settings preserves GDI text and glyph alpha. Contrast mode, disabled effects and unavailable composition use solid system title colors. The ordinary HWND presenter and WARP recovery remain available.
- See Phase 10 for device sharing and measurements of the optional layers and worker schedule.

### Phase 8 verification and handoff

- Windows build 26300, x64 Release with warnings as errors. CTest passed 18 of 20 entries with zero failures. Optional `inline-video` and `codex-interaction` skipped. The first layout pass exposed a compact tab width regression. An alpha-enabled frame also changed direct text antialiasing. Both fixes retain the previous layout and pixel assertions.
- Window tests exercise keyboard focus, paste review, split dragging, caption buttons, resize edges, disabled effects, cache reuse, alpha at the pane boundary and simulated `WM_DPICHANGED` moves at 100%, 125%, 150%, 175% and 200%. Offscreen captures cover hover, pressed states and system colors. Actual desktop captures on one 96 DPI display exposed a white backing bitmap that was invisible in GPU readback. After clearing the extended strip, dark and light captures showed both materials and the configured opaque terminal background.
- Compared `b4e8391` with `72f0224` on the same monitor, 160 × 44, 10 runs of 60 updates per workload on hardware and WARP, including SmallScroll. No presents failed. Startup first-frame medians changed from 72.79 to 70.42 ms on hardware and 49.53 to 48.12 ms on WARP. Hardware throughput stayed within 0.6%. The largest throughput decrease was 2.6% on WARP Full. UI counts remained 0 redraws, 0 hover snapshots, 1 changed-pane snapshot and 1 layout for 40 moves.
- WARP Sparse update P95 rose from 21.10 to 28.53 ms in the first comparison. Two reversed-order repeats did not reproduce it. With stage tracing the pair measured 20.66 and 18.36 ms, with most time in the frame timer. Without tracing it measured 19.94 and 17.02 ms. Three four-second idle samples per build showed median process CPU time of zero at timer resolution and median working sets of 54.40 and 54.43 MiB. These are local measurements.
- Keep local captures, logs and raw measurements in `build/phase8/`. Outstanding desktop checks include the Shell Snap flyout, physical input, cross-monitor moves with different scale factors and OS-wide contrast and transparency changes. Repeat on Windows 11 24H2 and ARM64.

### Phase 9 — Settings

- [Navigation and page host](../src/ui/settings_page.h) track the filtered page list, child controls and generation. Validate the generation, parent, ID and HWND before dispatching a deferred rebuild. Rebinding a profile, keyboard command or color role also invalidates stale work.
- [SettingsModel](../src/settings_model.h) resolves launch profiles, pending values and reset scope. [SettingsDraft](../src/settings_draft.h) retains the original values for conflict checks. The [preview controller](../src/ui/settings_preview.h) shares one buffered preview across Appearance, Font and Workspace without changing running terminals.
- The [page schema](../src/settings_schema.h) orders General, Appearance, Profiles, Terminal, Font, Keybindings, Workspace, Privacy, Advanced and About. Ctrl+F filters the navigation list. Enter opens a result and focuses a matching visible field. The command filter remains separate. Advanced retains the manual INI picker, preview and confirmation. About owns updates.
- Mark unsaved fields and pages. Reset a field or a page in the draft. Profiles resets only arguments, working directory and clipboard overrides for the selected custom profile. Keep its name, executable and environment. Report numeric and color errors on their page with the original TOML position when available. Preserve unrelated external edits and review conflicts on Apply.

### Phase 9 verification and handoff

- Windows build 26300, local x64 Release with warnings as errors. 18 CTest entries passed, zero failed. Optional `inline-video` and `codex-interaction` skipped. Three additional `settings-reload` runs passed. UI benchmark counts matched baseline for redraws, hover snapshots, changed-pane snapshots and divider layouts.
- Regression cases cover rapid switches with a recycled sender, search and keyboard selection, preview updates, inherited values, reset scope, error focus, reverting across visits, conflict location, cancelling and confirming discard, and preservation of external file contents. The stale sender test caught dispatch checking only the HWND and ID before the generation guard was connected.
- Desktop captures under `build/phase9/` cover ten dark pages and selected light pages at 96 DPI. The window suite captured system colors, focus, disabled controls, navigation hover and an intentional file conflict using isolated configuration files. Remaining checks include physical keyboard and pointer input, screen readers, mixed-DPI moves, OS-wide contrast switching, Windows 11 24H2 and ARM64. No physical INI picker test was performed.

### Phase 10 — Rendering

- Share D3D11 and D2D devices on the UI thread by adapter LUID and backend. Recheck the nearest monitor on display changes and exclude removed devices and stale factories. Keep contexts, swap chains, presentation failures and WARP fallback local to each window. Scope DirectWrite caches to the resolved font, typography, points and DPI.
- Keep the Phase 8 path by default. The [opt-in prototype](development.md#rendering-experiments) draws above the DWM backdrop with one terminal swap chain and separate DirectComposition surfaces for chrome, dividers and overlays. Detach inactive surfaces and disable the extra layers on failure. Keep UI scheduling and published frames independent of the live VT.
- Windows build 26300, x64 Release with warnings as errors. 18 CTest entries passed, zero failed. Optional `inline-video` and `codex-interaction` skipped. Window and reload tests passed again with layers enabled. Cases cover peer isolation, WARP, font reuse, DPI invalidation, surface resize, removal and recovery. UI counters matched baseline (0 redundant redraws, 0 hover snapshots, 1 changed-pane snapshot and 1 layout for 40 divider moves).
- Reports under `build/phase10/` compare `b239cab` (`base.json`), shared devices (`shared.json`) and optional layers (`planes.json`). Each includes ten runs per backend and scenario at 160 × 44, 60 updates including SmallScroll, no failed presents. Hardware startup first frame was 70.48 / 71.55 / 71.06 ms and shell readiness 332.39 / 334.00 / 336.50 ms. Full throughput was 147.64 / 147.55 / 148.22 updates/s. Layered hardware Sparse first frame rose from 71.97 to 74.61 ms and WARP Scroll P95 rose from 20.55 to 23.44 ms. Keep layers experimental pending broader measurements.
- Default WARP Full P95 rose from 22.51 to 30.81 ms on the first run. Matched stage traces (`old.json`, `new.json`) showed 30.69 vs 27.58 ms, with frame timer P95 of 28.74 vs 25.77 ms. Sparse first frame also reversed (48.15 vs 47.43 ms). No repeatable regression in those samples.
- Hidden-window scheduling probe, UI vs worker median/P95 in ms, hardware 6.948/7.066 vs 6.944/7.052, WARP 6.940/7.016 vs 6.941/7.013. This measures handoff through Present return only. No clear benefit to moving presentation off the UI thread.
- Three alternating launches per binary using isolated cmd profiles, 900 × 410 windows and four seconds idle. Median single-window working set/private MiB was 52.25/46.29 vs 52.40/46.48, two windows in one process 68.36/78.99 vs 53.05/57.49. Process CPU ranged from 0 to 31.25 ms per interval. These short samples exclude child processes and GPU allocations.
- Desktop captures show dark and light split panes with search at 96 DPI. Remaining checks include physical keyboard, paste and divider drags, OS contrast changes, mixed DPI, multi-adapter moves, physical device removal, native ARM64, Windows 11 24H2 and input-to-display latency.

### Phase 11 — Windows integration

- Inno Setup keeps the per-user Explorer task and both classic commands. The optional [signed identity build](releases.md#package-a-release) adds an architecture-specific surrogate DLL, identity MSIX and deployment helper to the installer. The portable ZIP excludes them. Deployment errors are logged without aborting installation.
- Installed windows publish tasks for the default launch and available built-in shells. Background notifications use literal XML text, honor Windows notification settings and retain the long-command preference. Portable copies use the tray path. [Default-terminal delegation](architecture.md#default-terminal-delegation-feasibility) remains a feasibility note.
- Local Windows build 26300, x64 Release with warnings as errors, 19 CTest entries passed, zero failed. Optional `inline-video` and `codex-interaction` skipped. Classic installer and ZIP verification passed under `dist/phase11-final/`. The Explorer test activated the DLL directly, exercised selection and background launches through a folder view with spaces in the path, rejected file and missing targets and checked unload. Three repeat runs passed.
- Local evidence under `build/phase11/` includes SDK manifest validation and Inno tests with isolated AppId, shortcuts, config sentinel and registry paths. A prior installer fixture used the Phase 10 setup script and Phase 9 executable. Upgrade, reinstall, deselection, restoration and uninstall passed. Windows rejected the unsigned test MSIX, setup logged the failure and both classic commands remained. The machine's existing installation was left intact.
- Remaining checks require a trusted Windows signing certificate and disposable desktop profiles. Verify signed add, upgrade, removal, real Explorer surrogate activation, Jump List selection, toast delivery and system suppression. The window suite captured dark and simulated high-contrast pane markers. It tested task arguments and notification text independently of the system UI. Repeat on 24H2 and ARM64. Only x64 and x86 compiler tools were installed locally.

### Phase 12 — Stabilization and local verification

- Split helpers out of the smoke and window drivers into 16 fixture files without changing the CTest entry points. Removed the permissive INI reader and duplicate collapsing. Resource validation and manual import now see all fields. Added INI mutations and a duplicate-field invariant. Legacy command lookup remains available for diagnostics and manual import only.
- The SDK entry points inherit their declarations' SAL annotations. MSVC analysis initially flagged toml++ 3.4.0 equal-pointer handling and digit initialization. Reviewed both guards and scoped C6011 and C28199 exceptions to the pinned header include. The vendor file and integrity checks are unchanged.
- Windows 11 build 26300, x64 Release with warnings as errors. The final MSVC analysis build passed all 21 tests with PowerShell 7, a local H.264 sample and the native Codex CLI against a loopback fixture. The manual import suite covered rejection, confirmation, source preservation, conflicts and backups. The ASan fuzz executable passed seed 127355 with 200,000 cases per parser. Local unsigned ZIP and classic installer verification passed under `dist/phase12-x64/`. Logs under `build/phase12/` are local evidence.
- The isolated Inno run used the baseline and current payloads with redirected AppId, registry, shortcuts and configuration paths. Install, upgrade from `016b2de`, reinstall, task deselection, restoration and uninstall passed. Setup removed the original INI example and kept the edited copy on reinstall. Both configuration sentinels survived the install steps. The installer recognizes only the original LF and CRLF example hashes. See [unreleased notes](releases.md#unreleased-windows-11-migration-notes) and the updated English and Chinese guides.

### Matched desktop measurements

- Rebuilt `016b2de` and used the matching INI and TOML profiles. Ten launches per scenario and backend at 160 × 44, 60 updates including SmallScroll. No failed presents. UI counters on both revisions were 0 redundant redraws, 0 hover snapshots, 1 changed pane snapshot and 1 layout for 40 moves.
- Hardware startup first frame 73.11 → 72.86 ms, shell ready 314.49 → 314.46 ms and Full throughput 147.57 → 146.88 updates/s. WARP Scroll initially fell from 64.08 to 60.69 updates/s. Reverse-order traces showed frame timer P95 of 20.08 → 25.98 ms while drawing stayed near 0.4 ms. Foreground small WARP frames now use the precise wake at the same 10 ms deadline as the fallback. Background windows retain the coarse timer. Final untraced WARP Scroll reached 111.81 updates/s with update P95 of 11.82 ms. Full, Sparse and SmallScroll reached 93.65, 92.82 and 110.96 updates/s.
- The WARP startup and Sparse shell timing changes did not repeat when the baseline was relaunched in the same time window. Startup first frame 50.17 → 48.54 ms, shell ready 316.57 → 320.68 ms and Sparse shell ready 324.46 → 318.38 ms. See `base.json`, `current.json`, `repeat-*.json`, `timer.json`, `final-warp.json`, `check-*.json` and `input-*.json`. The hardware throughput comparison predates the WARP deadline fix. Hardware input and UI counters were rechecked afterward.
- Five launches of 20 F8 samples per backend, two warmups excluded per launch. Input to visible marker P95 was 9.24 → 8.45 ms on hardware and 9.48 → 9.11 ms on WARP. This includes desktop sampling and excludes physical keyboard and panel latency.
- Three alternating two-window launches, four seconds idle per sample. Median process working set/private MiB on hardware 70.49/80.25 → 55.07/57.00, WARP 45.28/30.53 → 42.84/25.66. CPU time was zero at timer resolution on hardware and 0–46.88 ms per WARP sample. These short samples exclude child processes and GPU allocations.

### Remaining Phase 12 acceptance checks

- Run native ARM64 build, tests and lifecycle checks. The local ARM64 build stopped at Visual Studio discovery because this host has only x64 and x86 targets. No ARM64 results are inferred from x64.
- Run unmodified installers in disposable profiles on Windows 11 24H2 and a newer desktop. The local redirected tests spared an existing Still installation. Verify the signed identity path with a trusted Windows certificate, actual Explorer menus, Jump List activation, toast delivery and suppression. Git commit signing and Windows binary signing are separate.
- Check physical input, Snap Layouts, screen readers, OS contrast changes, mixed-DPI and multi-adapter moves and device removal. Keep the optional layers disabled by default. Prepare no release without a separate request.

## Verification and local evidence

Use PowerShell 7 at the repository root. If CTest is absent from PATH, use the Visual Studio CMake directory recorded in `build/CMakeCache.txt`.

```powershell
git status -sb
git log -12 --oneline
.\scripts\build.ps1 -CompilerJobs 6
$env:Path = (Split-Path ((Select-String '^CMAKE_COMMAND:INTERNAL=' build/CMakeCache.txt).Line.Split('=')[1])) + ';' + $env:Path
ctest --test-dir build -C Release -R window-regressions --repeat until-fail:3 --output-on-failure
.\scripts\benchmark-ui.ps1
```

Keep screenshots and raw logs under ignored `build/` paths. They are local and must be regenerated on other machines. The original baseline is in `build/baseline-016b2de/`. Use [the benchmark procedure](development.md#measure-startup-and-rendering) and [thresholds](architecture.md#regression-baseline). Re-measure both revisions under matched conditions before drawing performance conclusions.
