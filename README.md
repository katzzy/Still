# Still Terminal

[简体中文](README.zh-CN.md)

Still Terminal is a native Windows terminal for Git Bash, Command Prompt, and Windows PowerShell. Keep several sessions in tabs or split panes, search the active pane’s output, and review multiline clipboard text before sending it to the shell.

![Still Terminal running Command Prompt and displaying a sample project tree](docs/still-terminal.jpg)

## Install

Still Terminal requires **Windows 10 22H2 or Windows 11 (x64)**. Install Git for Windows if you want to use Git Bash.

Get a package from [GitHub Releases](https://github.com/katzzy/Still/releases).

| Package | How to launch |
| --- | --- |
| `Still-Terminal-<version>-win-x64-setup.exe` | Run the installer for your Windows account, then open **Still Terminal** from Start. |
| `Still-Terminal-<version>-win-x64.zip` | Extract the whole archive, then open `Still.exe` in the extracted folder. |

Git Bash is the default shell. If Still cannot find it, select **Locate Git Bash…** and choose the `bin\bash.exe` from your Git for Windows installation. You can also open Command Prompt or Windows PowerShell from the arrow beside **+**.

## Get started

| To | Do this with the default shortcuts |
| --- | --- |
| Open another tab | Click **+** or press `Left Alt+T`. Use the arrow to pick a shell. |
| Split the active pane | Press `Left Alt+D` for a pane on the right or `Left Alt+Shift+D` for a pane below. |
| Find text in the active pane | Press `Left Alt+F`, then use `Enter` and `Shift+Enter` to move through matches. |
| Change the default shell, font, or shortcuts | Press `Left Alt+,` to edit `config.ini`, then restart Still. |

Enable **Add Open Still here to File Explorer** during setup to open a folder from its context menu. On Windows 11, look under **Show more options**.

## Documentation

- [User guide](docs/user-guide.md) covers shortcuts, working directories, launch profiles, and terminal compatibility.
- [Example configuration](config.ini.example) includes profiles for PowerShell 7, Codex CLI, and Claude Code.
- [Build, test, and package](docs/development.md) covers the MSVC toolchain, CTest, package verification, and benchmarks.

Still Terminal is distributed under the [MIT License](LICENSE). See the [third-party notices](THIRD-PARTY-LICENSES.txt) for bundled dependencies.
