# Still Terminal

[English](README.md) · [下载](https://github.com/katzzy/Still/releases) · [使用手册](docs/user-guide.zh-CN.md)

**为日常 Shell 和交互式命令行工具打造的原生 Windows 终端。**

在同一个窗口里并排运行 PowerShell、命令提示符和 Git Bash。一边让构建继续跑，一边使用 Codex CLI 或 Claude Code。要找刚才的报错，可以直接搜索当前分屏。粘贴多行命令时，可以先检查和编辑，再发给 Shell。

![Still Terminal 中的 PowerShell 和命令提示符标签页，左右分屏分别显示 Git 状态与 CTest 结果](docs/still-terminal.jpg)

## 为什么用 Still？

- **Windows 原生 GPU 加速渲染。** Still 使用 Direct3D 11 和 Direct2D 渲染界面，由 DirectWrite 绘制文本。硬件初始化失败时会自动切换到 WARP 软件渲染。Still 会缓存字形，在增量更新时只重绘变化的终端行，减少持续输出时的绘制工作。Ghostty VT 负责终端仿真，Microsoft ConPTY 负责连接 Shell 会话。
- **把快捷键留给终端应用。** `tui` 预设会把 Alt 加字母等组合键交给应用处理。Still 也支持 Kitty 键盘协议，可在终端内显示 Kitty 静态图像预览。配置示例提供了 Codex CLI 和 Claude Code 的启动配置。 [配置示例](config.ini.example)
- **在一个窗口里处理多个任务。** 标签页可以拖动排序，也可以向右或向下拆成独立会话。搜索只作用于当前分屏，避免其他会话的输出混进结果。常用命令可以保存为启动配置，分别指定参数、工作目录和环境变量。 [使用手册](docs/user-guide.zh-CN.md)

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

Still Terminal 采用 MIT 许可证开源。 [许可证](LICENSE) · [第三方许可证声明](THIRD-PARTY-LICENSES.txt)
