# Still Terminal

[English](README.md)

Still Terminal 是支持 Git Bash、命令提示符（CMD）和 Windows PowerShell 的 Windows 原生终端。你可以在同一窗口中通过标签和分屏使用多个会话，并在当前分屏搜索滚动历史。终端仿真由 Ghostty 的 `libghostty-vt` 提供，通过 Windows ConPTY 启动 Shell，使用 Direct2D 和 DirectWrite 渲染。

## 安装与启动

**系统要求**　Windows 10 22H2 或 Windows 11（x64）。使用 Git Bash 需要安装 Git for Windows。

- **安装版**　运行 `Still-Terminal-<版本>-win-x64-setup.exe`，为当前 Windows 用户安装并添加开始菜单快捷方式。
- **便携版**　完整解压 ZIP 后运行 `Still.exe`。请将 `ghostty-vt.dll` 与程序放在同一目录。
- **首次启动**　如果未自动找到 Git Bash，点击 **Locate Git Bash…**，选择 Git for Windows 安装目录中的 `bin\bash.exe`。

### 在指定目录打开

安装时勾选 **Add Open Still here to File Explorer**。在资源管理器中右键单个文件夹或文件夹内的空白处，选择 **Open Still here**。Windows 11 用户可在「显示更多选项」中找到该入口。

也可以在 PowerShell 中进入 `Still.exe` 所在目录，运行以下命令指定工作目录。

```powershell
.\Still.exe --working-directory "C:\Projects\My Project"
```

如果 Shell 通过 OSC 7 报告了本地工作目录，新标签、分屏和窗口会沿用当前会话的目录。其他情况下使用配置中的起始目录。

## 常用操作

点击 **+** 用默认 Shell 新建标签，或点击旁边的下拉箭头为新标签选择 Shell。分屏会沿用当前窗格的 Shell 类型。拖动标签可排序，拖动分隔线可调整分屏大小。在 Vim 等启用鼠标报告的程序里，按住 **Shift** 可选取终端文本。

| 操作 | Mac 风格（默认，使用左 Alt） | Windows 风格 |
| --- | --- | --- |
| 新建标签 / 窗口 | `Alt+T` / `Alt+N` | `Ctrl+Shift+T` / `Ctrl+Shift+N` |
| 为新标签选择 Shell | `Alt+↓` | `Ctrl+Shift+↓` |
| 下一个 / 上一个标签 | `Alt+Shift+]` / `Alt+Shift+[` | `Ctrl+Tab` / `Ctrl+Shift+Tab` |
| 向右 / 向下分屏 | `Alt+D` / `Alt+Shift+D` | `Ctrl+Shift+D` / `Ctrl+Shift+E` |
| 上一个 / 下一个分屏 | `Alt+[` / `Alt+]` | `Ctrl+[` / `Ctrl+]` |
| 关闭当前分屏或标签 | `Alt+W` | `Ctrl+Shift+W` |
| 搜索当前分屏 | `Alt+F` | `Ctrl+Shift+F` |
| 复制 / 粘贴 | `Alt+C` / `Alt+V` | `Ctrl+Shift+C` / `Ctrl+Shift+V` |
| 打开配置 | `Alt+,` | `Ctrl+,` |
| 放大 / 缩小 / 恢复字号 | `Alt+=` / `Alt+-` / `Alt+0` | `Ctrl+加号` / `Ctrl+减号` / `Ctrl+0` |

搜索时，按 `Enter` 向前查找、`Shift+Enter` 反向查找、`Esc` 关闭。用滚轮或 `Shift+Page Up` / `Shift+Page Down` 查看滚动历史。

粘贴多行内容时会先打开编辑窗口。按 `Ctrl+Home` 跳到全文开头，按 `Enter` 插入换行，点击 **Paste into terminal** 发送编辑后的内容，或按 `Esc` 取消。单行文本直接粘贴到终端。

在 Mac 风格下，`Ctrl+C` 等 Ctrl 组合键交给当前 Shell。右 Alt 继续用于终端输入和 AltGr 字符，`Alt+Tab`、`Alt+F4` 等 Windows 系统快捷键照常使用。

## 配置

按 `Alt+,`（Windows 风格下按 `Ctrl+,`）可在记事本中打开 `%LOCALAPPDATA%\Still Terminal\config.ini`。文件缺失时，Still 会从 [`config.ini.example`](config.ini.example) 创建一份带 BOM 的 UTF-16 LE 配置，支持中文路径和字体名。在 `[terminal]` 段设置 Git Bash 路径、起始目录、字体、颜色、内边距和滚动历史大小。`bash` 留空时自动查找。重启 Still Terminal 后生效。

在 `[terminal]` 段设置 `shortcut-style=windows` 可恢复原来的 Windows 键位。设置 `shortcut-style=mac` 可恢复默认的 Mac 风格。

在 `[terminal]` 段设置 `shell=bash`、`shell=cmd` 或 `shell=powershell`，可为启动、新窗口和 **+** 按钮选择默认 Shell。默认使用 Git Bash。`shell=powershell` 启动系统自带的 Windows PowerShell（`powershell.exe`）。

## 构建与测试

安装 Visual Studio 或 Build Tools 的**使用 C++ 的桌面开发**工作负载及 Windows SDK。Visual Studio 2022 需要 CMake 3.24 或更新版本，Visual Studio 2026 需要 CMake 4.2 或更新版本。构建脚本会根据实际安装的工具链选择生成器。运行 Shell 集成测试需要 Git for Windows，打包另需 Inno Setup 6.3 或更新版本。

在仓库根目录打开 PowerShell 并运行以下命令。

```powershell
.\scripts\build.ps1
```

脚本会下载并校验固定版本的 `libghostty-vt`，构建 `build\Release\Still.exe`，并运行 Git Bash 集成、依赖加载和窗口回归测试。加上 `-Package` 可在 `dist/` 生成便携 ZIP、安装程序和 SHA-256 校验文件。运行 `pwsh -File scripts/verify-package.ps1 -Directory dist` 可验证制品。在一次性 Windows 用户配置中添加 `-InstallLifecycle` 可验证安装、重装和卸载，指定 `-PreviousInstaller` 可验证跨版本升级。

如需签名发布，请使用 SignTool 可访问的签名证书，构建时传入 `-Package -RequireSigned -SigningThumbprint <指纹> -SignTool <路径> -TimestampUrl <网址>`。脚本先为应用程序和安装程序签名，再生成制品校验文件。验证命令也支持 `-RequireSigned`。

[`scripts/benchmark.ps1`](scripts/benchmark.ps1) 可以测量启动到首帧呈现及 Git Bash 可执行命令的耗时。

协议、渲染和辅助功能说明见[终端能力清单](TERMINAL-CAPABILITIES.md)。

## 许可证

Still Terminal 采用 [MIT 许可证](LICENSE)。随包分发的 Ghostty 库许可见[第三方许可证](THIRD-PARTY-LICENSES.txt)。
