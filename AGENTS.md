# Still Terminal Repository Guidelines

## Project overview

Still Terminal is a native Windows x64 and ARM64 terminal. Use the [source map](docs/ownership.md#find-the-code) to locate UI, session, rendering and configuration code. Read the [developer guide](docs/development.md) for test coverage and the [release guide](docs/releases.md) for packaging and publication.

## Git workflow

### Branches and commits

- Fetch the latest `origin/main` and start the first change on a local work branch. Keep `main` for merged changes. Continue on the branch containing the user's existing commits and preserve them separately.
- Keep follow-up changes on the same work branch unless the user requests another branch. After merge, start new work from updated `origin/main`.
- For every completed change, run relevant checks, stage only the intended changes, sign with SignRelay (`git commit -S`), verify with `git verify-commit HEAD` and push the work branch with `git push --no-follow-tags -u origin HEAD`. Do this automatically and report the branch, commit and checks.
- Resolve failed checks before pushing. Never bypass signing or verification. Require explicit authorization for force pushes, history rewrites and tag deletion or replacement.

### Phase 13 checkpoints

Follow the [completion plan](docs/architecture-completion.md) and [live checkpoint](docs/architecture-progress.md). After each phase and each 13.3 step, sign and verify the tested implementation, then separately sign and verify the checkpoint with implementation hashes, checks, decisions, blockers and next action. Push both and check synchronization before continuing. Save progress on interruption or blockage too. Keep outstanding checks open and record any change to the plan with its rationale and impact.

### Pull requests

- Open a PR only on explicit request. Default to the current branch targeting `main`. Include verification results, related issues and screenshots when applicable.
- Only edit, mark ready, request review, merge, close or rerun PR checks when asked. Check Windows CI before requesting review.

## Language and formatting

- Use English for branch names, commit messages, PR titles and bodies, tag annotations, release titles and notes. Respond in the user's language.
- Use short imperative Conventional Commit subjects and PR titles in `type(scope): summary` format, for example `fix(ui): keep the tab bar visible with a single tab`.
- Give PowerShell 7 commands one per line.

## Source and style

Use C++23, four-space indentation, and opening braces on the declaration line. Follow nearby naming, including `PascalCase` for types, `lowerCamelCase` for functions, trailing underscores on private members, and lowercase source filenames. MSVC uses `/W4` and `/utf-8`.

## Build and verify

Use Visual Studio with **Desktop development with C++**, x64 MSVC, and Windows SDK 10.0.26100.0 or newer. Target Windows 11 24H2 (build 26100) or newer. Use CMake 3.24+ with Visual Studio 2022 or 4.2+ with Visual Studio 2026. Install Git for Windows for the shell integration test. Run these commands in PowerShell 7 from the repository root.

- `.\scripts\build.ps1` verifies pinned Ghostty VT and ConPTY dependencies, builds Release, and runs CTest.
- `.\build\Release\Still.exe` launches the local build.
- `ctest --test-dir build -C Release --output-on-failure` reruns the test suite.
- `ctest --test-dir build -C Release -R window-regressions --output-on-failure` reruns window checks.
- `.\scripts\build.ps1 -Package` builds local release packages. See the [release guide](docs/releases.md#package-a-release) for prerequisites and verification.

Keep build and CTest output under `build/` and release packages and manifests under `dist/`. Use subdirectories for isolated builds and release candidates. For CTest scenarios in `tests/smoke.cpp` and `tests/window_scenarios.inl`, use descriptive `test...` helper names and clear failure messages.

## UI consistency

Reuse the closest existing Still component and styling helpers for new menus, dialogs, and controls. Use `PopupMenu` in `src/window.cpp` for app-owned menus, including context menus. Use the active theme and follow existing typography, spacing, borders, and interaction states. Preserve Windows high-contrast colors, DPI scaling, and keyboard navigation. Keep Windows-owned dialogs in their system appearance.

For visible changes, compare with the existing component and check the default dark theme, high contrast, and applicable hover, focus, and disabled states. Report checks that could not be completed. For terminal UI changes, also exercise keyboard input, multiline paste, and interactive split resizing.

For every visible UI change, capture a screenshot of the running local build and save it under `build/`. Embed the screenshot in the final reply using Markdown image syntax on its own line with an absolute path, for example `![Tab bar preview](D:/projects/Still/build/ui-preview.png)`. Capture additional states when needed to show the change. If a screenshot cannot be captured, state what blocked it.

## Releases

### Release commands

Treat these commands as explicit release requests. Accept equivalent natural-language instructions in any language.

| Command | Action |
| --- | --- |
| `release alpha` | Prepare the next Alpha release. |
| `release beta` | Prepare the next Beta release. |
| `release rc` | Prepare the next release candidate. |
| `release stable` | Prepare a stable release. |
| `release current` | Sign and push the current version on `origin/main` without changing it. |

### Version selection

- Read `CMakeLists.txt` and fetch the latest tags from `origin` before selecting a version. Keep the existing version for ordinary development.
- Compare numeric versions first. For the same numeric version, order channels from earliest to latest as Alpha, Beta, RC and Stable.
- For a prerelease, increment the highest sequence number in the configuration and remote tags for the requested channel and numeric version. Start at 1 if that channel has no sequence yet.
- If a later channel already exists for that numeric version, increment the patch version and start the requested prerelease channel at 1.
- For a stable release, clear `STILL_VERSION_SUFFIX`. Increment the patch version if the stable tag already exists.
- Never reuse a published version or downgrade a release.

### Signing and publication

- Create a release tag only on an explicit release command. If the target version requires changes, update `CMakeLists.txt`, verify, commit and push the work branch. Wait for an explicit PR request. After merge, use `release current` to publish.
- For a requested version already on `origin/main`, run `.\scripts\tag-release.ps1 -Version <version>` without the `v` prefix. SignRelay signs the annotated tag locally. Verify before pushing that tag alone.
- Only a signed `v*` tag push can publish. Windows CI validates both Windows runners and publishes verified x64 and ARM64 packages. Stable releases use `release-stable`. See the [release guide](docs/releases.md#publish-a-release) for setup and key rotation.

### Release recovery

- When asked to retry publication, use **Re-run failed jobs** on the original run. Ship source fixes under a higher version. Preserve published tags and assets.
