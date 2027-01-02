# Still Terminal

[English](README.md) · [下载](https://github.com/katzzy/Still/releases) · [使用手册](docs/user-guide.zh-CN.md) · [排查问题](docs/user-guide.zh-CN.md#排查问题)

Still 是原生 Windows 终端。你可以用不同标签页运行 PowerShell、命令提示符和 Git Bash，也可以把一个标签页分成几个窗格，一边使用 Codex CLI 或 Claude Code，一边查看构建结果和日志。

![左侧运行 Codex CLI，右上编译 Release 版，右下查看 Git 输出](docs/still-terminal.jpg)

## 安装

在 [GitHub Releases](https://github.com/katzzy/Still/releases) 选择适合电脑的版本。Still 需要 Windows 11 24H2（内部版本 26100）或更高版本。Intel 或 AMD 处理器请选择 **x64**，Arm 处理器请选择 **ARM64**。

| 发行包 | 启动方式 |
| --- | --- |
| 安装版（`*-setup.exe`） | 运行安装程序，从开始菜单打开 **Still Terminal**。安装时可在资源管理器右键菜单中添加 **Open Still here**。 |
| 便携版（`*-win-x64.zip` 或 `*-win-arm64.zip`） | 解压整个压缩包，在解压目录中运行 `Still.exe`。 |

同一 Windows 账户下，两个版本共用 `%LOCALAPPDATA%\Still\config.toml`。全新安装时，安装程序会优先选择检测到的 PowerShell 7。没有保存过偏好时，Still 默认使用 Windows PowerShell。[安装偏好](docs/user-guide.zh-CN.md#在安装时选择偏好) · [更新](docs/user-guide.zh-CN.md#更新)

**从 INI 升级** — Still 默认使用新配置。需要沿用旧设置时，在 **Settings → Advanced → Import legacy INI…** 中选择原文件，查看变更预览后再确认导入。[迁移说明](docs/user-guide.zh-CN.md#配置文件)

## 试试分屏

1. 点击 **+** 旁的箭头选择 Shell。菜单也会列出检测到的 Windows 版 Codex CLI 和 Claude Code。
2. 按 **左 Alt+D** 向右分屏。选中右侧窗格，按 **左 Alt+Shift+D** 向下分屏。拖动分隔线调整大小。
3. 在一个窗格里运行构建命令，按 **左 Alt+F** 搜索该窗格的输出，按 **Esc** 回到 Shell。

以上按键使用默认预设。可从同一菜单打开 **Settings**，或按 **左 Alt+,** 修改快捷键预设、字体和主题。

| 想做什么 | 从这里开始 |
| --- | --- |
| 在指定目录启动项目 | [启动配置](docs/user-guide.zh-CN.md#启动配置) · [配置示例](config.toml.example) |
| 把快捷键留给终端应用 | [快捷键预设](docs/user-guide.zh-CN.md#快捷键) |
| 保存输出，稍后查看 | [导出文本](docs/user-guide.zh-CN.md#搜索复制和粘贴) · [终端快照](docs/user-guide.zh-CN.md#终端快照) |
| 附加截图或打开内联图片 | [终端应用](docs/user-guide.zh-CN.md#终端应用) |

## 参与开发

[开发指南](https://github.com/katzzy/Still/blob/main/docs/development.md)介绍构建、测试和性能测量。[源码导览](https://github.com/katzzy/Still/blob/main/docs/ownership.md)说明各模块的职责，[发布指南](https://github.com/katzzy/Still/blob/main/docs/releases.md)介绍打包和发布流程。以上开发文档均为英文。

Still Terminal 自身的代码主要由 AI 生成，采用 [MIT 许可证](LICENSE)。发行包在 `THIRD-PARTY-LICENSES.txt` 中列出第三方许可声明。
