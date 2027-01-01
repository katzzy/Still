# Still 0.2 Windows 11 migration

**Resume at Phase 6, command routing.** The Phase 5 checkpoint covers moving live split tabs within one process. Keep using `refactor/windows-11-architecture` while it is unmerged. The reference revision is `016b2de`. The 0.2 name identifies the roadmap. The project version remains `0.1.0-alpha.7` until an explicit release request.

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

The code still calls the window facade `Window`. Some controllers remain member functions, and the application loop still owns shared timer state. Complete the remaining separations alongside their owning phases. The module test checks direct includes and friends. It cannot prove runtime ownership.

### How to exercise Phase 5

Open two windows from one running instance. Split a tab, rename it, start a shell job and open the command palette. Filter for **move tab**. Use **Move Tab to New Window** or **Move Tab to Another Window**. The latter selects another eligible visible window in this process. The commands have no default bindings. Their current IDs are `move-tab-new-window` and `move-tab-next-window`.

Check split ratios, focus, shell output, keyboard input, multiline paste and interactive divider movement. Move across monitors of different scale, then close the old host. A transfer of the final tab closes the source. Pending file operations, loading snapshots or an unavailable receiver can prevent a transfer. A rejected transfer must retain the original tree. The receiving window starts without launching an extra shell.

### Phase 5 verification record

- Local x64 Release at `26db430` passed 18 of 20 CTest entries with zero failures. The optional `inline-video` and `codex-interaction` entries skipped. Three more consecutive window regression runs passed. Logs and screenshots are in `build/phase5/`.
- The window test moves a live split twice and checks object identity, receiver notifications, failed receiver preparation and source shutdown. The component test covers focus and a custom title when both workspaces retain tabs. The UI benchmark matched the four baseline counts for redraws, hover snapshots, changed pane snapshots and divider layouts.
- One earlier Kitty image click test failed during a screenshot run. It did not recur on repeat runs. The test now distinguishes normal click, application capture, modified click and keyboard restoration failures. Investigate if it recurs.
- The desktop prevented the test palette from taking foreground focus. Screenshots show the actual popup without activation in dark and system-color modes. Real foreground input, cross-monitor DPI changes, system-wide contrast switching, physical drag and paste, ARM64 and OS version boundary machines still need verification. Local package verification was last run at Phase 1.

## Remaining implementation sequence

### Phase 6 — Command registry and routing

1. Start in [commands.inc](../src/commands.inc), [keymap.cpp](../src/commands/keymap.cpp), [window_input.cpp](../src/ui/window_input.cpp), [window.cpp](../src/window.cpp) and the settings binding editor. Reuse the existing palette, recent commands, session switcher and Leader mode.
2. Create a single command registry for stable identifiers, display names, categories, parameters and context. Use a router to share availability, checked state, disabled reasons and execution between shortcuts, menus, title-bar controls and the palette. Revalidate the destination, focus and lifecycle on execution. A command can destroy its own sender.
3. Separate labels from identifiers. Adopt hierarchical IDs such as `tab.new`, `pane.splitRight`, `terminal.copy` and `settings.open`. Preserve all keymap styles, custom overrides, disabled bindings, repeat behavior and shortcut hints. Migrate built-in keymaps, settings, examples, tests and both guides together. Coordinate legacy name mapping with Phase 7 so existing configs cannot silently lose shortcuts during the transition.
4. Verify unique IDs, lookup, search, duplicates, conflicts, unavailable commands, disabled rows and parity across entry points. Cover both transfer commands, a destroyed sender, a disappearing destination, focus changes and stale menu selections.

### Phase 7 — ConfigService and TOML v2

- Pin and verify toml++ and its license. Define UTF-8 `version = 2` configuration in `%LOCALAPPDATA%\Still\config.toml`. Separate themes, keymaps, fonts, state, cache and logs. Use schema-backed appearance, terminal, font, window, profiles and keybindings. Preserve preset inheritance and typed validation with locations and size limits.
- Implement parse, validate, diff, prepare resources for every live target, release keys with the old encoder, commit and notify. Preserve per-window zoom. Keep the previous configuration on failed reload. Prevent stale generations from winning. Preserve comments and unrelated edits, detect external conflicts, stage atomic replacements and keep backups.
- Provide explicit import from `%LOCALAPPDATA%\Still Terminal\config.ini` or another selected file. Show mapped, unsupported and conflicting entries before confirmation. Back up an existing TOML file and leave it unchanged on failure. No normal startup reads of legacy INI after cutover.
- Change installer preference handling, portable behavior, resource loading, monitoring, fuzz fixtures, examples, package verification and benchmarks in step. Test clean startup, upgrade, failed imports, rollback and multi-window hot reload.

### Phase 8 — Windows 11 design and chrome

- Unify UI colors, typography, interactions and DPI conversion. Initial targets are Segoe UI Variable, Segoe Fluent Icons, 4 DIP spacing, 4/8 DIP radii, 32 DIP controls, a 40 DIP title bar and 100–200 ms motion respecting system preferences.
- Share DWM chrome, corners, borders, Snap Layouts, hit testing and drag behavior. Use Mica Alt for the main chrome, Mica for settings and an opaque terminal by default. Fall back to solid system colors when effects are unavailable. Verify actual material visibility with the swap chain, 100–200% DPI, monitor moves, light/dark and high contrast.

### Phase 9 — Settings

Separate navigation, page host, model, draft and preview controller. Organize General, Appearance, Profiles, Terminal, Font, Keybindings, Workspace, Privacy, Advanced and About. Validate page generation and control identity when deferring rebuilds. Add settings search, changed markers, field/page resets, conflict feedback, error locations and the explicit import UI. Test rapid page switching, keyboard navigation, live preview, discard and external edits.

### Phase 10 — Rendering

Share D3D11 and D2D resources per adapter, keep DirectWrite, key caches by font and DPI, and isolate presenters, swap chains and recovery per window. Prototype DirectComposition layers for backdrop, chrome, one terminal content chain per window, split dividers and overlays. Keep published frames independent of live VT. Preserve hardware failure recovery and WARP. Enable composition after performance validation. Keep UI-thread scheduling by default and benchmark a dedicated render thread separately before adopting it.

### Phase 11 — Windows integration

Keep Inno Setup. Add an optional signed package identity and isolated IExplorerCommand extension for folders and folder backgrounds on both architectures. Preserve the classic verb where registration is unavailable. Verify install, upgrade, uninstall and failure isolation. Add Jump List tasks and system notifications respecting preferences. Document default-terminal delegation feasibility only.

### Phase 12 — Stabilization

Split test fixtures while preserving CTest entry points. Run both architectures, static analysis, fuzzing, installation, upgrades, explicit import, portable and uninstall checks. Test real Windows 11 desktops on 24H2 and a newer version. The x64 Windows Server runner cannot validate desktop integration. Compare performance with the baseline, resolve regressions, remove transitional paths and update bilingual guides and release notes. Prepare no release unless explicitly requested.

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

Keep screenshots and raw logs under ignored `build/` paths. They are local and must be regenerated on other machines. The baseline is in `build/baseline-016b2de/`. Use [the benchmark procedure](development.md#measure-startup-and-rendering) and [thresholds](architecture.md#regression-baseline). On the original x64 machine the hardware startup median was 79.58 ms for first frame and 397.54 ms for shell readiness. Full-screen updates reached a median 147.295/s. Re-measure both revisions under matched conditions before drawing performance conclusions. Input P95 and multi-window memory still need matched baselines.
