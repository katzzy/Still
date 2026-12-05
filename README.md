# Still Terminal

[简体中文](README.zh-CN.md)

Still Terminal is a native Windows terminal for Git Bash. Use tabs and split panes to work in several shells in one window, and search scrollback in the active pane. It uses Ghostty's `libghostty-vt` for terminal emulation, Windows ConPTY for shell sessions, and Direct2D and DirectWrite for rendering.

## Install and launch

**Requirements** · Windows 10 22H2 or Windows 11 (x64), with Git for Windows installed.

- **Installer** · Run `Still-Terminal-<version>-win-x64-setup.exe` to install for your Windows account and add a Start menu shortcut.
- **Portable ZIP** · Extract the entire archive and run `Still.exe`. Keep `ghostty-vt.dll` in the same directory.
- **First launch** · If Still cannot find Git Bash, click **Locate Git Bash…** and select `bin\bash.exe` in your Git for Windows installation.

### Open in a specific folder

During setup, enable **Add Open Still here to File Explorer**. Right-click a folder or the background inside a folder and select **Open Still here**. On Windows 11, look under **Show more options**.

To open a folder from PowerShell, run the following from the directory containing `Still.exe`.

```powershell
.\Still.exe --working-directory "C:\Projects\My Project"
```

New tabs, panes, and windows inherit the active session's local working directory when the shell reports it via OSC 7. Otherwise, they use the configured starting directory.

## Everyday use

Click **+** to open a tab, drag tabs to reorder them, and drag a split divider to resize the panes. Hold **Shift** while selecting text in programs that capture mouse input, such as Vim.

| Action | Shortcut |
| --- | --- |
| New tab / new window | `Ctrl+Shift+T` / `Ctrl+Shift+N` |
| Next / previous tab | `Ctrl+Tab` / `Ctrl+Shift+Tab` |
| Split side by side / top and bottom | `Ctrl+Shift+D` / `Ctrl+Shift+E` |
| Previous / next pane | `Ctrl+[` / `Ctrl+]` |
| Close active pane or tab | `Ctrl+Shift+W` |
| Search active pane | `Ctrl+Shift+F`, then `Enter` / `Shift+Enter` to search forward / backward, or `Esc` to close |
| Copy / paste | `Ctrl+Shift+C` / `Ctrl+Shift+V` |
| Scroll through history | Mouse wheel or `Shift+Page Up` / `Shift+Page Down` |
| Zoom in / out / reset | `Ctrl+Plus` / `Ctrl+Minus` / `Ctrl+0` |

## Configure

Copy [`config.ini.example`](config.ini.example) to `%LOCALAPPDATA%\Still Terminal\config.ini`. Edit the `[terminal]` section to set the Git Bash path, starting directory, font, colors, padding, or scrollback size. Leave `bash` empty for automatic detection. If you use non-ASCII paths or font names, save the file as UTF-16 LE with a BOM. Restart Still Terminal to apply the changes.

## Build and test

Install Visual Studio 2022 Build Tools with **Desktop development with C++**, the Windows SDK, and CMake 3.24 or newer. Install Git for Windows to run the shell integration test. Packaging also requires Inno Setup 6.3 or newer.

Run from the repository root in PowerShell.

```powershell
.\scripts\build.ps1
```

The script downloads and verifies the pinned `libghostty-vt` archive, builds `build\Release\Still.exe`, and runs the Git Bash integration and window regression tests. Add `-Package` to generate the portable ZIP, installer, and SHA-256 checksum file in `dist/`.

Use [`scripts/benchmark.ps1`](scripts/benchmark.ps1) to measure time to the first rendered frame and time until Git Bash can execute a command. The methodology and historical results are in [PERFORMANCE.md](PERFORMANCE.md) (Chinese).

## License

Still Terminal is available under the [MIT License](LICENSE). See [third-party licenses](THIRD-PARTY-LICENSES.txt) for the bundled Ghostty library.
