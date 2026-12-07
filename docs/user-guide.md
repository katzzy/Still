# Using Still Terminal

[简体中文](user-guide.zh-CN.md) · [Home](../README.md)

## Tabs, panes, and working directories

Use **+** to start the default session and the adjacent arrow to choose a shell or launch profile. Drag tabs to reorder them. A split starts a separate session using the active pane’s shell or profile. Drag the divider to resize the panes.

To choose the first session’s working directory, use **Open Still here** in File Explorer or run this from the directory containing `Still.exe`.

```powershell
.\Still.exe --working-directory "C:\Projects\My Project"
.\Still.exe --shell cmd --working-directory "C:\Projects\My Project"
.\Still.exe --profile "Build Tools"
.\Still.exe --help
```

`--shell` accepts `bash`, `cmd`, `powershell`, and `pwsh`. `--profile` accepts a launch profile name from `config.ini`. Choose one of the two for the first tab. An explicit `--working-directory` takes precedence over the profile's directory, followed by the general fallback.

A shell can report its current local directory to Still via OSC 7. Still uses that directory for ordinary new tabs, panes, and windows when available. A new tab with a launch profile uses the profile’s `directory` if set, and a split of a profile session can reuse its original starting folder. Set `directory` under `[terminal]` for the general fallback.

## Search, select, and paste

- **Search** opens a text field for the active pane. Press `Enter` for the next match, `Shift+Enter` for the previous match, or `Esc` to close it.
- **Selection and scrolling** use the mouse. When an app such as Vim captures mouse input, hold `Shift` while dragging to select or while rolling the wheel to scroll the terminal’s history.
- **Open web links** in your default browser by holding `Left Alt` (`mac`), `Ctrl` (`windows`), or `Ctrl+Shift` (`tui`) and left-clicking a link. This works with printed `http://` and `https://` URLs and OSC 8 hyperlinks to web pages.
- **Multiline paste** opens an editor. `Enter` inserts a line break, **Paste into terminal** sends the edited text, and `Esc` cancels. Single-line text goes directly to the session.

## Keyboard shortcuts

Choose a preset with `shortcut-style` under `[terminal]`. The default `mac` preset uses the left Alt key and leaves chords such as `Ctrl+C` to the shell. The `tui` preset leaves Alt letter keys, `Ctrl+Tab`, and `Shift+PageUp/PageDown` available to terminal apps.

| Action name | `mac` | `windows` | `tui` |
| --- | --- | --- | --- |
| `new-tab` | Alt+T | Ctrl+Shift+T | Ctrl+Shift+T |
| `shell-menu` | Alt+↓ | Ctrl+Shift+↓ | Ctrl+Shift+↓ |
| `new-window` | Alt+N | Ctrl+Shift+N | Ctrl+Shift+N |
| `previous-tab` / `next-tab` | Alt+Shift+[ / Alt+Shift+] | Ctrl+Shift+Tab / Ctrl+Tab | Ctrl+Shift+PageUp / Ctrl+Shift+PageDown |
| `split-right` / `split-down` | Alt+D / Alt+Shift+D | Ctrl+Shift+D / Ctrl+Shift+E | Ctrl+Shift+D / Ctrl+Shift+E |
| `previous-pane` / `next-pane` | Alt+[ / Alt+] | Ctrl+[ / Ctrl+] | Ctrl+Shift+[ / Ctrl+Shift+] |
| `close` | Alt+W | Ctrl+Shift+W | Ctrl+Shift+W |
| `search` | Alt+F | Ctrl+Shift+F | Ctrl+Shift+F |
| `copy` / `paste` | Alt+C / Alt+V | Ctrl+Shift+C / Ctrl+Shift+V | Ctrl+Shift+C / Ctrl+Shift+V |
| `scroll-up` / `scroll-down` | Shift+PageUp / Shift+PageDown | Shift+PageUp / Shift+PageDown | Mouse wheel |
| `open-config` | Alt+, | Ctrl+, | Ctrl+, |
| `zoom-in` / `zoom-out` / `reset-zoom` | Alt+= / Alt+- / Alt+0 | Ctrl+= / Ctrl+- / Ctrl+0 | Ctrl+= / Ctrl+- / Ctrl+0 |

Override a preset binding in `[shortcuts]` using an action name from the table. Use `Ctrl`, `Shift`, or `Alt` with a letter, digit, or supported named key such as `PageUp`. Function keys `F1`–`F24` can also be used alone. Set a binding to `none` to disable it.

```ini
[shortcuts]
search=Ctrl+Shift+F
paste=none
```

## Configure Still

The installer’s **Default shell** page lists the shells it detects on your computer. A fresh installation preselects Windows PowerShell. During an upgrade, **Keep my current default** retains your settings. Choosing a shell on this page also switches the default away from any custom launch profile.

In **Keyboard shortcuts**, choose Still's left Alt shortcuts, Windows style, or **Terminal apps first** (the `tui` preset). In **Personalize Still Terminal**, you can preview three font sizes and browse for a default starting folder. For a new configuration, Setup preselects the Still shortcut preset, 12 pt, and your home folder. If you already have a configuration, including one from the portable build, Setup defaults to keeping your settings. Custom shortcut bindings keep their priority over the selected preset. A folder passed on the command line or through **Open Still here** takes priority over this starting folder. Silent installation leaves the configuration alone.

Open the configuration with `Left Alt+,` or `Ctrl+,`, depending on your preset. Still opens `%LOCALAPPDATA%\Still Terminal\config.ini` in Notepad and creates it from the built-in defaults when needed. Keep its UTF-16 LE encoding when editing non-ASCII paths or font names. Save and restart Still to apply changes. The installer and portable ZIP both use this file for the current Windows account.

| Setting in `[terminal]` | Default | Accepted values or purpose |
| --- | --- | --- |
| `shell` | `powershell` | `bash` (Git Bash), `cmd` (Command Prompt), `powershell` (Windows PowerShell), or `pwsh` (PowerShell 7). Still falls back to Windows PowerShell when the selected Git Bash or PowerShell 7 installation is unavailable. |
| `bash` | Empty | Path to Git for Windows’ `bin\bash.exe`. Empty enables detection. |
| `directory` | `%USERPROFILE%` | Fallback starting folder |
| `font` | `Consolas` | Installed monospaced font family with consistent cell widths across styles. Still uses Consolas for unavailable or incompatible fonts, or Courier New if Consolas is unavailable. |
| `font-size` | `12` | Integer points, 8–36. Zoom uses the same range. |
| `padding` | `12` | Space around the terminal grid, 0–40 at 96 DPI |
| `background` / `foreground` | `#15171b` / `#e2e4e9` | Hex RGB colors |
| `scrollback-mib` | `16` | History budget per session, 1–128 MiB |
| `shortcut-style` | `mac` | `mac`, `windows`, or `tui` |
| `bell` | `on` | Set to `off` to disable the background-tab marker. |
| `scroll-on-input` | `on` | Set to `off` to keep the current history position when typing. |
| `input-mode` | `native` | Use `vt` for the standard VT compatibility path, or override it in a launch profile. |
| `default-profile` | Empty | Name of the launch profile to use by default |
| `kitty-image-previews` | `on` | Gives new sessions `KITTY_WINDOW_ID=0` for apps such as Codex CLI that check for Kitty image support. A launch profile can override the variable. |

See the [example configuration](../config.ini.example) for a ready-to-edit starting point.

### Launch profiles

Define a `[profile:Name]` section, then select its name from the menu next to **+**. Set `default-profile=Name` under `[terminal]` to use it for standard launches and the **+** button. Splitting or restarting a failed session reuses its profile.

```ini
[profile:PowerShell 7 (custom)]
executable=pwsh.exe
arguments=-NoLogo
directory=%USERPROFILE%

[environment:PowerShell 7 (custom)]
EDITOR=notepad.exe
```

`executable` can be an absolute path or an executable name on `PATH`. Use Windows command-line quoting in `arguments`. To launch a batch file, set `executable=cmd.exe` and invoke the file from `arguments`. `[environment:Name]` sets environment variables for that profile’s child process.

### Terminal apps

For apps such as Codex CLI and Claude Code, use the `tui` preset when you need their own keybindings. Set `shift-enter=ctrl-j` in a profile if the app uses Ctrl+J for a line break.

To attach a screenshot in native Windows Codex CLI, copy it to the Windows clipboard and press `Ctrl+Alt+V`. Still's Paste shortcut also delegates to the app when the clipboard contains an image and no text. Use `Alt+V` in the default `mac` preset or `Ctrl+Shift+V` in the `windows` and `tui` presets.

For a trusted profile, set `clipboard-write=on` to let the focused pane write clipboard text with OSC 52, or `clipboard-read=on` to let it read clipboard text. Both options default to off. Read access applies to programs running in that profile, including remote processes connected through it.

When a client negotiates Kitty keyboard mode, Still uses that encoding. In `input-mode=vt`, Shift+Tab and Esc use standard VT sequences. Shift/Ctrl+Enter without an explicit mapping is suppressed to avoid submitting the command as a plain Enter.

When a TUI has mouse reporting enabled, the `tui` preset passes `Ctrl+wheel` to the app. Use `Shift+wheel` to scroll terminal history. Use the app’s own history controls while it occupies the alternate screen.

## Terminal compatibility

Still uses Ghostty VT for terminal emulation, the bundled Microsoft ConPTY and OpenConsole for shell I/O, and DirectWrite for text. Sessions receive `TERM=xterm-256color`, `COLORTERM=truecolor`, and `TERM_PROGRAM=Still`.

| Area | Behavior |
| --- | --- |
| Text and color | 256 colors, RGB, reverse video, blinking text, and independently colored underline styles. Grapheme clustering is enabled by default and DirectWrite uses system font fallback. |
| Output | Alternate screen, scrollback, and synchronized output. If an app leaves a synchronized update open, Still presents the pending output after about one second. |
| Keyboard and mouse | Application cursor and keypad modes, focus reports, and vertical and horizontal mouse-wheel reports. Apps that negotiate Kitty keyboard mode can receive distinct sequences for modified keys. |
| Clipboard | Selection copy supplies both formatted HTML and Unicode text. Bracketed paste preserves text boundaries when ConPTY forwards the markers. OSC 52 reads and writes Unicode text from the focused pane when enabled in its profile. |
| Kitty graphics | Static images over direct PNG, RGB, and RGBA transfers, with chunking, placement, layering, and deletion. |
| Accessibility | Windows UI Automation exposes tab navigation, the pane structure, and session recovery actions. Search and paste review use native Windows controls. |

## Troubleshooting

- **Copy diagnostics.** Use `Left Alt+Shift+F12` in Mac style or `Ctrl+Shift+F12` in Windows and TUI styles. The summary contains application and dependency versions and recent error codes. For startup failures, `Still.exe --dependency-report` prints dependency details when stdout is redirected.
- **Git Bash is missing from the menu.** Select **Add Git Bash…** or fill in `bash` under `[terminal]`. Use the `bin\bash.exe` from Git for Windows.
- **A dependency error appears at startup.** Extract or reinstall the complete package. Keep `ghostty-vt.dll`, `conpty.dll`, and `OpenConsole.exe` beside `Still.exe` from the same release.
- **A session starts in a different folder.** Check the profile’s `directory`, the shell’s startup scripts, and whether the previous session reported a local path via OSC 7.
