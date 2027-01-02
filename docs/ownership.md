# Still Terminal architecture

[Developer guide](development.md) · [State owners](#where-to-make-changes) · [Locks](#locking-and-lifetime) · [Tests](#verification)

## Find the code

The [Windows 11 migration](architecture.md) tracks target ownership and the regression baseline.

Still is a native Windows x64 and ARM64 application written in C++23. Win32 handles windows and input, ConPTY connects the shells, and Ghostty VT maintains terminal state. The renderer uses Direct3D 11, Direct2D, and DirectWrite.

| Area | Start here |
| --- | --- |
| Application loop, window identities and shutdown | [window_application.cpp](../src/app/window_application.cpp) and [window_lifecycle.h](../src/window_lifecycle.h) |
| Window messages and UI state | [window.cpp](../src/window.cpp), [workspace.h](../src/workspace.h), [window_controllers.h](../src/window_controllers.h) and [frame_scheduler.h](../src/frame_scheduler.h) |
| Windows shell | [windows_shell.cpp](../src/app/windows_shell.cpp) handles task links and toast delivery. [explorer.cpp](../src/shell/explorer.cpp) runs in a COM surrogate. [identity.cpp](../src/shell/identity.cpp) deploys the optional [identity manifest](../installer/identity.xml.in) for [Inno Setup](../installer/still.iss). |
| Command IDs, bindings and dispatch | [Command definitions](../src/commands.inc), [keymap compiler](../src/commands/keymap.cpp) and [window command router](../src/ui/window_commands.cpp). [PopupMenu](../src/window.cpp) owns the choice until dispatch. |
| Save, snapshot and search coordination | [window_files.cpp](../src/ui/window_files.cpp) and [window_search.cpp](../src/ui/window_search.cpp) |
| Tab transfers and session binding | [workspace.cpp](../src/workspace/workspace.cpp) handles topology. [session_state.cpp](../src/workspace/session_state.cpp) reads live state for labels, progress and retirement. [window_sessions.cpp](../src/ui/window_sessions.cpp) rebinds notifications and DPI. |
| Session coordination and ConPTY workers | [terminal_session.cpp](../src/terminal/terminal_session.cpp), [session_runtime.cpp](../src/session/session_runtime.cpp) and [input_queue.h](../src/input_queue.h) |
| VT state and frame publication | [terminal_core.h](../src/terminal_core.h) and [terminal_frame.h](../src/terminal_frame.h) |
| Adapter devices and presentation | [render_device.cpp](../src/render/render_device.cpp), [graphics.cpp](../src/render/graphics.cpp) and [composition_layers.cpp](../src/render/composition_layers.cpp) |
| Rendering and glyphs | [graphics.cpp](../src/render/graphics.cpp) and [text_atlas.cpp](../src/render/text_atlas.cpp) |
| DWM frame, Snap targets, DPI and caption layout | [Shared metrics](../src/ui_metrics.h), [frame and dialogs](../src/ui/window_chrome.cpp), [header geometry](../src/ui/window_layout.cpp) and [main window drawing](../src/ui/window_view.cpp) |
| Theme presets, color resolution, and shared controls | [theme.h](../src/theme.h), [theme.cpp](../src/config/theme.cpp), [window_chrome.cpp](../src/ui/window_chrome.cpp), and [window_layout.h](../src/window_layout.h) |
| Theme, keymap, font and shell resources | [Built-in INI files](../resources), [catalog loader](../src/config/resources.cpp), [commands](../src/commands.inc), [keymap compiler](../src/commands/keymap.cpp) and [font profiles](../src/config/font_catalog.cpp) |
| Settings fields and pending edits | [Field definitions](../src/settings_schema.h), [numeric limits](../src/setting_limits.h), [settings model](../src/settings_model.h) and [settings draft](../src/settings_draft.h) |
| Settings navigation, page lifetime and live preview | [Page host](../src/ui/settings_page.h), [preview controller](../src/ui/settings_preview.h) and [dialog coordination](../src/ui/window_settings.cpp) |
| Configuration and settings UI | [config.cpp](../src/config/config.cpp), [config_document.cpp](../src/config/config_document.cpp), [toml_document.cpp](../src/config/toml_document.cpp), [window_config.cpp](../src/ui/window_config.cpp) and [window_settings.cpp](../src/ui/window_settings.cpp) |
| Update checks | [updates.cpp](../src/app/updates.cpp) |
| Tests, installer, and CI | [tests/](../tests/), [installer/](../installer/), and [GitHub Actions workflows](../.github/workflows/) |

## Follow a keystroke

1. The window checks the effective keymap and routes bound commands through `Window::execute`. A disabled binding still consumes its chord. For terminal input, `TerminalInput` encodes the key using the focused pane's active terminal modes.
2. `InputQueue` hands bytes to the pipe writer. The session owns the shell and its ConPTY connection.
3. The output reader feeds the shell response into Ghostty VT. Search, selection and graphics share the live terminal state.
4. `TerminalFrameBuilder` captures the data needed for a frame. The renderer consumes published frames, so it can draw without borrowing the live VT.

## Where to make changes

A window owns a workspace and coordinates Win32 side effects. The application owns a [SessionManager](../src/session_manager.h). A leaf pane holds one move-only binding to a registered session. A snapshot encoder can retain the terminal independently. Retirement detaches the binding and hands the terminal to the reaper. Live terminals run a session worker. A restored snapshot uses the same VT and frame pipeline without launching a child process.

| Change | Owner | Contract |
| --- | --- | --- |
| Deferred window work | `WindowManager` and `WindowLifecycle` | Resolve the handle and generation again after nested message dispatch. A retiring HWND accepts cleanup work and validates paints without drawing. |
| App menus | MenuController and MenuState | Construct popups from command state and validate tickets, availability, session and configuration generation before dispatch. |
| Command state and execution | `Window::commandState` and `Window::execute` | Check availability again at dispatch. A popup choice belongs to one menu, configuration generation and focused session. Moving the final tab may destroy the sender synchronously. |
| Tab order, focus or split structure | `Workspace` | Return detached panes for retirement. Recompute progress across leaves and invalidate the tab title when focus or topology changes. |
| Live resize | `GridRequests` in `SessionRuntime` | Publish size and generation together. Allow an identical request after a failed resize. During snapshot loading, defer the resize in `SnapshotCodec`. |
| Closing a session | `SessionReaper` and `SessionRuntime` | Stop the session, retain it until the workers finish and report a delayed shutdown once. |
| Mouse, keyboard or IME messages | `WindowInputController` | Track pressed keys and gesture targets on the UI thread. Cancel gestures before removing a target. |
| Terminal input | `TerminalInput` and `InputQueue` | Encode under the VT lock. Preserve the byte budget and ordering through the final pipe write. |
| Clipboard access | `ClipboardProtocol` and `WindowClipboardController` | ClipboardState retains requests across messages. Check the window generation and focused requester after modal reviews. Preserve policy, clipboard sequence and cancellation across asynchronous reads. |
| Search overlay | `SearchBar` | Own the controls, focus cycle, search timer and result navigation. Return repaint or layout requests to the host. |
| Search, selection or VT replacement | `TerminalCore`, `TerminalSearch` and `TerminalSelection` | Detach tracked cells and search handles before freeing a VT. |
| Inline images | `TerminalGraphics` | Borrow a `TerminalSurface` under the VT lock. Send requests through `GraphicsEvents`. |
| Save and restore | `SnapshotCodec` and `WindowFileTasks` | Account for allocation budgets and rotate pending restores between decode steps. |
| Redraws | `UpdateDispatcher` and `FrameScheduler` | Coalesce wakeups, preserve interactive echo and handle timer failure. |
| Adapter lifetime | `RenderDevice` | Share D3D11 and D2D devices by adapter LUID and backend on the owning thread. Keep only weak references in the pool. |
| Presentation | `Graphics` | Own the drawing context, brush, targets, swap chain and optional composition surfaces per window. Recheck adapter selection after a move between monitors or a display change. |
| Graphics failures | `GraphicsRecovery` | Back off after device failures. Prefer software after the third failure and reset the counter only after a successful presentation. |
| Frame contents | `TerminalFrameBuilder` | Capture VT data before unlocking. Convert copied pixels and publish changed rows under the render lock. |
| Shell and desktop events | `ProgramStatus` and `TerminalNotifications` | Coalesce change signals and bound pending notices. |

## Blocking work and cancellation

* A window can own one save. Two process-wide write slots cover snapshots, exports and downloads, including overwrite review. Snapshot reads and viewer reads each have two separate slots. The UI captures exported text under the VT lock. Workers own the bytes, stage in the destination directory, flush, and try a non-replacing move. Only the UI can approve replacement. A lost approval channel discards the staged file.
* Closing normally waits for the save and then runs session confirmation. After five seconds, Cancel clears the close request. Close anyway proceeds to session confirmation without waiting. An in-flight filesystem call can still complete, and process exit can interrupt cleanup.
* Snapshot restore checks the four-millisecond target **between** steps. Image steps limit strips and spans and yield between large images. A single pixel copy, decoder call or final resize can take longer. Pending grid pins belong to terminal graphics and are released before the VT. Only a fully validated image table becomes visible.
* A clipboard deadline ends the UI request. The single process-wide reader remains occupied until Windows returns. A late result cannot initiate a paste. Diagnostic events record timeouts and slow worker completion without clipboard contents.
* Inherited directory candidates are parsed without a filesystem probe. The session worker checks the reported directory, the previous starting folder for retries and profile splits, then the configured fallback. Explicit paths retain their launch error.

## Application lifetime

The entry point constructs Application after COM and window class setup. Its WindowManager owns the UI-thread session registry, device pool, update service, configuration monitor, dispatcher, timer handles and shutdown coordinator. HWND user data remains the Win32 registration mechanism. WindowId combines the handle with an instance-issued generation. Resolve again after reentrant callbacks. The message loop borrows the manager.

The configuration worker posts to AsyncDispatcher. Subscribe before starting the worker, join before detaching and reject queued work from older subscriptions. Stop update checks and monitoring on loop exit. ShutdownCoordinator disarms and drains the thread pool timer before freeing its callback context. Graphics used outside a live window has a local pool, including in worker-thread probes.

## Dependency boundaries

[Module rules](../tests/modules.cmake) assign root headers explicitly and treat headers under module directories as private. Each allowed dependency is direct. The ownership test normalizes local includes and checks the declared graph for cycles. The module-rules fixtures exercise permitted edges, forbidden edges, private headers and cycles. These checks cover literal includes under src. Generated headers and external libraries remain build dependencies.

| Layer | Build and header ownership |
|---|---|
| Contracts | Shared data, theme and resource declarations, diagnostics, VT and Win32 types |
| Commands, config, base | Keymaps use resource declarations. Config uses commands. Benchmark implementation consumes config. |
| Codecs, platform, runtime | The codecs target owns keyboard and image sources under terminal. The session target builds both lower-level runtime and higher-level session management. |
| Terminal, session, workspace | Terminal consumes runtime and publishes frames. SessionManager owns terminals. Workspace can reference both. |
| Render | Frame contracts, configuration, diagnostics, codecs and measurement only |
| UI, app | UI coordinates presentation and active sessions. App owns startup and the event loop. |

UI receives update checks through UpdateService and a toast callback. Only the app module includes the update and Windows shell implementation headers. The application entry point runs the associated fixtures in test builds.

* UI code consumes sessions through `Terminal`. Only `window.h` includes that facade from another header. Workspace operations that need the complete type live in `session_state.cpp`.
* Graphics and text shaping consume `frame.h`. They need neither a live VT nor access to session workers. Keep borrowed VT handles in `terminal_surface.h`.
* Use the existing event interfaces for callbacks. The `ownership-boundaries` CTest checks direct facade includes and friend declarations in both facades. Review any new exception in `tests/ownership.cmake` alongside its caller. This source check does not analyze C++ expressions or runtime ownership.

## Locking and lifetime

* The UI thread owns tabs, pane topology, focus, input gestures and Win32 controls. Release keys and cancel pending gestures before destroying their target.
* The session worker owns the process, job and console. Join both pipe threads before publishing completion. Join the worker before freeing VT resources.
* The live VT lock also covers tracked cells, search, selection and VT graphics. Acquire `terminalMutex_` before `snapshotMutex_` when both are needed. Preserve the UI contention signal used to interrupt long output batches.
* The runtime publishes exit status and recovery action under one mutex. Release both the status and grid request locks before calling VT code or waiting on ConPTY. A grid request can supersede a pending retry without waiting for VT processing.
* One writer drains the bounded input queue. Count bytes until the write finishes, including failure and cancellation. Never hold the queue lock while writing a pipe.
* Keep snapshot decode storage alive until its terminal is freed. Publish only completed frames and retain shared image storage for outstanding frames.

## Snapshots and media

The window owns snapshot tabs. Workers own the paths, byte buffers and staging files. The read worker owns the first decoded screen until the window adopts it. Closing a window can abandon a read. A pending save delays shutdown.

Ghostty serialization runs on the window thread under the VT lock. Restore shares a 768 MiB process budget across pending file buffers, Ghostty allocations and Still-owned image pixels. Reservations follow allocations through worker handoff and frame publication. File and decoder limits apply independently. Live scrollback, encoding buffers and renderer allocations have separate limits. During teardown, free the decoder, then the terminal, then its allocator state.

The output reader preserves protocol order while a media job is valid. Resizing or stopping a session invalidates the job and lets output continue. The native decoder keeps its process-wide slot until it returns.

## Clipboard callbacks

A user paste in Kitty mode 5522 authorizes one read of Unicode text or Windows `PNG` data from that paste's snapshot. Still does not expose general application-initiated OSC 5522 reads or writes.

The pinned [Ghostty VT callbacks](https://lib.ghostty.org/vt/guide-effects.html) require a synchronous reply under the VT lock. Waiting for the window to prompt for permission there can deadlock. A [Kitty clipboard](https://sw.kovidgoyal.net/kitty/clipboard/) write also needs the result of the Windows update. Any future asynchronous implementation must handle denial, timeout, focus changes, session closure and clipboard contention.

## Verification

[smoke.cpp](../tests/smoke.cpp) dispatches terminal tests and child processes. Its fixture includes group probes, shell integration, CLI profiles, media, snapshots, clipboard, input and terminal protocols. [window_scenarios.inl](../tests/window_scenarios.inl) drives the window procedure. Its includes group controls, rendering, dialogs, fonts, settings and updates. Keep shared setup and scenario order in the drivers. Add focused helpers to the matching fixture.

The `components` CTest entry exercises grid requests, the queue, workspace, scheduler, graphics recovery, program status, notifications and clipboard policy without creating a window or launching a shell. Use `window-regressions` for Win32 message ordering and `shutdown-deadline` for delayed teardown.

Run the Release suite and compare `scripts/benchmark-ui.ps1` before and after changes. Check input latency and throughput separately for changes to hot paths.
