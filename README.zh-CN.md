# Still Terminal

[English](README.md) · [下载](https://github.com/katzzy/Still/releases) · [使用手册](docs/user-guide.zh-CN.md)

Still 是原生 Windows 终端，支持 PowerShell、命令提示符、Git Bash，以及 Codex CLI、Claude Code 等交互式工具。可以使用标签页和分屏，在同一个窗口中运行多个会话。

Still Terminal 自身的代码主要由 AI 生成。

![Still Terminal 左侧窗格运行 Codex CLI，右上窗格编译 Release 版，右下窗格在 PowerShell 中运行 Git 命令](docs/still-terminal.jpg)

## 安装

支持 **Windows 10 22H2（x64）和 Windows 11（x64、ARM64）**。在 [GitHub Releases](https://github.com/katzzy/Still/releases) 选择安装版或便携版。

| 软件包 | 启动方式 |
| --- | --- |
| 安装版（`*-setup.exe`） | 运行安装程序，再从开始菜单打开 **Still Terminal**。安装时可选择将 **Open Still here** 加入资源管理器右键菜单。 |
| 便携版（`*-win-x64.zip` 或 `*-win-arm64.zip`） | 完整解压 ZIP，再运行解压目录中的 `Still.exe`。 |

内置默认 Shell 是 Windows PowerShell。点击 **+** 旁的箭头可以切换 Shell 或选择启动配置。使用 Git Bash 需要先安装 Git for Windows。如果菜单里没有 Git Bash，选择 **Add Git Bash…**，再指定它的 `bin\bash.exe`。

[安装选项](docs/user-guide.zh-CN.md#在安装时选择偏好) · [版本与更新](docs/user-guide.zh-CN.md#更新)

## 快速上手

| 操作 | 默认快捷键 |
| --- | --- |
| 新建标签页 | `左 Alt+T` |
| 向右或向下分屏 | `左 Alt+D` / `左 Alt+Shift+D` |
| 搜索当前分屏 | `左 Alt+F` |
| 打开设置 | `左 Alt+,` |

在设置窗口可以修改默认 Shell、字体、颜色、启动配置和快捷键。也可以直接编辑 `config.ini`，Still 会在保存后自动重载。 [配置说明](docs/user-guide.zh-CN.md#配置文件)

## 常用功能

- 搜索当前分屏的历史输出，在支持的 Shell 中跳转到上一处或下一处提示符，粘贴多行文本前先编辑确认。 [会话与目录](docs/user-guide.zh-CN.md#会话与目录) · [搜索、复制和粘贴](docs/user-guide.zh-CN.md#搜索复制和粘贴)
- 将命令、参数、工作目录和环境变量保存为启动配置。需要使用应用自己的快捷键时，可选用 `tui` 预设。 [终端应用](docs/user-guide.zh-CN.md#终端应用) · [配置示例](config.ini.example)
- 支持 Kitty 键盘输入，并可显示通过 Kitty、Sixel 和 iTerm2 发送的图像。 [终端兼容性](docs/user-guide.zh-CN.md#终端兼容性)

Still 使用 GPU 加速，硬件渲染不可用时切换到 WARP 软件渲染。性能报告收录了启动、渲染、输入到显示延迟和连续输出的实测结果。 [性能报告](https://github.com/katzzy/Still/blob/HEAD/docs/performance.zh-CN.md)

## 从源码构建与参与贡献

在 Windows x64 上安装带有 **使用 C++ 的桌面开发** 工作负载的 Visual Studio 和 CMake，然后在仓库根目录用 PowerShell 执行以下命令。构建脚本会校验锁定版本的运行时依赖、编译 `Still.exe` 并运行 CTest。

```powershell
.\scripts\build.ps1
.\build\Release\Still.exe
```

在 Windows 11 ARM64 上，安装 MSVC ARM64 工具后执行 `.\scripts\build.ps1 -Architecture arm64`，然后运行 `.\build\arm64\Release\Still.exe`。

开发指南介绍构建环境、测试、打包和发布。提交问题时，请附上 Still 和 Windows 版本、涉及的 Shell 或应用，以及复现步骤。 [开发指南（英文）](https://github.com/katzzy/Still/blob/HEAD/docs/development.md) · [排查问题](docs/user-guide.zh-CN.md#排查问题)

Still Terminal 采用 MIT 许可证开源。发行包中的 `THIRD-PARTY-LICENSES.txt` 收录了第三方许可证声明。 [许可证](LICENSE) · [第三方许可证声明模板](https://github.com/katzzy/Still/blob/HEAD/THIRD-PARTY-LICENSES.txt.in)
