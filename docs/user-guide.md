# Still Terminal user guide

Still requires Windows 11 24H2 (build 26100) or later on x64 or ARM64.

[简体中文](user-guide.zh-CN.md) · [Project home](../README.md)

| Task | Go to |
| --- | --- |
| Get started | [Installer preferences](#choose-settings-at-installation) · [Sessions](#sessions-and-folders) · [Command line](#launch-from-another-shell) |
| Work with output | [Search and copy](#search-copy-and-paste) · [Review a paste](#review-a-paste) · [Snapshots](#terminal-snapshots) |
| Run interactive tools | [Terminal apps](#terminal-apps) · [Images and video](#display-inline-images-and-video) · [Clipboard permissions](#clipboard-permissions-for-terminal-programs) |
| Customize Still | [Configuration file](#configuration-file) · [Launch profiles](#launch-profiles) · [Shortcuts](#keyboard-shortcuts) |
| Get help | [Updates](#updates) · [Compatibility](#terminal-compatibility) · [Troubleshooting](#troubleshooting) |

## Choose settings at installation

Setup creates a Start menu shortcut. Under **Installation options**, you can add a desktop shortcut and **Open Still here** in File Explorer.

| **Terminal preferences** | What to expect |
| --- | --- |
| First installation | Setup selects PowerShell 7 when available, otherwise Windows PowerShell. It defaults to the Still shortcut preset, 12 pt text and your home folder. |
| Existing settings, including portable installs | Each choice starts at **Keep current setting**. Choosing a shell replaces the default launch profile. |
| Silent installation | Setup uses the same initial shell selection and preserves existing preferences. |

Custom key bindings override the preset. A folder supplied by the command line or Explorer takes priority over the configured starting folder.

[Installer screenshot on GitHub](https://github.com/katzzy/Still/blob/main/docs/installer-preferences.jpg)

## Sessions and folders

### Set up your workspace

- Click **+** to open the default session. Use the adjacent arrow to choose another shell or a saved launch profile. Drag tabs to reorder them.
- Press **Left Alt+D** to split right or **Left Alt+Shift+D** to split down with the default shortcuts. Each pane runs a separate session using the active pane's shell or profile. Drag the divider to resize the panes.
- If you enabled **Open Still here**, right-click a folder or the background of an open folder. Installers with a registered Explorer extension can show the command directly. Look under **Show more options** for the classic command.
- Right-click the installed app on the taskbar to open a new window with your default profile or an available built-in shell. These tasks omit recent directories and custom profile names. Portable copies leave the installed app’s tasks alone.
- To move a tab with all its running panes, use **Move Tab to New Window** or **Move Tab to Another Window** in the command palette. The receiving window must belong to the same Still process. Finish pending file operations before moving.

[Launch menu screenshot on GitHub](https://github.com/katzzy/Still/blob/main/docs/launch-menu.png)

### Launch from another shell

Run these examples from the folder containing `Still.exe`. The `--profile` example uses a profile named **PowerShell 7 (custom)** from [Launch profiles](#launch-profiles).

```powershell
.\Still.exe --working-directory "C:\Projects\My Project"
.\Still.exe --shell cmd --working-directory "C:\Projects\My Project"
.\Still.exe --profile "PowerShell 7 (custom)"
.\Still.exe --size 160,44 --shell pwsh
.\Still.exe --help
```

Use either `--shell` or `--profile` to choose what opens in the first tab. Built-in shell names are `bash`, `cmd`, `powershell`, and `pwsh`.

Still remembers the normal window size when you close it. If you close it while maximized or minimized, the next window uses the size it would restore to. Pass `--size columns,rows` to choose the starting grid for one launch. The window's minimum size and the display's work area limit the resulting size. Closing a window launched with `--size` preserves the saved size.

The first session uses the folder passed on the command line, then the launch profile's `directory`, then the fallback `directory` under `[terminal]`. When a running shell reports its current local folder through OSC 7, ordinary new tabs, panes, and windows can start there. A profile chosen for a new tab uses its configured directory when present. Splitting a profile session can also reuse its original starting folder.

### Shell integration

Still enables shell integration for built-in Git Bash, Windows PowerShell, and PowerShell 7 sessions. These shells report their local folder and mark prompts in scrollback. Use **Ctrl+Alt+PageUp** and **Ctrl+Alt+PageDown** to jump between prompts. The prompt uses a blinking bar. While a command runs, terminal apps can set their own cursor style.

Set `shell-integration = false` under `[terminal]` to disable automatic startup, or `shell-integration-cursor = false` to keep the prompt markers and directory reporting with the shell's usual cursor. Custom launch profiles can load `still-integration.bash` with `source` or dot-source `still-integration.ps1` from the Still installation folder in their own shell startup files.

In PowerShell 7 with PSReadLine 2.2 or newer, press **F7** to search recent commands. Type to filter, use **↑/↓** to choose, **Enter** to edit the command, or **Esc** to cancel. At the end of a draft, **→** accepts an inline prediction and **Ctrl+→** accepts one word. Brackets and quotes pair automatically. Backspace removes an empty pair and Esc clears the draft. These editing shortcuts skip Vi mode and respect custom handlers.

F7 uses Still’s searchable menu with mouse support. It takes history from the active PSReadLine session and falls back to a keyboard list when the native menu is unavailable. Still keeps no separate history file.

Right-click marked output to **Copy Command** or **Insert Command** at a shell prompt. Multiline input goes through paste review. **Open Current Directory** opens Explorer. **Recent Directories** opens a folder in a new tab and keeps up to 12 locations in memory per window. The tab tooltip shows elapsed seconds for completed commands lasting at least two seconds.

In PowerShell 7, type a child folder name such as `src` to enter it. Commands take precedence. Use `..` to go up one level and `...` to go up two. Use `cd` for paths containing spaces. With zoxide installed, enable `pwsh-zoxide` and open a new session to jump to a visited folder with `z project`. Existing `z` commands take precedence.

The tab icon shows a triangle while a command runs, a check mark on success, or a cross on failure. Background command notifications omit command text.

The installed app uses Windows notifications for background messages. Check **Settings → System → Notifications** in Windows if alerts are missing. Set `long-command-notifications = false` under `[terminal]` to silence automatic completion messages. Programs can still request attention with OSC messages. The portable copy uses the notification area.

### Close a session

By default, Still asks for confirmation when closing an active session that is away from a recognized shell prompt or has no prompt markers. Change this behavior with [`confirm-close-surface`](#terminal-settings).

Closing a pane, tab, or window stops its shell and the processes it started in that session. Still does the cleanup in the background so other sessions stay usable. If cleanup stalls when the last window closes, Still exits after a five-second grace period.

### Command progress

Programs can send `OSC 9;4` to display progress along the bottom of their tab. The Windows taskbar mirrors the current tab. For a split tab, errors and pauses take priority, followed by determinate and indeterminate progress. The focused pane wins ties. Progress clears when the program sends `OSC 9;4;0` or the terminal session exits.

Automatic titles follow the focused pane. Hover over a tab to see its folder, profile and status. Icons show command activity and failures from shell integration or program status from OSC 7501. If several panes report status, errors and requests for input take priority. The focused pane wins ties.

## Search, copy, and paste

- **Browse terminal history.** Each pane displays a scrollbar when it has history. Drag the thumb to browse, or click the track to move by one screen. The bottom of the track returns to live output.
- **Find earlier output.** Press **Left Alt+F** in the active pane with the default preset. Press **Enter** for the next match, **Shift+Enter** for the previous one, and **Esc** to close search.
- **Select and copy output.** Drag over text and use the Copy shortcut. Still puts Unicode text and formatted HTML on the clipboard. If an app such as Vim has captured the mouse, hold **Shift** while dragging to select or while using the wheel to scroll terminal history.
- **Select more precisely.** Triple-click to select a line, or hold **Alt** while dragging for a rectangular selection. The terminal context menu offers **Select All** and **Copy This Command's Output**. Right-click inside a command's output to copy it when the shell provides command markers.
- **Save text or formatted output.** Open the terminal context menu and choose **Save Screen**, **Save Selection**, or **Save History**. The save dialog offers plain text, HTML, or styled VT sequences.

![Still's search bar highlights the only match for window-regressions in the right pane](pane-search.jpg)

### Review a paste

Still opens an editor for multiline text. Use **Enter** to add a line break, **Ctrl+Enter** or **Paste into terminal** to send the edited text, or **Esc** to cancel. Single-line text goes directly to the session.

![Review paste dialog with two editable PowerShell commands and the Cancel and Paste into terminal buttons](paste-review.jpg)

### Open links

- **Follow a web link.** Hold **Left Alt** in the `mac` preset, **Ctrl** in `windows`, or **Ctrl+Shift** in `tui` and click a web link. Printed HTTP and HTTPS URLs and OSC 8 links to web pages open in your default browser.
- **Open a local file link.** Use the same modifier to open a printed Windows path or an OSC 8 link to a local file. Relative references use the terminal's working directory. Images open in Still. For source files, Still uses VS Code's registered file handler and passes the line and column when supplied. If VS Code is unavailable, Still opens the file in Notepad. Links with spaces should be emitted as OSC 8 links or URL-encoded file links.

### Terminal snapshots

For a file you can read outside Still, choose **Save History** and select plain text or HTML. To reopen a searchable terminal view in Still, save a snapshot.

Use **Save Snapshot** and **Open Snapshot** in the terminal context menu. Still reads and writes snapshot data in the background. A snapshot opens in a read-only tab with the saved screen, and Still loads older history in steps. You can search and copy from the tab. Inline images on the active screen are saved as static frames. The snapshot file is tied to the libghostty-vt version used to save it. Running processes are outside the snapshot.

Still writes one file at a time per window. If you close a window during a save, Still waits for it to finish. After five seconds, choose **Cancel** to keep the window open while saving continues. **Close anyway** can interrupt the save, especially when closing the last window. Check the destination before relying on the file.

[Save in progress screenshot on GitHub](https://github.com/katzzy/Still/blob/main/docs/save-close.png)

## Terminal apps

### Use the app's keyboard shortcuts

Choose the `tui` shortcut preset when an app needs Alt+letter combinations, Ctrl+Tab, or Shift+PageUp/PageDown.

Still uses Kitty keyboard encoding when the app negotiates it, Win32 input records when ConPTY enables mode 9001, and standard VT sequences otherwise. Older `input-mode` and `shift-enter` settings are ignored. Press Ctrl+J directly if your app uses it to insert a line break.

When an app enables mouse reporting, the `tui` preset passes **Ctrl+wheel** to the app. Use **Shift+wheel** for terminal history. While an app occupies the alternate screen, use the app's own history controls.

### Attach a screenshot in Codex CLI

1. Copy the screenshot to the Windows clipboard.
2. In native Windows Codex CLI, press **Ctrl+Alt+V**. If the clipboard contains only an image, Still's Paste shortcut also passes the request to the app. Use **Left Alt+V** in `mac` or **Ctrl+Shift+V** in `windows` and `tui`.

To see thumbnails of local Markdown images in replies, select **Fullscreen** in Codex's `/tui` menu. Codex handles ordinary clicks in Fullscreen. To open a thumbnail in Still's **Image Viewer**, hold **Left Alt** with the `mac` preset, **Ctrl** with `windows`, or **Ctrl+Shift** with `tui` and left-click the image. You can also hold **Shift**, right-click the thumbnail, and select **View Image**.

If Codex shows only a text label such as `[Image #1]`, Still needs an inline thumbnail or a local image file link to open the image. Codex CLI 0.179.0 also shows only the image label for Markdown images in Scrollback mode (`--no-alt-screen`).

When a background Codex pane requests attention, Still marks its tab and the source pane. Focusing the source pane clears its marker. For a Windows notification with text, add `notification_method = "osc777"` under `[tui]` in Codex's `config.toml` and restart Codex. The automatic method can use a terminal bell, which also marks the source pane in Still when bells are enabled.

### Display inline images and video

Still displays terminal graphics sent through Kitty, Sixel, or the iTerm2 inline-image protocol. Applications can discover these capabilities in the terminal session. The Windows child environment also includes `TERM_FEATURES` for Sixel and iTerm2 and, with Kitty previews enabled, `KITTY_WINDOW_ID` for compatible local apps.

[Inline image screenshot on GitHub](https://github.com/katzzy/Still/blob/main/docs/inline-image.png)

Click an inline image to open it in Still's **Image Viewer**. If a terminal app has captured the mouse, use the link modifier for your shortcut preset, or hold **Shift**, right-click the image, and choose **View Image**. The viewer opens fitted to the window. Use **100%** for one image pixel per screen pixel, the wheel to zoom, drag or use the arrow keys to pan, and press **Esc** to return.

A local image file link opens the file in the same viewer. For a Codex reply, ask for an original image link alongside the thumbnail when you need to inspect fine details. The thumbnail opens at the resolution Codex sent, and the file link loads the original. The viewer displays a still frame for animated images.

Kitty file and temporary-file transfers access the local Windows filesystem. Temporary transfers can remove a matching file in the Windows temporary directory. Use direct transfers from SSH or WSL. Kitty shared-memory transfers are unavailable on Windows. Inline video plays silently within the terminal's image size and playback limits. Available video formats depend on Windows Media Foundation.

### Clipboard permissions for terminal programs

Still defaults to `ask` for both OSC 52 reads and writes. It previews the text and asks for confirmation when a program in the focused pane requests a transfer. With `ask`, Still declines requests from background panes. Set `clipboard-read` or `clipboard-write` to `ask`, `allow`, or `deny` under `[terminal]` or override them in a launch profile. An explicit `allow` also applies to background panes. If an older config contains `clipboard-write = "allow"`, change it to `ask` to require confirmation. Clipboard policy changes apply to new sessions. Older `clipboard-write = "on"` maps to `allow`, `clipboard-read=on` maps to `ask`, and `off` maps to `deny` for either setting.

The Paste shortcut continues to offer multiline confirmation. Native Windows apps such as Codex CLI can use the Windows clipboard directly for image attachments.

## Configuration file

### Edit settings

Choose a shell or launch profile under **Settings → General → Default profile**, apply the change and open a new tab. If a different command starts, check `default-profile` in `[terminal]`. A named profile takes priority over `shell`.

[Appearance settings screenshot on GitHub](https://github.com/katzzy/Still/blob/main/docs/settings-appearance.png)

Press **Left Alt+,** with the default shortcuts or **Ctrl+,** with the Windows or TUI preset. You can also choose **Settings…** from the launch menu beside **+**. Settings shows the values Still is using, including defaults and inherited values. **Apply** writes your changes to the configuration file. **OK** also closes the window. **↺** removes the selected override when you save.

Press **Ctrl+F** in Settings to filter by page, label or configuration key. Press **Enter** to open the first match or **Down** to browse results. **Esc** clears the filter in the search box or navigation list. **Font**, **Appearance** and **Workspace** share the preview of pending font, theme and padding changes.

A **•** marks unsaved pages and fields. Use **↺** for one field or **Reset page** for all defaults on that page, including custom colors on Appearance or overrides on Keybindings. **Profiles → Reset options** clears arguments, directory and clipboard overrides on the selected custom profile. Its name, executable and environment remain intact. **Apply** or **OK** saves the draft. If an external edit conflicts with the draft, choose **Apply** to review each conflict.

The **Advanced** page opens `%LOCALAPPDATA%\Still\config.toml` in Notepad and can reload it on demand. Still normally reloads the file when an editor saves it. If the file cannot be read or fails validation at startup, Still uses defaults and shows the reason in Settings. If a reload fails, the settings already in use stay active. If Settings reports that reloading is unavailable, restart Still Terminal to apply saved changes. Use UTF-8.

Settings checks for conflicting edits when saving. Finish saving in the external editor before applying changes in Still. If an external save reaches the file during the final replacement, Still keeps the displaced version in a `config.toml.*.conflict.bak` file and shows its path so you can review and merge the changes.

Appearance, shortcuts, bell, and scroll-on-input update in open windows. Launch targets, working directories, profile environments, scrollback limits, and shell integration settings apply when creating a session.

The installer and portable ZIP share this file. Start with `version = 2`, use explicit table headers and quote string values. The file limit is 1 MiB. Still retains the previous file as `config.toml.bak`. Legacy INI files are never imported automatically. [Example configuration](../config.toml.example)

### Import legacy settings

Apply or discard pending changes. Choose **Settings → Advanced → Import legacy INI…** and select `%LOCALAPPDATA%\Still Terminal\config.ini` or another INI file. Review the mappings, skipped entries and settings that will be replaced. Duplicate bindings and invalid values block import. Choose **Import** to merge settings and back up any existing TOML file as `config.toml.*.import.bak`. Cancel leaves the files unchanged.

Still leaves the source INI and old resources untouched. Copy any custom presets into the matching folders beside the new configuration yourself. Update command IDs in the copy of a custom keymap before importing settings that reference it.

### Custom resources

Create `themes`, `keymaps` and `fonts` beside `config.toml`. Each UTF-8 INI file describes one preset. Use a unique case-insensitive ID of up to 80 ASCII letters, digits, dots, underscores or hyphens. Still watches these folders and keeps the last working configuration if an active preset becomes invalid. See the [built-in examples](../resources).

Save this example as `themes/ocean.ini` to inherit Still Dark and change the background and warning color.

```ini
[theme]
version=1
id=ocean
name=Ocean
extends=still-dark

[terminal]
background=#101820

[semantic]
warning=#ffb040
```

Use `keymaps/personal.ini` to give Copy two bindings. Use `Comma` for the comma key and `none` to disable a command. Explicit `[keybindings]` entries take precedence.

```ini
[keymap]
version=1
id=personal
extends=mac

[bindings]
terminal.copy=Ctrl+Shift+C, F8
```

Define a profile in `fonts/dev.ini`. Put private TTF or OTF files directly in `fonts` or one folder below. Type part of a family name and open the arrow beside the field to filter compatible fonts. Choosing **Font profile** clears the family, size and ligature overrides when you apply the change.

```ini
[font]
version=1
id=dev
family=Consolas
size=14
ligatures=off
fallback=JetBrains Mono, Courier New
```

Use `theme = "ocean"` under `[appearance]`, `shortcut-style = "personal"` under `[keybindings]` and `font-profile = "dev"` under `[font]`. Explicit values take precedence.

### Launch profiles

Choose **Manage profiles…** beside **+**. Copy a built-in or detected entry to customize it. Select **Set as default** to change what **+** launches. **Clipboard permissions** switches between environment variables and permission overrides. Save with **Apply** or **OK**.

Copy any available built-in shell from **Profiles**. Set `executable=shell:pwsh` to reuse PowerShell 7 discovery. The other targets are `shell:cmd`, `shell:powershell` and `shell:bash`. Keeping the default arguments preserves shell integration. Custom arguments disable automatic integration.

Save a command, arguments, and optional starting folder in a `[profiles."Name"]` section. Select the profile from the arrow menu next to **+**. To use it for ordinary launches and the **+** button, set `default-profile = "Name"` under `[terminal]`. Splitting or restarting a failed session reuses its profile.

Still adds **Codex CLI** and **Claude Code** to this menu when it finds their Windows commands on `PATH` or in common installation locations, including the native installers, WinGet links, and npm shims. Each entry opens a new tab in the current terminal folder. Use `--profile "Codex CLI"` or `--profile "Claude Code"` to open it from the command line, or use the same name for `default-profile`. A custom profile named **Codex**, **Codex CLI**, or **Claude Code** takes precedence for that tool. For a WSL installation, you can create a custom profile that invokes the CLI through `wsl.exe`.

```toml
[profiles."PowerShell 7 (custom)"]
executable = "pwsh.exe"
arguments = "-NoLogo"
directory = "%USERPROFILE%"

[profiles."PowerShell 7 (custom)".environment]
EDITOR = "notepad.exe"
```

Use an absolute path or an executable on `PATH`. Arguments follow Windows command-line quoting. For a batch file, use `cmd.exe` as the executable and invoke the file from `arguments`. The matching `[profiles."Name".environment]` section sets variables for that profile's child process.

### Terminal settings

The table lists built-in defaults. Setup and saved settings can override them.

When Windows transparency effects are available, Still uses Mica Alt in the main title bar and Mica in the Settings title bar. The terminal background stays opaque. Contrast themes and disabled effects use solid system colors for the title bars.

Choose **Settings → Appearance → Theme** to preview Still Dark or Still Light. **Customize colors…** lets you override terminal, ANSI, window and split colors individually. Leave a field empty to inherit the preset or use **Reset all colors** to clear the overrides. Apply the changes to update open sessions. See [the example config](../config.toml.example) for color keys.

| TOML table and key | Default | Accepted values or purpose |
| --- | --- | --- |
| `[terminal]` `shell` | `powershell` | `bash` (Git Bash), `cmd` (Command Prompt), `powershell` (Windows PowerShell), or `pwsh` (PowerShell 7). Still falls back to Windows PowerShell when the selected Git Bash or PowerShell 7 installation is unavailable. |
| `[terminal]` `bash` | Empty | Path to Git for Windows’ `bin\bash.exe`. Empty enables detection. |
| `[terminal]` `directory` | `%USERPROFILE%` | Fallback starting folder |
| `[font]` `font-profile` | `default` | A profile ID from `fonts/`. The default fallback order is JetBrains Mono, Consolas, then Courier New. |
| `[font]` `font` | `JetBrains Mono` | A bundled, private or installed monospaced family with consistent cell widths across styles. |
| `[font]` `font-ligatures` | `true` | Shows programming ligatures between adjacent ASCII characters in JetBrains Mono or another font that supports them. Characters retain their terminal columns. Moving the cursor onto a ligature reveals its individual characters. Set to `false` to disable ligatures. |
| `[font]` `font-size` | `12` | Integer points, 8–36. Zoom uses the same range. |
| `[window]` `padding` | `12` | Space around the terminal grid, 0–40 at 96 DPI |
| `[appearance]` `theme` | `still-dark` | `still-dark`, `still-light` or a theme ID from `themes/` |
| `[appearance]` `background` / `foreground` | From the theme | Hex RGB overrides |
| `[terminal]` `scrollback-mib` | `16` | History budget per session, 1–128 MiB |
| `[terminal]` `scrollback-lines` | `0` | Additional history limit per session, with `0` meaning no line limit. Old history is removed by whole pages. |
| `[terminal]` `scrollback-compression` | `false` | Set to `true` to compress eligible history while new sessions are idle. |
| `[keybindings]` `shortcut-style` | `mac` | `mac`, `windows`, `tui` or a keymap ID from `keymaps/` |
| `[terminal]` `bell` | `true` | Set to `false` to disable the background-tab marker. |
| `[terminal]` `scroll-on-input` | `true` | Set to `false` to keep the current history position when typing. |
| `[terminal]` `default-profile` | Empty | Name of the launch profile to use by default |
| `[terminal]` `kitty-image-previews` | `true` | Gives new sessions `KITTY_WINDOW_ID=0` for apps such as Codex CLI that check for Kitty image support. A launch profile can override the variable. |
| `[terminal]` `shell-integration` | `true` | Loads integration for built-in Git Bash, Windows PowerShell, and PowerShell 7 sessions. In PowerShell 7, PSReadLine history searches place the cursor at the end of the recalled command. |
| `[terminal]` `shell-integration-cursor` | `true` | Sets the integrated shell prompt cursor to a blinking bar. Use `false` to keep the shell’s cursor style. |
| `[terminal]` `pwsh-auto-cd` | `true` | Enter a child folder by name or type two to eight dots to navigate up in PowerShell 7. |
| `[terminal]` `pwsh-zoxide` | `false` | Use `zoxide.exe` on PATH to record visited folders in the zoxide database and enable `z` in PowerShell 7. |
| `[terminal]` `long-command-notifications` | `true` | Notify on completion of background shell commands lasting at least ten seconds. |
| `[window]` `confirm-close-surface` | `"true"` | Asks once before closing a split, tab, or window if any affected session is active and away from a recognized shell prompt. Sessions without prompt markers also ask. Use `"always"` to include active sessions at a prompt, or `"false"` to skip confirmation. |
| `[terminal]` `clipboard-read` / `clipboard-write` | `ask` / `ask` | [OSC 52 clipboard policies](#clipboard-permissions-for-terminal-programs) |
| `[window]` `tab-title` | `auto` | Choose `auto`, `directory`, `profile` or `application`. Manual names take priority. |
| `[terminal]` `title-report` | `false` | Set to `true` to allow terminal title reporting via CSI 21 t. |
| `[window]` `allow-window-resize` | `false` | Allow a program in the foreground, unsplit tab to request a window resize. Applies to new sessions. |
| `[terminal]` `answerback` | empty | Printable ASCII response to ENQ, up to 128 characters. Applies to new sessions. |
| `[terminal]` `check-for-updates` / `update-channel` | `true` / `auto` | [Background update checks and release channels](#updates) |

## Keyboard shortcuts

In **Settings → Keybindings**, search by action or key combination. Select an action and choose **Record** or **Disable**. Use **↺** next to the binding to restore the preset.

Set `shortcut-style` under `[keybindings]`. The default `mac` preset uses the left Alt key and passes chords such as Ctrl+C to the shell. The `windows` preset uses Windows-style shortcuts. The `tui` preset reserves common app keys described in [Terminal apps](#terminal-apps).

| Action name | `mac` | `windows` | `tui` |
| --- | --- | --- | --- |
| `tab.new` | Alt+T | Ctrl+Shift+T | Ctrl+Shift+T |
| `window.shellMenu` | Alt+↓ | Ctrl+Shift+↓ | Ctrl+Shift+↓ |
| `window.new` | Alt+N | Ctrl+Shift+N | Ctrl+Shift+N |
| `tab.previous` / `tab.next` | Alt+Shift+[ / Alt+Shift+] | Ctrl+Shift+Tab / Ctrl+Tab | Ctrl+Shift+PageUp / Ctrl+Shift+PageDown |
| `pane.splitRight` / `pane.splitDown` | Alt+D / Alt+Shift+D | Ctrl+Shift+D / Ctrl+Shift+E | Ctrl+Shift+D / Ctrl+Shift+E |
| `pane.previous` / `pane.next` | Alt+[ / Alt+] | Ctrl+[ / Ctrl+] | Ctrl+Shift+[ / Ctrl+Shift+] |
| `pane.close` | Alt+W | Ctrl+Shift+W | Ctrl+Shift+W |
| `terminal.search` | Alt+F | Ctrl+Shift+F | Ctrl+Shift+F |
| `terminal.copy` / `terminal.paste` | Alt+C / Alt+V | Ctrl+Shift+C / Ctrl+Shift+V | Ctrl+Shift+C / Ctrl+Shift+V |
| `terminal.scrollUp` / `terminal.scrollDown` | Shift+PageUp / Shift+PageDown | Shift+PageUp / Shift+PageDown | Copy mode or mouse wheel |
| `terminal.scrollTop` / `terminal.scrollBottom` | Shift+Home / Shift+End | Shift+Home / Shift+End | Copy mode or scrollbar |
| `terminal.previousPrompt` / `terminal.nextPrompt` | Ctrl+Alt+PageUp / Ctrl+Alt+PageDown | Ctrl+Alt+PageUp / Ctrl+Alt+PageDown | Ctrl+Alt+PageUp / Ctrl+Alt+PageDown |
| `settings.open` | Alt+, | Ctrl+, | Ctrl+, |
| `window.zoomIn` / `window.zoomOut` / `window.resetZoom` | Alt+= / Alt+- / Alt+0 | Ctrl+= / Ctrl+- / Ctrl+0 | Ctrl+= / Ctrl+- / Ctrl+0 |
| `window.commandPalette` | Alt+P | Ctrl+Shift+P | Ctrl+Shift+P |
| `window.sessionSwitcher` | Alt+S | Ctrl+Shift+S | Ctrl+Shift+S |
| `tab.rename` | Alt+R | Ctrl+Shift+R | Ctrl+Shift+R |
| `tab.select1` … `tab.select9` | Alt+1…9 | Ctrl+Shift+1…9 | — |
| `tab.last` | Alt+Q | Ctrl+Shift+Q | — |
| `tab.moveLeft` / `tab.moveRight` | Alt+Shift+←/→ | Ctrl+Shift+←/→ | — |
| Move the active tab and its splits to a new window (`tab.moveToNewWindow`) | — | — | — |
| Move to another visible window in the same Still process (`tab.moveToNextWindow`) | — | — | — |
| `pane.focusLeft` / `pane.focusDown` / `pane.focusUp` / `pane.focusRight` | Alt+H/J/K/L | Ctrl+Shift+H/J/K/L | — |
| `pane.resizeLeft` / `pane.resizeDown` / `pane.resizeUp` / `pane.resizeRight` | Alt+Shift+H/J/K/L | Ctrl+Alt+Shift+H/J/K/L | — |
| `pane.maximize` | Alt+Enter | Ctrl+Shift+Enter | — |
| `pane.equalize` | Alt+Shift+B | Ctrl+Shift+B | — |
| `terminal.copyMode` | Alt+M | Ctrl+Shift+M | Ctrl+Shift+M |
| `terminal.quickHints` | Alt+O | Ctrl+Shift+O | Ctrl+Shift+O |
| `terminal.copyLastOutput` | Alt+Shift+C | — | — |
| `terminal.copyLastCommand` | Alt+Shift+Y | — | — |
| `terminal.selectLastOutput` | Alt+U | — | — |
| `window.focusNext` / `window.focusPrevious` | F6 / Shift+F6 | F6 / Shift+F6 | — |
| `terminal.contextMenu` | Shift+F10 | Shift+F10 | — |

Override an action under `[keybindings]` using Ctrl, Shift, or Alt with a letter, digit, or a supported key such as PageUp. You can also bind **F1** through **F24** individually. Set an action to `none` to disable it. An explicit binding takes precedence over the preset. Two explicit actions must use different chords.

Search by label or ID in the palette and Settings. Replace legacy command names manually using the table above, for example `copy` with `terminal.copy`. Still does not convert old bindings automatically.

```toml
[keybindings]
"terminal.search" = "Ctrl+Shift+F"
"terminal.paste" = "none"
```

### Working from the keyboard

- **Find commands.** Press **Left Alt+P**, type a few letters, choose with ↑/↓ and press Enter. Esc cancels. The palette shows effective shortcuts and explains disabled actions. A dash in the table means you can run the command from the palette or bind it yourself.
- **Switch sessions.** Press **Left Alt+S** to filter tabs and panes by title, shell or directory. Still asks other visible windows launched from the same executable for session labels, directories, IDs, last focus times and attention status. Replies join the open list. Use Left Alt+R to name the tab, or submit an empty name to restore its automatic title. Hold Left Alt to see bound tab numbers.
- **Manage panes.** H, J, K and L correspond to left, down, up and right. Use the chords above to focus a neighbor or move the nearest divider on that axis. Hold to resize continuously. Repeat Maximize Pane to restore the layout. Equalize Panes allocates space by the number of leaves in each branch.
- **Reach controls.** F6 and Shift+F6 cycle through the terminal, tab strip and open search bar. On the strip use ←/→ to switch tabs, Home/End for the first and last tabs, Tab or Shift+Tab to reach the new tab and profile buttons, Enter to activate and Esc to return. The Menu key opens the context menu. Ctrl+Enter in search copies the selection and closes search.
- **Copy a command.** With shell markers, Left Alt+Shift+C copies the previous output, Left Alt+Shift+Y copies its command and Left Alt+U selects its output. Use copy mode if markers are unavailable.
- **Follow hints.** Left Alt+O labels up to 26 visible targets. Press a letter to review and open a URL, OSC 8 link or local path. Files use Still’s existing editor or image viewer, and directories open in Explorer. IPv4 addresses and Git-style hexadecimal IDs copy directly. Shift+letter copies any target. Esc cancels.

### Copy mode

Press **Left Alt+M** to browse while the program keeps running. Move with arrows or H/J/K/L, use W/B for whitespace-separated words, 0 and $ for line boundaries, PageUp/PageDown for pages, and G or Shift+G for the top or bottom.

Start a selection with V, Shift+V for lines or Ctrl+V for rectangles. Shift+arrows also extend a selection. Press / to search, type the query and press Enter to resume browsing. Use N or Shift+N to repeat forward or backward. Y or Enter copies and exits. Esc cancels the selection first, then exits.

### Optional leader key

Set `"window.leader" = "F12"` or another available chord under `[keybindings]` to enable the prefix. Within 2.5 seconds press D or Shift+D to split, H/J/K/L to focus a pane, Z to maximize or restore, [ for copy mode, P for the command palette or ? for help. Esc cancels. Repeat the prefix to send it to the terminal.

## Updates

### Find your version and check for updates

To see the version you are running, open the launch menu beside **+** and choose **About Still Terminal…**.

Still checks GitHub in the background while the terminal is open. A dot beside **+** means an update is available. Select **Update available** from the launch menu to open the release page and download the installer or portable ZIP. Select **Check for updates…** when you want to check immediately.

### Choose an update channel

In **Settings → About**, choose an **Update channel** for both background and manual checks. All channels offer only versions newer than the installed version.

- **Automatic (match installed version)** checks for stable releases on stable builds. Preview builds also check for releases at the same or a later stage (Alpha, Beta, release candidate, stable). This is the default (`update-channel = "auto"`).
- **Stable only** checks for stable releases (`update-channel = "stable"`).
- **Stable and prerelease** checks for stable releases and all preview stages, including Alpha (`update-channel = "prerelease"`).

To turn off background checks, clear **Automatic checks** in **Settings → About**, or set `check-for-updates = false` under `[terminal]`. Manual checks remain available.

## Terminal compatibility

Still uses Ghostty VT for emulation and bundles Microsoft ConPTY and OpenConsole for shell I/O. The renderer uses Direct3D 11 and Direct2D, with DirectWrite for text and WARP as a software fallback. Sessions receive `TERM=xterm-256color`, `COLORTERM=truecolor`, and `TERM_PROGRAM=Still`.

| Area | Behavior |
| --- | --- |
| Text and color | 256 colors, RGB, reverse video, blinking text, and independently colored underline styles. Grapheme clustering is enabled by default and DirectWrite uses system font fallback. |
| Output | Alternate screen, scrollback, and synchronized output. If an app leaves a synchronized update open, Still presents the pending output after about one second. |
| Keyboard and mouse | Application cursor and keypad modes, focus reports, and vertical and horizontal mouse-wheel reports. Apps that negotiate Kitty keyboard mode can receive distinct sequences for modified keys. |
| Text layout | The terminal uses a fixed cell grid. Grapheme clusters within cells are supported. Programming ligatures retain the original cell positions. Visual bidirectional reordering is unavailable. |
| Clipboard | Selection copy supplies formatted HTML and Unicode text. Bracketed paste preserves text boundaries when ConPTY forwards the markers. By default, OSC 52 reads and writes require confirmation in the focused pane. Kitty paste events support Unicode text and the Windows `PNG` clipboard format in the focused pane when the application enables mode 5522. The event authorizes one clipboard read. Application-initiated Kitty clipboard reads and writes are unavailable. |
| Kitty graphics | PNG, RGB, RGBA and indexed color, direct and local file transfers, Unicode placeholders, related placements and animation. Supports protocol and feature queries. |
| Sixel graphics | DEC bitmap sequences, RGB/HLS color registers, transparency and display modes. Advertised through DA1, XTSMGRAPHICS and `TERM_FEATURES`. |
| iTerm2 images | OSC 1337 single and multipart transfers, inline images, animated GIFs, PDF page previews, and video for containers and codecs supported by Windows Media Foundation. Non-inline files open a Save dialog when the receiving pane is active. Supports capability and cell-size queries. |
| Accessibility | Windows UI Automation exposes tabs, panes, recovery actions, and read-only text, caret, and selection for visible panes. Scroll to bring retained history into view. Search and paste review use native Windows controls. |

## Troubleshooting

| Symptom | What to check |
| --- | --- |
| Git Bash is missing | Use **Manage profiles… → Locate Git Bash…** to select the Git for Windows `bin\bash.exe`, or set `bash` under `[terminal]`. |
| Still reports a missing dependency | Reinstall or extract the complete package. Keep `ghostty-vt.dll`, `conpty.dll`, and `OpenConsole.exe` from the same release next to `Still.exe`. |
| A session starts in another folder | Check the profile's `directory`, startup scripts that may change folders, and whether the preceding shell reported its current folder via OSC 7. |
| Terminal app keys trigger Still shortcuts | Try the `tui` preset or remap the conflicting action in `[keybindings]`. |
| Configuration changes do not take effect | Open **Settings** to check for a load error. Settings such as the shell and scrollback budget apply when you open a new session. See [Edit settings](#edit-settings). |

To copy a diagnostic summary, press **Left Alt+Shift+F12** in `mac` or **Ctrl+Shift+F12** in `windows` and `tui`. It includes the Still and dependency versions and recent error codes. If Still fails to start, run the dependency report with redirected standard output.

```powershell
.\Still.exe --dependency-report > dependency-report.txt
```

When [reporting an issue](https://github.com/katzzy/Still/issues), include the Still version, Windows build and architecture, shell or profile, and the shortest steps that reproduce the problem. Review logs and screenshots for private information before sharing.
