# Still Terminal

[简体中文](README.zh-CN.md) · [Download](https://github.com/katzzy/Still/releases) · [User guide](docs/user-guide.md)

**A native Windows terminal for everyday shells and interactive command-line tools.**

Keep a build running next to the shell you’re working in. Still brings PowerShell, Command Prompt, Git Bash, and tools like Codex CLI and Claude Code together in a compact Windows window.

![Still Terminal with PowerShell and Command Prompt tabs, and side-by-side panes showing Git status and CTest results](docs/still-terminal.jpg)

## Why Still?

- **Quick to open and responsive as output scrolls.** Still starts shell sessions off the UI thread and uses GPU acceleration, cached glyphs, and incremental row redraws to keep rendering work down. It falls back to WARP software rendering if hardware initialization fails. [Startup and rendering benchmarks](https://github.com/katzzy/Still/blob/HEAD/docs/development.md#measure-startup-and-rendering)
- **Close a session and move on.** Still cleans up the session’s process tree in the background when you close its pane, tab, or window. If cleanup stalls after the last window closes, a timeout lets Still exit. [Session lifecycle](docs/user-guide.md#close-a-session)
- **Find the command or output you need.** Keep tasks visible in independent panes, search one pane’s scrollback, and jump between prompts in supported shells. New sessions can pick up the current directory, and multiline paste gives you a chance to edit before sending. [User guide](docs/user-guide.md)
- **Set up terminal apps once.** Launch profiles save the command, arguments, working directory, and environment. The `tui` preset leaves common shortcuts to the running app, and Kitty support adds extended keyboard input and inline static image previews. [Codex CLI and Claude Code examples](config.ini.example)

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

Still Terminal is open source under the MIT License. Release packages include third-party notices in `THIRD-PARTY-LICENSES.txt`. [License](LICENSE) · [Third-party notice template](https://github.com/katzzy/Still/blob/HEAD/THIRD-PARTY-LICENSES.txt.in)
