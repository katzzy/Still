# Still Terminal

[English](README.md)

Still Terminal 是一款原生 Windows 终端，可运行 Git Bash、命令提示符和 Windows PowerShell。你可以用标签页和分屏同时处理多个会话，搜索当前分屏的输出，并在发送多行文本前先检查和编辑。

![Still Terminal 中的命令提示符正在显示一个示例项目目录树](docs/still-terminal.jpg)

## 安装

Still Terminal 支持 **Windows 10 22H2 和 Windows 11（x64）**。使用 Git Bash 需要安装 Git for Windows。

在 [GitHub Releases](https://github.com/katzzy/Still/releases) 选择安装包或便携版。

| 软件包 | 启动方式 |
| --- | --- |
| `Still-Terminal-<版本>-win-x64-setup.exe` | 为当前 Windows 用户运行安装程序，然后从开始菜单打开 **Still Terminal**。 |
| `Still-Terminal-<版本>-win-x64.zip` | 完整解压 ZIP，再运行解压目录中的 `Still.exe`。 |

全新安装默认打开 Windows PowerShell。点击 **+** 旁的箭头可以打开命令提示符，检测到 Git Bash 后也会显示相应选项。如果 Still 没找到已安装的 Git for Windows，可以点 **Add Git Bash…**，手动选择安装目录中的 `bin\bash.exe`。

## 快速上手

| 操作 | 默认快捷方式 |
| --- | --- |
| 新建标签页 | 点击 **+** 或按 `左 Alt+T`。点击旁边的箭头可选择 Shell。 |
| 拆分当前分屏 | 按 `左 Alt+D` 在右侧打开分屏，按 `左 Alt+Shift+D` 在下方打开分屏。 |
| 搜索当前分屏 | 按 `左 Alt+F`，再用 `Enter` 和 `Shift+Enter` 切换匹配结果。 |
| 更换默认 Shell、字体或快捷键 | 按 `左 Alt+,` 编辑 `config.ini`，保存后重启 Still。 |

安装时启用 **Add Open Still here to File Explorer**，即可通过右键菜单在指定文件夹中打开终端。在 Windows 11 中，可在 **显示更多选项** 下找到该菜单项。

## 文档

- [使用手册](docs/user-guide.zh-CN.md)涵盖快捷键、工作目录、启动配置和终端兼容性。
- [配置示例](config.ini.example)包含 PowerShell 7、Codex CLI 和 Claude Code 的启动配置。
- [构建、测试与打包](https://github.com/katzzy/Still/blob/HEAD/docs/development.md)（英文）包含 MSVC 工具链、CTest、软件包校验和性能测量说明。

Still Terminal 采用 [MIT 许可证](LICENSE)。随附依赖的许可证信息见[第三方声明](THIRD-PARTY-LICENSES.txt)。
