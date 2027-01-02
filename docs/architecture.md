# Windows 11 architecture migration

See the [completion plan](architecture-completion.md), [current checkpoint](architecture-progress.md) and [migration history](windows-11-migration.md). Use [the source map](ownership.md) for the current implementation.

## Ownership and transitions

* The application owns the message pump, shutdown deadline, window registry and session manager. The UI thread commits topology and configuration changes. Worker notifications identify a session and route through its current binding.
* A window owns its HWND, chrome, input gestures and presenter. Closing may wait for a save or confirmation. Retirement rejects new input and ordinary draws while the HWND still receives cleanup messages. Detach the HWND only after teardown.
* The UI thread draws published frames. Share D3D11 and D2D devices across windows on the same adapter, excluding stale factories and removed devices. Each presenter owns its context and swap chain. Rebuild only the affected presenter and retain WARP recovery. DirectWrite caches belong to the resolved font and typography, with point size and DPI checked before reuse.
* Keep one terminal chain per window. The default composition path draws chrome into that chain. The [layer experiment](development.md#rendering-experiments) places separate chrome, divider and overlay surfaces above it and below child controls. The scheduling experiment runs only in the test executable.
* The window owns DWM policy and the renderer owns its DirectComposition target. Keep only the title strip transparent. Preserve opaque pane backgrounds and identical terminal text across direct and retained drawing. Fall back to a solid system caption and an HWND swap chain if effects or composition are unavailable.
* A workspace owns tab order, split topology and focus. Transfer a live session by preparing the destination, releasing input, rebinding notifications and DPI, then committing the layout. On failure retain the source. Only one pane drives a live session's grid.
* Commands share availability and execution across menus, shortcuts and the palette.
* ConfigService watches UTF-8 `config.toml` v2 and preset resources. Only the latest reload may commit. Prepare resources for every target and release held keys with the previous encoder before committing and notifying windows. Preserve per-window zoom and keep the active configuration on preparation failure.
* TOML edits preserve unrelated source text and check for concurrent writes before replacement. Legacy INI import requires explicit selection and confirmation. Never write the source file.
* Settings navigation maps filtered rows to stable page identities. The host owns page controls and invalidates deferred work when bindings change. Keep previews and reset actions local to the draft until a successful save. External refreshes keep each pending edit's original comparison value.
* Keep live VT access inside the terminal. Render from published frames. Share device resources per adapter while retaining window-local presentation, software recovery and bounded caches.

## Windows shell integration

Inno Setup owns per-user installation, shortcuts and classic verbs. The optional [identity package](releases.md#package-a-release) follows Microsoft's [external location model](https://learn.microsoft.com/en-us/windows/apps/desktop/modernize/grant-identity-to-nonpackaged-apps). It declares a COM surrogate for the native folder command. Keep the DLL independent of session state, configuration and the renderer. The command resolves a filesystem folder from the selection or the shell view and launches the adjacent executable directly. Registration failures leave classic verbs available.

The installed executable checks its path against the Inno uninstall record before using its shortcut AppUserModelID. Its tasks use the current default and available built-in shells. Keep directories, command text, environments and custom profiles out of the Jump List. Background OSC messages enter a fixed XML template as text. Respect the notification setting before delivery, preserve the long-command preference and keep the bell marker independent. Portable copies retain tray notifications.

### Default terminal delegation feasibility

Still currently starts its own sessions through bundled ConPTY. Windows default-terminal delegation would also require accepting an externally initiated console session. Microsoft's [policy reference](https://learn.microsoft.com/windows/terminal/group-policy) describes separate console and terminal delegates. The [Windows Terminal package manifest](https://github.com/microsoft/terminal/blob/main/src/cascadia/CascadiaPackage/Package.appxmanifest) illustrates additional handoff interfaces and activation registrations.

Defer this work until the team can establish a supported handoff contract for both architectures, validate caller identity and transferred handle ownership, and test cancellation, client exit, session retirement and host failure on 24H2 and newer desktops. Still registers no console delegate and changes no default-terminal selection or policy.

## Regression baseline

The reference revision is `016b2de`. The local x64 Release run used Windows build 26300, MSVC 19.52.37032 and SDK 10.0.26100.0. Of 20 CTest entries, 18 passed and the optional inline video and Codex interaction tests skipped.

Follow the [benchmark guide](development.md#measure-startup-and-rendering) on the same machine and monitor. Use ten runs of 60 updates at 160 × 44 on hardware and WARP, including SmallScroll. Keep raw reports and screenshots under `build/`. The reference UI run produced zero same-target redraws and hover snapshots, one snapshot for a single changed pane, and one layout for 40 divider moves.

Investigate repeatable regressions exceeding 3% in first frame, shell readiness or throughput and 5% in P95 input latency or memory use. Check idle CPU separately. Repeat noisy samples without concurrent builds. Verify desktop behavior on Windows 11 directly, including Snap Layouts, contrast themes, keyboard input, multiline paste, split resizing and monitor changes.
