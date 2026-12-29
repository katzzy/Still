# State ownership and threading

Keep the following contracts when changing a session or its UI.

* The UI thread owns tabs, pane topology, focus, input gestures and Win32 controls. Release keys and cancel pending gestures before destroying their target.
* The session worker owns the process, job and console. Join both pipe threads before publishing completion. Keep the worker joined before freeing VT resources.
* The live VT lock also covers tracked cells, search, selection and VT graphics. Acquire it before the render-state lock when both are needed. Preserve the UI contention signal used to interrupt long output batches.
* One writer drains the bounded input queue. Count bytes until the write finishes, including failure and cancellation. Never hold the queue lock while writing a pipe.
* Keep snapshot decode storage alive until its terminal is freed. Publish only completed frames and retain shared image storage for outstanding frames.

Run the Release suite and compare `scripts/benchmark-ui.ps1` before and after changes. Check input latency and throughput separately for changes to hot paths.
