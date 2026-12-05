# Still Terminal

[English](README.md)

面向 Windows 的原生终端。使用 Ghostty 的终端内核，通过 ConPTY 启动 Git Bash，使用 Direct2D 和 DirectWrite 绘制终端及紧凑的标签栏。

## 开始使用

需要 Windows 10 22H2 或 Windows 11 x64，以及已安装的 Git for Windows。可以运行安装程序为当前用户安装并创建开始菜单快捷方式，也可以解压便携 ZIP 后双击 `Still.exe`。使用便携版时请将 `ghostty-vt.dll` 和 EXE 放在同一目录。若未自动找到 Git Bash，可在窗口内选择 Git 安装目录里的 `bin\bash.exe`。

安装时勾选 **Add Open Still here to File Explorer**，即可右键单个文件夹或文件夹空白处，选择 **Open Still here** 在该目录启动 Git Bash。Windows 11 下入口位于「显示更多选项」。便携 ZIP 保持解压即用。

| 操作 | 快捷键 |
| --- | --- |
| 新标签、新窗口 | Ctrl+Shift+T / Ctrl+Shift+N |
| 切换标签 | Ctrl+Tab / Ctrl+Shift+Tab |
| 左右分屏、上下分屏 | Ctrl+Shift+D / Ctrl+Shift+E |
| 上一个、下一个分屏 | Ctrl+[ / Ctrl+] |
| 关闭当前分屏或标签 | Ctrl+Shift+W |
| 在当前分屏搜索 | Ctrl+Shift+F，Enter 查找，Shift+Enter 反向，Esc 关闭 |
| 复制、粘贴 | Ctrl+Shift+C / Ctrl+Shift+V |
| 查看滚动历史 | 滚轮或 Shift+Page Up / Page Down |
| 放大、缩小、恢复字号 | Ctrl+加号 / Ctrl+减号 / Ctrl+0 |

单个会话时，标题居中，左侧的 `+` 可新建标签。打开多个标签后，可在顶部拖动标签排序。标题区沿用终端背景色。拖动分屏线可调整布局。在 Vim 等启用鼠标报告的程序里，按住 Shift 可选取终端文字。新标签和分屏优先使用当前会话通过 OSC 7 报告的本地目录，其他情况下使用配置目录。

## 配置

将 `config.ini.example` 复制到 `%LOCALAPPDATA%\Still Terminal\config.ini`，按需编辑。配置在重新启动后生效。含中文路径或字体名时将文件保存为 UTF-16 LE BOM。

## 构建

安装 Visual Studio 2022 Build Tools 的 C++ 桌面开发工作负载、Windows SDK 和 CMake。打包另需 Inno Setup 6.3 或更新版本。以 PowerShell 在项目目录运行以下命令，下载并校验固定版本的终端库，构建、运行 Git Bash 集成测试，并在 `dist/` 生成便携 ZIP、安装程序和 SHA-256 校验文件。

```powershell
.\scripts\build.ps1 -Package
```

`scripts\benchmark.ps1` 记录进程启动至首帧和 Bash 可执行命令的耗时。

## 开源协议

Still Terminal 采用 [MIT 协议](LICENSE)。便携包附有 [Ghostty 库的许可证](THIRD-PARTY-LICENSES.txt)。
