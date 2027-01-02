# Architecture Completion Progress

## Current checkpoint

- Branch `refactor/windows-11-architecture` while unmerged
- Original baseline `016b2de`, completion baseline `f3c2f98`
- Last completed phase — 13.3C
- Current phase — 13.3D
- Next action — Extract save, snapshot and download coordination and guard modal returns.
- Outstanding blockers — see acceptance checks below

Follow the [approved plan](architecture-completion.md). Pending means untouched, In progress means active work, Implemented means verification remains, Blocked means an external prerequisite is missing and Verified means all phase gates passed.

## Phase status

| Phase | Scope | Status | Implementation commits | Verification |
|---|---|---|---|---|
| 13.0 | Documentation | Verified | 74f24b1 | Links and whitespace |
| 13.1 | Module boundaries | Verified | 1fa6e71 | Release, 22 tests |
| 13.2 | Application ownership | Verified | 41f8506, 0465d0a, 6a89418, c1c81c6 | 22/22 and 3 window repeats |
| 13.3A | Menus | Verified | 2890e3e | 22/22 and 3 window repeats |
| 13.3B | Clipboard | Verified | 90bab62 | 22/22 and 3 window repeats |
| 13.3C | Search | Verified | 8490b5a | 22/22 and 3 window repeats |
| 13.3D | File tasks | In progress | — | Pending |
| 13.3E | Window routing | Pending | — | — |
| 13.4 | Session notifications | Pending | — | — |
| 13.5 | TOML resources | Pending | — | — |
| 13.6 | Settings pages | Pending | — | — |
| 13.7 | Rendering | Pending | — | — |
| 13.8 | Platform acceptance | Pending | — | — |
| 13.9 | Final review | Pending | — | — |

## Phase records

Record completed work, decisions, deviations, implementation hashes, verification, remaining checks and next action here.

### 13.0 — Documentation

74f24b1 — Published the plan, contributor rules and checkpoint. Relative file links and staged whitespace passed. No product changes or deviations. Next step — Inventory module edges and add boundary tests.

### 13.1 — Module boundaries

1fa6e71 — Separated runtime from manager in the header graph, narrowed include paths and checked private, forbidden and cyclic dependencies. Five existing reverse includes are listed in ownership.md for removal in 13.3. Release passed 20 tests and skipped two optional cases. Both passed on rerun with the Phase 12 video sample and native Codex CLI. Next step — Move timer, shutdown and session ownership into the application.

### 13.2 — Application ownership

41f8506, 0465d0a, 6a89418, c1c81c6 — Moved sessions, timers, shutdown callbacks, config, update and device services under Application. Retained Win32 registration via HWND user data, generation validation and a borrowed message loop. Added stale subscription coverage for the message-only dispatcher. All five UI reverse includes removed ahead of 13.3. Release and three extra window regression runs passed on x64. Terminal routing remains scheduled for 13.4. Next step — Extract menu state, construction and validation into MenuController.

### 13.3A — Menus

2890e3e — MenuController owns popup construction and choice validation with an injected command query. MenuState retains active selection context. Added standalone lifetime tests for disabled, replaced and stale commands. Release and extra window runs passed without visual changes. Next step — Move asynchronous paste and OSC handling to the clipboard controller.

### 13.3B — Clipboard

90bab62 — Moved OSC policy, asynchronous reading, paste review and cancellation to WindowClipboardController. Added a state test for review, deadlines and explicit background policy. Updated two test calls caught by compilation. All x64 checks passed including multiline review. Next step — Move search navigation and result handling into SearchBar.

### 13.3C — Search

8490b5a — Moved navigation, result positioning, timer coordination, focus cycling and control painting into SearchBar. Window coordinates layout and repaint. Release and repeated window tests passed. Next step — Extract save, snapshot and download coordination and guard modal returns.

## Performance comparison

See [Phase 12 measurements](windows-11-migration.md#matched-desktop-measurements). No Phase 13 measurements yet.

## Outstanding acceptance checks

Carry over the [desktop checks](windows-11-migration.md#remaining-phase-12-acceptance-checks), including ARM64, 24H2, trusted identity, unmodified installers, physical input and multiple displays. Keep unavailable environments open.

## Session handoff

Continue Still Phase 13. Read AGENTS.md, docs/architecture-completion.md, docs/architecture-progress.md and docs/windows-11-migration.md. Inspect branch, history and working tree. Resume the next action and preserve completed work. Verify and sign each implementation, update and separately commit this checkpoint, verify signatures and push. Record blockers and continue independent work. Save an exact next action before stopping. Keep the version unchanged. No PR or release without a separate request.
