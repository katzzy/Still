# State ownership and threading

## Where to make changes

A window owns a workspace and coordinates Win32 side effects. Each leaf pane holds a terminal. Live terminals run a session worker. A restored snapshot uses the same VT and frame pipeline without launching a child process.

| Change | Owner | Contract |
| --- | --- | --- |
| Tab order, focus or split structure | `Workspace` | Return detached panes for retirement. Recompute progress across leaves and invalidate the tab title when focus or topology changes. |
| Live resize | `GridRequests` in `SessionRuntime` | Publish size and generation together. Allow an identical request after a failed resize. During snapshot loading, defer the resize in `SnapshotCodec`. |
| Closing a session | `SessionReaper` and `SessionRuntime` | Stop the session, retain it until the workers finish and report a delayed shutdown once. |
| Mouse, keyboard or IME messages | `WindowInputController` | Track pressed keys and gesture targets on the UI thread. Cancel gestures before removing a target. |
| Terminal input | `TerminalInput` and `InputQueue` | Encode under the VT lock. Preserve the byte budget and ordering through the final pipe write. |
| Clipboard access | `ClipboardProtocol` and `WindowClipboardController` | Preserve policy, requester identity, clipboard sequence and cancellation across asynchronous reads. |
| Search, selection or VT replacement | `TerminalCore`, `TerminalSearch` and `TerminalSelection` | Detach tracked cells and search handles before freeing a VT. |
| Inline images | `TerminalGraphics` | Borrow a `TerminalSurface` under the VT lock. Send requests through `GraphicsEvents`. |
| Save and restore | `SnapshotCodec` and `WindowFileTasks` | Account for allocation budgets and rotate pending restores between decode steps. |
| Redraws | `UpdateDispatcher` and `FrameScheduler` | Coalesce wakeups, preserve interactive echo and handle timer failure. |
| Graphics failures | `GraphicsRecovery` | Back off after device failures. Prefer software after the third failure and reset the counter only after a successful presentation. |
| Frame contents | `TerminalFrameBuilder` | Capture VT data before unlocking. Convert copied pixels and publish changed rows under the render lock. |
| Shell and desktop events | `ProgramStatus` and `TerminalNotifications` | Coalesce change signals and bound pending notices. |

## Blocking work and cancellation

* A window can own one save. Two process-wide write slots cover snapshots, exports and downloads, including overwrite review. Snapshot reads and viewer reads each have two separate slots. The UI captures exported text under the VT lock. Workers own the bytes, stage in the destination directory, flush, and try a non-replacing move. Only the UI can approve replacement. A lost approval channel discards the staged file.
* Closing normally waits for the save and then runs session confirmation. After five seconds, Cancel clears the close request. Close anyway proceeds to session confirmation without waiting. An in-flight filesystem call can still complete, and process exit can interrupt cleanup.
* Snapshot restore checks the four-millisecond target **between** steps. Image steps limit strips and spans and yield between large images. A single pixel copy, decoder call or final resize can take longer. Pending grid pins belong to terminal graphics and are released before the VT. Only a fully validated image table becomes visible.
* A clipboard deadline ends the UI request. The single process-wide reader remains occupied until Windows returns. A late result cannot initiate a paste. Diagnostic events record timeouts and slow worker completion without clipboard contents.
* Inherited directory candidates are parsed without a filesystem probe. The session worker checks the reported directory, the previous starting folder for retries and profile splits, then the configured fallback. Explicit paths retain their launch error.

## Dependency boundaries

* UI code consumes sessions through `Terminal`. Only `window.h` includes that facade from another header. Workspace operations that need the complete type live in `workspace.cpp`.
* Graphics and text shaping consume `frame.h`. They need neither a live VT nor access to session workers. Keep borrowed VT handles in `terminal_surface.h`.
* Use the existing event interfaces for callbacks. The `ownership-boundaries` CTest checks direct facade includes and friend declarations in both facades. Review any new exception in `tests/ownership.cmake` alongside its caller. This source check does not analyze C++ expressions or runtime ownership.

## Locking and lifetime

* The UI thread owns tabs, pane topology, focus, input gestures and Win32 controls. Release keys and cancel pending gestures before destroying their target.
* The session worker owns the process, job and console. Join both pipe threads before publishing completion. Join the worker before freeing VT resources.
* The live VT lock also covers tracked cells, search, selection and VT graphics. Acquire it before the render-state lock when both are needed. Preserve the UI contention signal used to interrupt long output batches.
* The runtime publishes exit status and recovery action under one mutex. Release both the status and grid request locks before calling VT code or waiting on ConPTY. A grid request can supersede a pending retry without waiting for VT processing.
* One writer drains the bounded input queue. Count bytes until the write finishes, including failure and cancellation. Never hold the queue lock while writing a pipe.
* Keep snapshot decode storage alive until its terminal is freed. Publish only completed frames and retain shared image storage for outstanding frames.

## Verification

The `components` CTest entry exercises grid requests, the queue, workspace, scheduler, graphics recovery, program status, notifications and clipboard policy without creating a window or launching a shell. Use `window-regressions` for Win32 message ordering and `shutdown-deadline` for delayed teardown.

Run the Release suite and compare `scripts/benchmark-ui.ps1` before and after changes. Check input latency and throughput separately for changes to hot paths.
