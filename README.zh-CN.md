# Still Terminal

[English](README.md) · [下载](https://github.com/katzzy/Still/releases) · [使用手册](docs/user-guide.zh-CN.md)

**为日常 Shell 和交互式命令行工具打造的原生 Windows 终端。**

打开 Shell，把构建放在旁边继续跑，需要时随手翻回刚才的输出。Still 用紧凑的 Windows 界面，把 PowerShell、命令提示符、Git Bash 和 Codex CLI、Claude Code 等工具放在同一个窗口里。

![Still Terminal 中的 PowerShell 和命令提示符标签页，左右分屏分别显示 Git 状态与 CTest 结果](docs/still-terminal.jpg)

## 为什么用 Still？

- **启动快，持续输出时也保持响应。** Still 在后台启动 Shell 会话，并通过 GPU 加速、字形缓存和按行增量重绘减少绘制开销。硬件初始化失败时，自动切换到 WARP 软件渲染。 [启动和渲染性能测量](https://github.com/katzzy/Still/blob/HEAD/docs/development.md#measure-startup-and-rendering)
- **关掉会话，后台收尾。** 关闭分屏、标签页或窗口后，Still 会在后台清理对应会话的进程树。最后一个窗口关闭后，即使清理卡住，也有超时机制让 Still 退出。 [关闭会话](docs/user-guide.zh-CN.md#关闭会话)
- **快速找回刚才的命令和输出。** 同时查看多个独立分屏，按分屏搜索历史，在支持的 Shell 中跳转到上一处或下一处提示符。新会话可以沿用当前目录，多行粘贴可以先编辑再发送。 [使用手册](docs/user-guide.zh-CN.md)
- **常用工具，一次配置。** 启动配置可以保存命令、参数、工作目录和环境变量。`tui` 预设把常用组合键交给应用，Kitty 协议提供扩展键盘输入和终端内的静态图像预览。 [Codex CLI 和 Claude Code 配置示例](config.ini.example)

## 安装

支持 **Windows 10 22H2 和 Windows 11（x64）**。在 [GitHub Releases](https://github.com/katzzy/Still/releases) 选择安装版或便携版。

| 软件包 | 启动方式 |
| --- | --- |
| 安装版（`*-setup.exe`） | 运行安装程序，再从开始菜单打开 **Still Terminal**。安装时可选择将 **Open Still here** 加入资源管理器右键菜单。 |
| 便携版（`*-win-x64.zip`） | 完整解压 ZIP，再运行解压目录中的 `Still.exe`。 |

内置默认 Shell 是 Windows PowerShell。点击 **+** 旁的箭头可以切换 Shell 或选择启动配置。使用 Git Bash 需要先安装 Git for Windows。如果菜单里没有 Git Bash，选择 **Add Git Bash…**，再指定它的 `bin\bash.exe`。

## 快速上手

| 操作 | 默认快捷键 |
| --- | --- |
| 新建标签页 | `左 Alt+T` |
| 向右或向下分屏 | `左 Alt+D` / `左 Alt+Shift+D` |
| 搜索当前分屏 | `左 Alt+F` |
| 打开 `config.ini` | `左 Alt+,` |

在 `config.ini` 中可以设置默认 Shell、字体、颜色和启动配置，也可以切换到 Windows 风格或 TUI 优先的快捷键预设，或者单独修改某个按键。保存后重启生效。 [配置说明](docs/user-guide.zh-CN.md#配置文件)

## 从源码构建与参与贡献

在 Windows x64 上安装带有 **使用 C++ 的桌面开发** 工作负载的 Visual Studio 和 CMake，然后在仓库根目录用 PowerShell 执行以下命令。构建脚本会校验锁定版本的运行时依赖、编译 `Still.exe` 并运行 CTest。

```powershell
.\scripts\build.ps1
.\build\Release\Still.exe
```

提交问题时，欢迎附上 Windows 版本、遇到问题的 Shell 或应用，以及复现步骤。构建环境、回归测试、打包和性能测量方法见[开发指南（英文）](https://github.com/katzzy/Still/blob/HEAD/docs/development.md)。

Still Terminal 采用 MIT 许可证开源。发行包中的 `THIRD-PARTY-LICENSES.txt` 收录了第三方许可证声明。 [许可证](LICENSE) · [第三方许可证声明模板](https://github.com/katzzy/Still/blob/HEAD/THIRD-PARTY-LICENSES.txt.in)
