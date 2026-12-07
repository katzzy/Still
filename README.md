# Still Terminal

[简体中文](README.zh-CN.md) · [Download](https://github.com/katzzy/Still/releases) · [User guide](docs/user-guide.md)

**A native Windows terminal for everyday shells and interactive command-line tools.**

Run PowerShell, Command Prompt, and Git Bash side by side. Keep a build running while you work in Codex CLI or Claude Code, search the output in one pane, and review multiline commands before sending them to the shell.

![Still Terminal with PowerShell and Command Prompt tabs, and side-by-side panes showing Git status and CTest results](docs/still-terminal.jpg)

## Why Still?

- **GPU-accelerated rendering on Windows.** Still uses Direct3D 11 and Direct2D for rendering and DirectWrite for text. If hardware initialization fails, Still falls back to WARP software rendering. Glyph caching and incremental row redraws reduce rendering work as output arrives. Ghostty VT handles terminal emulation, and Microsoft ConPTY connects shell sessions.
- **Room for terminal apps to use their own shortcuts.** The `tui` preset passes keys such as Alt+letter to the running app. Still also supports the Kitty keyboard protocol and inline previews for static Kitty images. The sample configuration includes launch profiles for Codex CLI and Claude Code. [Example configuration](config.ini.example)
- **Keep several tasks in view.** Drag tabs to reorder them and split a tab right or down into independent sessions. Search the active pane’s scrollback, edit multiline clipboard text before sending it, and save reusable launch profiles with their own arguments, working directory, and environment variables. [User guide](docs/user-guide.md)

## Install

Still supports **Windows 10 22H2 and Windows 11 (x64)**. Choose a package from [GitHub Releases](https://github.com/katzzy/Still/releases).

| Package | How to start |
| --- | --- |
| Installer (`*-setup.exe`) | Run setup, then open **Still Terminal** from Start. Setup can add **Open Still here** to File Explorer’s context menu. |
| Portable ZIP (`*-win-x64.zip`) | Extract the full archive and run `Still.exe` from the extracted folder. |

Windows PowerShell is the built-in default. Use the arrow next to **+** to choose a different shell or launch profile. To use Git Bash, install Git for Windows. If Git Bash is missing from the menu, choose **Add Git Bash…** and select its `bin\bash.exe`.

## Quick start

| Action | Default shortcut |
| --- | --- |
| Open a tab | `Left Alt+T` |
| Split right or down | `Left Alt+D` / `Left Alt+Shift+D` |
| Search the active pane | `Left Alt+F` |
| Open `config.ini` | `Left Alt+,` |

Use `config.ini` to set your default shell, font, colors, and launch profiles. Choose a Windows-style or TUI-friendly shortcut preset, or override individual bindings. Save and restart Still to apply changes. [Configuration guide](docs/user-guide.md#configuration-file)

## Build and contribute

Build on Windows x64 with Visual Studio’s **Desktop development with C++** workload and CMake. From the repository root, run the following in PowerShell. The build script verifies the pinned runtime dependencies, builds `Still.exe`, and runs CTest.

```powershell
.\scripts\build.ps1
.\build\Release\Still.exe
```

When reporting a terminal issue, include your Windows version, the shell or application involved, and steps to reproduce it. The development guide covers build requirements, regression tests, packaging, and how to measure startup and rendering. [Development guide](https://github.com/katzzy/Still/blob/HEAD/docs/development.md)

Still Terminal is open source under the MIT License. [License](LICENSE) · [Third-party notices](THIRD-PARTY-LICENSES.txt)
