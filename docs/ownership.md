# State ownership and threading

## Where to make changes

A window owns a workspace and coordinates Win32 side effects. Each leaf pane holds a terminal. Live terminals run a session worker. A restored snapshot uses the same VT and frame pipeline without launching a child process.

| Change | Owner | Contract |
| --- | --- | --- |
| Tab order, focus or split structure | `Workspace` | Return detached panes for retirement. Keep the active tab valid across reordering. |
| Closing a session | `SessionReaper` and `SessionRuntime` | Stop the session, retain it until the workers finish and report a delayed shutdown once. |
| Mouse, keyboard or IME messages | `WindowInputController` | Track pressed keys and gesture targets on the UI thread. Cancel gestures before removing a target. |
| Terminal input | `TerminalInput` and `InputQueue` | Encode under the VT lock. Preserve the byte budget and ordering through the final pipe write. |
| Clipboard access | `ClipboardProtocol` and `WindowClipboardController` | Preserve policy, requester identity, clipboard sequence and cancellation across asynchronous reads. |
| Search, selection or VT replacement | `TerminalCore`, `TerminalSearch` and `TerminalSelection` | Detach tracked cells and search handles before freeing a VT. |
| Inline images | `TerminalGraphics` | Borrow a `TerminalSurface` under the VT lock. Send requests through `GraphicsEvents`. |
| Save and restore | `SnapshotCodec` and `WindowSnapshotTasks` | Account for allocation budgets and advance pending restores in bounded UI slices. |
| Redraws | `UpdateDispatcher` and `FrameScheduler` | Coalesce wakeups, preserve interactive echo and handle timer failure. |
| Frame contents | `TerminalFrameBuilder` | Capture VT data before unlocking. Convert copied pixels and publish changed rows under the render lock. |
| Shell and desktop events | `ProgramStatus` and `TerminalNotifications` | Coalesce change signals and bound pending notices. |

## Locking and lifetime

* The UI thread owns tabs, pane topology, focus, input gestures and Win32 controls. Release keys and cancel pending gestures before destroying their target.
* The session worker owns the process, job and console. Join both pipe threads before publishing completion. Join the worker before freeing VT resources.
* The live VT lock also covers tracked cells, search, selection and VT graphics. Acquire it before the render-state lock when both are needed. Preserve the UI contention signal used to interrupt long output batches.
* One writer drains the bounded input queue. Count bytes until the write finishes, including failure and cancellation. Never hold the queue lock while writing a pipe.
* Keep snapshot decode storage alive until its terminal is freed. Publish only completed frames and retain shared image storage for outstanding frames.

## Verification

The `components` CTest entry exercises the queue, workspace, scheduler, program status, notifications and clipboard policy without creating a window or launching a shell. Use `window-regressions` for Win32 message ordering and `shutdown-deadline` for delayed teardown.

Run the Release suite and compare `scripts/benchmark-ui.ps1` before and after changes. Check input latency and throughput separately for changes to hot paths.
