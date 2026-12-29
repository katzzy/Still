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
| Save and restore | `SnapshotCodec` and `WindowSnapshotTasks` | Account for allocation budgets and advance pending restores in bounded UI slices. |
| Redraws | `UpdateDispatcher` and `FrameScheduler` | Coalesce wakeups, preserve interactive echo and handle timer failure. |
| Graphics failures | `GraphicsRecovery` | Back off after device failures. Prefer software after the third failure and reset the counter only after a successful presentation. |
| Frame contents | `TerminalFrameBuilder` | Capture VT data before unlocking. Convert copied pixels and publish changed rows under the render lock. |
| Shell and desktop events | `ProgramStatus` and `TerminalNotifications` | Coalesce change signals and bound pending notices. |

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
