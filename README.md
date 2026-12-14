# Still Terminal

[简体中文](README.zh-CN.md) · [Download](https://github.com/katzzy/Still/releases) · [User guide](docs/user-guide.md)

Still is a native Windows terminal for PowerShell, Command Prompt, Git Bash, and interactive tools such as Codex CLI and Claude Code. Use tabs and split panes to keep several sessions in one window.

![Still Terminal with PowerShell and Command Prompt tabs, and side-by-side panes showing Git status and CTest results](docs/still-terminal.jpg)

## Install

Still supports **Windows 10 22H2 and Windows 11 (x64)**. Choose a package from [GitHub Releases](https://github.com/katzzy/Still/releases).

| Package | How to start |
| --- | --- |
| Installer (`*-setup.exe`) | Run setup, then open **Still Terminal** from Start. Setup can add **Open Still here** to File Explorer’s context menu. |
| Portable ZIP (`*-win-x64.zip`) | Extract the full archive and run `Still.exe` from the extracted folder. |

Windows PowerShell is the built-in default. Use the arrow next to **+** to choose a different shell or launch profile. To use Git Bash, install Git for Windows. If Git Bash is missing from the menu, choose **Add Git Bash…** and select its `bin\bash.exe`.

[Installer preferences](docs/user-guide.md#choose-settings-at-installation) · [Version and updates](docs/user-guide.md#updates)

## Quick start

| Action | Default shortcut |
| --- | --- |
| Open a tab | `Left Alt+T` |
| Split right or down | `Left Alt+D` / `Left Alt+Shift+D` |
| Search the active pane | `Left Alt+F` |
| Open Settings | `Left Alt+,` |

Open **Settings** to set your default shell, font, colors, launch profiles and shortcuts. You can also edit `config.ini`. Still reloads it when saved. [Configuration guide](docs/user-guide.md#configuration-file)

## What you can do

- Search a pane’s scrollback, jump between prompts in supported shells, and edit multiline text before pasting. [Sessions and folders](docs/user-guide.md#sessions-and-folders) · [Search, copy, and paste](docs/user-guide.md#search-copy-and-paste)
- Save commands, arguments, working directories, and environment variables as launch profiles. Use the `tui` shortcut preset for apps that need their own key bindings. [Terminal apps](docs/user-guide.md#terminal-apps) · [Example configuration](config.ini.example)
- Run apps that use Kitty keyboard mode or display graphics through Kitty, Sixel, and iTerm2. [Terminal compatibility](docs/user-guide.md#terminal-compatibility)

Still uses GPU-accelerated rendering with a WARP software fallback. See the measured startup, rendering, and streaming results. [Performance report](https://github.com/katzzy/Still/blob/HEAD/docs/performance.md)

## Build and contribute

Build on Windows x64 with Visual Studio’s **Desktop development with C++** workload and CMake. From the repository root, run the following in PowerShell. The build script verifies the pinned runtime dependencies, builds `Still.exe`, and runs CTest.

```powershell
.\scripts\build.ps1
.\build\Release\Still.exe
```

The developer guide covers build requirements, testing, packaging, and publishing. When reporting an issue, include your Still and Windows versions, the shell or application involved, and steps to reproduce it. [Developer guide](https://github.com/katzzy/Still/blob/HEAD/docs/development.md) · [Troubleshooting](docs/user-guide.md#troubleshooting)

Still Terminal is open source under the MIT License. Release packages include third-party notices in `THIRD-PARTY-LICENSES.txt`. [License](LICENSE) · [Third-party notice template](https://github.com/katzzy/Still/blob/HEAD/THIRD-PARTY-LICENSES.txt.in)
