# Still Terminal

[简体中文](README.zh-CN.md)

Still Terminal is a native Windows terminal with a compact, Ghostty-inspired title bar and Git Bash as its default shell. It uses `libghostty-vt` for terminal emulation, Windows ConPTY for shell sessions, and Direct2D and DirectWrite for GPU-accelerated rendering and text.

## Getting started

Still Terminal targets Windows 10 22H2 and Windows 11 on x64. Install Git for Windows, then run the setup executable for a per-user installation with a Start menu shortcut, or extract the portable ZIP and run `Still.exe`. Keep `ghostty-vt.dll` beside the portable executable. If Git Bash is not detected automatically, use the in-window picker to select `bin\bash.exe` in your Git installation.

Enable **Add Open Still here to File Explorer** during setup to open Git Bash in a selected folder or from the current folder's background. On Windows 11, look under **Show more options**. The portable ZIP leaves File Explorer unchanged.

In a single session, the title is centered and the `+` button opens a new tab. Once you have multiple tabs, drag them to reorder them. Drag a split divider to resize a pane. Hold Shift to select text in applications that capture mouse input, such as Vim. New tabs and panes use the current session's local directory when the shell reports it via OSC 7. Otherwise, they use the configured starting directory.

| Action | Shortcut |
| --- | --- |
| New tab / new window | Ctrl+Shift+T / Ctrl+Shift+N |
| Next / previous tab | Ctrl+Tab / Ctrl+Shift+Tab |
| Split side by side / top and bottom | Ctrl+Shift+D / Ctrl+Shift+E |
| Previous / next pane | Ctrl+[ / Ctrl+] |
| Close the current pane or tab | Ctrl+Shift+W |
| Search the current pane | Ctrl+Shift+F, Enter to find, Shift+Enter to reverse direction, Esc to close |
| Copy / paste | Ctrl+Shift+C / Ctrl+Shift+V |
| Scroll through history | Mouse wheel or Shift+Page Up / Shift+Page Down |
| Zoom in / out / reset | Ctrl+Plus / Ctrl+Minus / Ctrl+0 |

## Configuration

Copy [`config.ini.example`](config.ini.example) to `%LOCALAPPDATA%\Still Terminal\config.ini` and edit it to set the shell path, starting directory, font, colors, padding, or scrollback size. Restart Still Terminal to load the changes. Use UTF-16 LE with a BOM if the file contains non-ASCII paths or font names.

## Building from source

Install Visual Studio 2022 Build Tools with the Desktop development with C++ workload, the Windows SDK, and CMake. Packaging also requires Inno Setup 6.3 or newer. Run the following from the project directory in PowerShell.

```powershell
.\scripts\build.ps1 -Package
```

The script downloads and verifies the pinned `libghostty-vt` release, builds the app, and runs the Git Bash integration test. With `-Package`, it also writes the portable ZIP, setup executable, and SHA-256 checksums to `dist/`. Run `scripts/benchmark.ps1` from the source tree to measure time to the first rendered frame and time until Git Bash can execute a command.

## License

Still Terminal is available under the [MIT License](LICENSE). The portable package includes the [license for the bundled Ghostty library](THIRD-PARTY-LICENSES.txt).
