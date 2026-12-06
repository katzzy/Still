# Still Terminal

[简体中文](README.zh-CN.md)

Still Terminal is a native Windows terminal for Git Bash, Command Prompt (CMD), and Windows PowerShell. Use tabs and split panes to work in several shells in one window, and search scrollback in the active pane. It uses Ghostty's `libghostty-vt` for terminal emulation, Windows ConPTY for shell sessions, and Direct2D and DirectWrite for rendering.

## Install and launch

**Requirements** · Windows 10 22H2 or Windows 11 (x64). Git Bash requires Git for Windows.

- **Installer** · Run `Still-Terminal-<version>-win-x64-setup.exe` to install for your Windows account and add a Start menu shortcut.
- **Portable ZIP** · Extract the entire archive and run `Still.exe`. Keep `ghostty-vt.dll`, `conpty.dll`, and `OpenConsole.exe` in the same directory.
- **First launch** · If Still cannot find Git Bash, click **Locate Git Bash…** and select `bin\bash.exe` in your Git for Windows installation.

### Open in a specific folder

During setup, enable **Add Open Still here to File Explorer**. Right-click a folder or the background inside a folder and select **Open Still here**. On Windows 11, look under **Show more options**.

To open a folder from PowerShell, run the following from the directory containing `Still.exe`.

```powershell
.\Still.exe --working-directory "C:\Projects\My Project"
```

New tabs, panes, and windows inherit the active session's local working directory when the shell reports it via OSC 7. Otherwise, they use the configured starting directory.

## Everyday use

Click **+** to open a tab with the default shell, or click the arrow beside it to choose a shell for the new tab. Splitting a pane opens another session of that pane's shell. Drag tabs to reorder them and drag a split divider to resize the panes. Hold **Shift** while selecting text in programs that capture mouse input, such as Vim.

| Action | Mac style (default, left Alt) | Windows style |
| --- | --- | --- |
| New tab / new window | `Alt+T` / `Alt+N` | `Ctrl+Shift+T` / `Ctrl+Shift+N` |
| Choose a shell for a new tab | `Alt+↓` | `Ctrl+Shift+↓` |
| Next / previous tab | `Alt+Shift+]` / `Alt+Shift+[` | `Ctrl+Tab` / `Ctrl+Shift+Tab` |
| Split right / down | `Alt+D` / `Alt+Shift+D` | `Ctrl+Shift+D` / `Ctrl+Shift+E` |
| Previous / next pane | `Alt+[` / `Alt+]` | `Ctrl+[` / `Ctrl+]` |
| Close active pane or tab | `Alt+W` | `Ctrl+Shift+W` |
| Search active pane | `Alt+F` | `Ctrl+Shift+F` |
| Copy / paste | `Alt+C` / `Alt+V` | `Ctrl+Shift+C` / `Ctrl+Shift+V` |
| Open configuration | `Alt+,` | `Ctrl+,` |
| Zoom in / out / reset | `Alt+=` / `Alt+-` / `Alt+0` | `Ctrl+Plus` / `Ctrl+Minus` / `Ctrl+0` |

In search, `Enter` moves forward, `Shift+Enter` moves backward, and `Esc` closes the search. Use the mouse wheel or `Shift+Page Up` / `Shift+Page Down` to scroll through history.

Multiline clipboard text opens an editor before it reaches the terminal. Use `Ctrl+Home` to jump to the start, **Paste into terminal** to send the edited text, or `Esc` to cancel. While editing, `Enter` inserts a line break. A single-line paste goes straight to the terminal.

In Mac style, the active shell receives Ctrl chords such as `Ctrl+C`. The right Alt key remains available for terminal input and AltGr characters. Windows still handles shortcuts such as `Alt+Tab` and `Alt+F4`.

## Configure

Press `Alt+,` (`Ctrl+,` in Windows style) to open `%LOCALAPPDATA%\Still Terminal\config.ini` in Notepad. Still creates the file from [`config.ini.example`](config.ini.example) on first use and saves it as UTF-16 LE with a BOM to support non-ASCII paths and font names. Edit the `[terminal]` section to set the Git Bash path, starting directory, font, colors, padding, or scrollback size. Leave `bash` empty for automatic detection. Restart Still Terminal to apply the changes.

Set `shortcut-style=windows` in `[terminal]` to restore the Windows-style key bindings. Use `shortcut-style=mac` for the default Mac-style bindings.

Set `shell=bash`, `shell=cmd`, or `shell=powershell` in `[terminal]` to choose the shell for startup, new windows, and the **+** button. Git Bash is the default. `shell=powershell` launches the built-in Windows PowerShell (`powershell.exe`).

### Codex CLI, Claude Code, and other TUIs

- Set `shortcut-style=tui` in `[terminal]` to pass Alt letter keys, Ctrl+Tab, and Shift+PageUp/PageDown to the application. Use Ctrl+Shift+C/V for terminal copy and paste, Ctrl+Shift+PageUp/PageDown for tabs, and Ctrl+Shift+[/] for panes. Use the `[shortcuts]` section to replace a preset binding, for example with `search=Ctrl+Shift+F`, or disable it with `paste=none`.
- Hold Shift to select text or scroll terminal history when an app is reporting mouse events. Set `scroll-on-input=off` to keep the current scrollback position while typing. Use the application's history controls in the alternate screen.
- Define a `[profile:Name]` section with `executable` (an absolute path or a Windows executable on PATH) and optional `arguments` and `directory`. Arguments use Windows command-line quoting. Use `[environment:Name]` to override environment variables. Pick the profile from the menu beside **+**, or set `default-profile=Name`. Splits and session recovery reuse the profile. For a `.cmd` launcher, set the executable to `cmd.exe` and invoke the launcher through its arguments.
- Set `shift-enter=ctrl-j` in a launch profile to send LF for Shift+Enter when the app uses Ctrl+J for a line break. Multiline paste opens a review dialog.
- A BEL from a background session marks its tab. Set `bell=off` to disable the indicator. Set `clipboard-write=on` in a launch profile to allow OSC 52 text writes from its focused pane.

See the [example configuration](config.ini.example) for PowerShell 7, Codex, and Claude Code profiles and the [terminal capabilities](TERMINAL-CAPABILITIES.md) for binding names and test coverage.

## Build and test

Install Visual Studio or Build Tools with **Desktop development with C++** and the Windows SDK. Use CMake 3.24 or newer with Visual Studio 2022, or CMake 4.2 or newer with Visual Studio 2026. The build script selects the generator for the installed toolchain. Install Git for Windows to run the shell integration test. Packaging also requires Inno Setup 6.3 or newer.

Run from the repository root in PowerShell.

```powershell
.\scripts\build.ps1
```

The script downloads and verifies the pinned `libghostty-vt` archive, builds `build\Release\Still.exe`, and runs the Git Bash, dependency loading, and window regressions. Add `-Package` to generate the portable ZIP, installer, and SHA-256 checksum file in `dist/`. Run `pwsh -File scripts/verify-package.ps1 -Directory dist` to verify these packages. Use `-InstallLifecycle` in a disposable Windows profile for installation, reinstallation and uninstall verification. Supply `-PreviousInstaller` for an upgrade test.

To produce signed packages, run the build with `-Package -RequireSigned -SigningThumbprint <thumbprint> -SignTool <path> -TimestampUrl <url>` using a certificate available to SignTool. The build signs the application and installer before writing the package checksums. Add `-RequireSigned` when verifying the output.

Use [`scripts/benchmark.ps1`](scripts/benchmark.ps1) to measure time to the first rendered frame and time until Git Bash can execute a command.

See [terminal capabilities](TERMINAL-CAPABILITIES.md) for protocol, rendering, and accessibility behavior.

## License

Still Terminal is available under the [MIT License](LICENSE). See [third-party licenses](THIRD-PARTY-LICENSES.txt) for the bundled Ghostty library and Microsoft ConPTY runtime.
