# Still Windows 11 architecture completion

Follow the [live checkpoint](architecture-progress.md) and [repository workflow](../AGENTS.md). This is the acceptance contract for Phase 13 after the [original migration](windows-11-migration.md). Compare against both 016b2de (original) and f3c2f98 (start of completion). Allow 22–36 development days plus external verification.

## Decisions

Keep Windows 11 24H2 (26100) and newer, native x64 and ARM64, C++23, a single Win32 process, the UI thread, D3D11, DirectComposition, pinned Ghostty VT and bundled ConPTY. Preserve CLI, snapshots, shell integration, WARP, accessibility, DPI and existing Still controls. Keep Inno Setup and optional package identity. Exclude WinUI 3, D3D12, a session daemon, mandatory MSIX and default-terminal registration. Keep the development version. PRs and releases require separate requests.

Internal APIs and resource formats may break. Start with fresh defaults. Only import a selected legacy main INI after preview and confirmation, preserving the source and backing up the destination. Users rewrite custom presets by hand using bilingual examples. Never scan for, convert, copy or delete old resources automatically.

## Ordered delivery and exit criteria

### 13.0 — Documentation

Publish this contract, the live checkpoint, navigation and contributor instructions before code changes. Check links and record the initial implementation revision in a separate checkpoint commit.

### 13.1 — Module boundaries (P1, 1–2 days)

Inventory object targets, contract headers and actual includes. Define allowed direct dependencies and private headers. Limit shared include paths. Keep UI and app above workspace, session and terminal. Render consumes published frames. Keep shared data independent of UI. Reject cycles, private includes and forbidden edges in automated positive and negative tests. Retain facade and friend guards. List existing exceptions individually with removal stages and forbid new exceptions. Require Release and CTest.

### 13.2 — Application ownership (P0, 2–3 days)

Construct Application at the entry point with explicit ownership of WindowManager, MessageLoop, AsyncDispatcher, ShutdownCoordinator, session, config and render services. Reuse existing service logic. Inject narrow dependencies. Own registration, generation-checked WindowId lookup, precise wake timers, counters, shutdown deadline and synchronization. Dispatch worker notifications through an application message-only window. Avoid mutable globals and service locators.

Exercise Creating → Active → CloseRequested → Saving → Retiring → Destroying → Destroyed, cancellation back to Active, repeated close, failed save, reordered multiwindow shutdown, recycled handles and final worker/timer drainage. Check for leaks and hangs.

### 13.3 — Window responsibilities (P0, 5–8 days)

Keep Window as HWND owner, message entry point and coordinator for component lifetime, focus, layout and presentation. Move state and behavior together behind narrow contracts. No controller gets unrestricted Window access. Commit and checkpoint each step separately.

| Step | Responsibility | Required coverage |
|---|---|---|
| A | Menu construction, context, dynamic entries and command availability | Stale targets, disabled commands and keyboard navigation |
| B | Clipboard reads, paste policy, OSC requests, deadlines and cancellation | Multiline review, timeouts, target retirement and ordering |
| C | Search, result navigation and overlays | Focus, switching targets and dismissal |
| D | Snapshot and output workflows, task scheduling and errors | Read/write failures, cancellation and close during save |
| E | Input router, chrome, workspace view and presenter boundaries | IME, shortcuts, split resizing and redraw counts |

Test controller transitions independently. Review ownership directly rather than relying on file length.

### 13.4 — Session updates (P0, 2–3 days)

Terminal publishes SessionId and update kind through a narrow sink. Application dispatch resolves the latest SessionManager binding on the UI thread and validates WindowId generation. Separate DPI updates from routing. Switch bindings atomically with rollback on failed transfer. Preserve coalescing, interactive priority, ordering, retry, final refresh and exclusive binding. Remove target HWND and direct SessionUpdate posting from Terminal. Stress continuous output, repeated moves, queued notifications, close and exit without storms or polling.

### 13.5 — TOML resources (P0, 3–5 days)

Use pinned toml++ with version 1 resources and version 2 main config. Convert embedded themes, keymaps, fonts and shells. Keep shells built in and document custom shell Profiles. Load user themes, keymaps and fonts beside config.toml. Retain state, cache and logs paths. Preserve IDs, inheritance, precedence, disabled bindings, font discovery and limits. Use native TOML types, arrays and quoted dotted command keys. Update embedding, monitoring, diagnostics, packaging, README and both guides. Restrict INI parsing to explicit main import. Explain missing referenced presets in preview and require manual rewrites first. No preset converter.

Compare effective built-ins, duplicate IDs, inheritance cycles, malformed inputs, size limits, last-good reload, cancellation, conflicts, backups and fuzz coverage. Exercise installation and portable use.

### 13.6 — Settings pages (P1, 3–5 days)

Give General, Appearance, Profiles, Terminal, Font, Keybindings, Workspace, Privacy, Advanced and About independent controls and transient state. Share build, load, event, validate, reset and teardown contracts. Retain common fields, draft, preview rollback, page generation and control identity. The host coordinates navigation, search, apply and cancel. Check rapid switching, stale callbacks, field/page reset, shortcuts, live preview, external conflicts, import, DPI, keyboard focus and contrast.

### 13.7 — Rendering (P1, 3–5 days)

Measure 1/2/4/8 windows with matching and mixed fonts and DPI, idle, sustained output, scroll and large glyph sets on hardware and WARP. Separate process GPU allocations from system usage. Record dedicated/shared memory, atlas counts, hit rates, eviction and latency. Set documented measured limits. Bound device caches by adapter, generation, face, size, DPI, style and raster parameters. Share compatible resources only. Preserve local contexts, swaps, recovery and generation invalidation. Stress repeated disposal and device loss. Target 20% less multiwindow GPU memory and record actual results. Keep layered composition experimental and UI scheduling default unless repeated measurements justify change.

### 13.8 — Desktop and platform acceptance (P0, 2–4 days plus availability)

Carry forward all [Phase 12 checks](windows-11-migration.md#remaining-phase-12-acceptance-checks). Test native x64 on 26100 and newer, native ARM64 build/run/package, rejection below 26100 and WARP. Use disposable profiles and unmodified installers for clean install, upgrade, reinstall, integration deselection and restore, uninstall, portable use and manual import. Preserve existing installations. Verify trusted signed identity, real folder/background Explorer activation, classic fallback with visible status and reason, Jump List, notifications, suppression and taskbar. Exercise Snap, system contrast, screen reader, IME, physical input, paste, split drag, tab transfer, 100–200% mixed DPI, adapter changes and physical device removal. Record missing environments explicitly.

### 13.9 — Final review (P0, 1 day)

Reconcile both plans against code and results. Audit remaining dependency exceptions, global state, Window responsibilities, HWND coupling, INI use, settings ownership, caches, compatibility and experiments. Refresh architecture, ownership, development, installation and bilingual guides. Publish actual performance, justified decisions and unresolved items. Require every mandatory check before overall verification.

## Verification and handoff

Run relevant checks per commit and Release build with CTest per implementation phase. Repeat window regressions three times for window changes. Run packaging for installer changes. Follow repository screenshot rules for visible changes. Finish with analysis, ASan, fuzzing, full window and installer coverage.

Use the [benchmark procedure](development.md#measure-startup-and-rendering) on matched machine, monitor, font, grid and equivalent profiles. Run ten trials of 60 updates for each hardware and WARP scenario against both baselines. Limit first frame, shell ready and Full/Scroll/SmallScroll/Sparse throughput regressions to 3%, input P95 and single/multiwindow memory to 5%. No sustained idle CPU rise. Alternate order to confirm outliers and fix repeatable regressions before dependent work. Keep raw logs and captures under build/ and packages under dist/.

Follow the checkpoint rules in AGENTS.md. Record plan changes with original goal, evidence, reason and impact. Obtain confirmation for changes to agreed product decisions. Never relax acceptance to hide incomplete work.
