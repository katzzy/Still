# Still Terminal 使用手册

[English](user-guide.md) · [项目首页](../README.zh-CN.md)

## 标签页、分屏和工作目录

点击 **+** 启动默认会话，点击旁边的箭头选择 Shell 或启动配置。拖动标签页可以排序。拆分时，Still 会使用当前分屏的 Shell 或启动配置打开一个独立会话。拖动分隔线可以调整各分屏的大小。

如需指定首个会话的工作目录，可以从文件资源管理器的右键菜单选择 **Open Still here**，也可以在 `Still.exe` 所在目录运行以下命令。

```powershell
.\Still.exe --working-directory "C:\Projects\My Project"
.\Still.exe --shell cmd --working-directory "C:\Projects\My Project"
.\Still.exe --profile "Build Tools"
.\Still.exe --help
```

`--shell` 支持 `bash`、`cmd`、`powershell` 和 `pwsh`。也可以用 `--profile` 指定 `config.ini` 中的启动配置名称。两项只能选其一，且仅作用于首个标签页。起始目录按 `--working-directory`、启动配置目录、通用后备目录的顺序选择。

Shell 可通过 OSC 7 向 Still 报告当前本地目录。普通新标签页、分屏和窗口会优先使用这个目录。通过启动配置新建标签页时，如果该配置指定了 `directory`，则使用该目录。拆分使用启动配置的会话时，还可以沿用该会话的原始起始目录。`[terminal]` 下的 `directory` 是通用后备目录。

## 搜索、选择和粘贴

- **搜索**仅作用于当前分屏。按 `Enter` 跳到下一个匹配项，按 `Shift+Enter` 跳到上一个匹配项，按 `Esc` 关闭搜索。
- **选择和滚动**可使用鼠标。如果 Vim 等程序捕获了鼠标，按住 `Shift` 再拖动鼠标选择文本，或滚动滚轮查看终端历史。
- **打开网页链接**时，按住 `左 Alt`（`mac`）、`Ctrl`（`windows`）或 `Ctrl+Shift`（`tui`），再用鼠标左键点击。终端中显示的 `http://`、`https://` 网址和指向网页的 OSC 8 超链接都会在默认浏览器中打开。
- **多行粘贴**会先打开编辑框。按 `Enter` 添加换行，点击 **Paste into terminal** 发送编辑后的文本，按 `Esc` 取消。单行文本会直接发送给会话。

## 快捷键

在 `[terminal]` 中用 `shortcut-style` 选择预设。默认的 `mac` 预设使用左 Alt 键，并将 `Ctrl+C` 等组合键交给 Shell。`tui` 预设将 Alt 字母组合键、`Ctrl+Tab` 和 `Shift+PageUp/PageDown` 交给终端应用。

| 操作与配置键 | `mac` | `windows` | `tui` |
| --- | --- | --- | --- |
| 新建标签页 `new-tab` | Alt+T | Ctrl+Shift+T | Ctrl+Shift+T |
| 选择 Shell `shell-menu` | Alt+↓ | Ctrl+Shift+↓ | Ctrl+Shift+↓ |
| 新建窗口 `new-window` | Alt+N | Ctrl+Shift+N | Ctrl+Shift+N |
| 前后切换标签页 `previous-tab` / `next-tab` | Alt+Shift+[ / Alt+Shift+] | Ctrl+Shift+Tab / Ctrl+Tab | Ctrl+Shift+PageUp / Ctrl+Shift+PageDown |
| 向右或向下分屏 `split-right` / `split-down` | Alt+D / Alt+Shift+D | Ctrl+Shift+D / Ctrl+Shift+E | Ctrl+Shift+D / Ctrl+Shift+E |
| 前后切换分屏 `previous-pane` / `next-pane` | Alt+[ / Alt+] | Ctrl+[ / Ctrl+] | Ctrl+Shift+[ / Ctrl+Shift+] |
| 关闭当前分屏或标签页 `close` | Alt+W | Ctrl+Shift+W | Ctrl+Shift+W |
| 搜索 `search` | Alt+F | Ctrl+Shift+F | Ctrl+Shift+F |
| 复制或粘贴 `copy` / `paste` | Alt+C / Alt+V | Ctrl+Shift+C / Ctrl+Shift+V | Ctrl+Shift+C / Ctrl+Shift+V |
| 向上或向下滚动 `scroll-up` / `scroll-down` | Shift+PageUp / Shift+PageDown | Shift+PageUp / Shift+PageDown | 鼠标滚轮 |
| 打开配置 `open-config` | Alt+, | Ctrl+, | Ctrl+, |
| 放大、缩小或重置 `zoom-in` / `zoom-out` / `reset-zoom` | Alt+= / Alt+- / Alt+0 | Ctrl+= / Ctrl+- / Ctrl+0 | Ctrl+= / Ctrl+- / Ctrl+0 |

在 `[shortcuts]` 中使用表中的配置键覆盖预设。可以用 `Ctrl`、`Shift` 或 `Alt` 搭配字母、数字或 `PageUp` 等按键，也可以单独使用 `F1` 到 `F24`。将绑定设为 `none` 可禁用对应快捷键。

```ini
[shortcuts]
search=Ctrl+Shift+F
paste=none
```

## 配置文件

安装器的 **Default shell** 页面会列出本机检测到的 Shell。全新安装时预选 Windows PowerShell，升级时预选 **Keep my current default**，保留当前设置。在此页面选定 Shell 后，它会取代原先设为默认项的自定义启动配置。

按当前预设的 `左 Alt+,` 或 `Ctrl+,`，可在记事本中打开 `%LOCALAPPDATA%\Still Terminal\config.ini`。首次打开时，Still 会用内置默认值生成文件。编辑中文路径或字体名时，请保留 UTF-16 LE 编码。保存后重启 Still 生效。同一 Windows 用户的安装版和便携版共用该文件。

| `[terminal]` 配置项 | 默认值 | 取值或用途 |
| --- | --- | --- |
| `shell` | `powershell` | `bash`（Git Bash）、`cmd`（命令提示符）、`powershell`（Windows PowerShell）或 `pwsh`（PowerShell 7）。如果选中的 Git Bash 或 PowerShell 7 不可用，Still 会打开 Windows PowerShell。 |
| `bash` | 空 | Git for Windows 的 `bin\bash.exe` 路径。留空时自动查找。 |
| `directory` | `%USERPROFILE%` | 后备起始目录 |
| `font` | `Consolas` | 本机已安装、各字形样式格宽一致的等宽字体族。指定的字体不可用或不兼容时，依次回退到 Consolas、Courier New。 |
| `font-size` | `12` | 整数磅值，配置和缩放范围均为 8–36 |
| `padding` | `12` | 终端网格四周的留白，96 DPI 下范围 0–40 |
| `background` / `foreground` | `#15171b` / `#e2e4e9` | 十六进制 RGB 颜色 |
| `scrollback-mib` | `16` | 每个会话的历史缓冲区预算，范围 1–128 MiB |
| `shortcut-style` | `mac` | `mac`、`windows` 或 `tui` |
| `bell` | `on` | 设为 `off` 可关闭后台标签页的提示标记。 |
| `scroll-on-input` | `on` | 设为 `off` 可在输入时保留当前历史浏览位置。 |
| `input-mode` | `native` | 设为 `vt` 使用标准 VT 兼容路径，也可在启动配置中单独设置。 |
| `default-profile` | 空 | 默认使用的启动配置名称 |
| `kitty-image-previews` | `on` | 为新会话设置 `KITTY_WINDOW_ID=0`，供 Codex CLI 等应用识别 Kitty 图像能力。启动配置可以覆盖该变量。 |

可参照[配置示例](../config.ini.example)修改。

### 启动配置

定义 `[profile:名称]` 后，可以从 **+** 旁边的菜单启动它。在 `[terminal]` 下设定 `default-profile=名称`，可用于默认启动和 **+** 按钮。拆分或重启失败的会话会沿用原来的启动配置。

```ini
[profile:PowerShell 7 (custom)]
executable=pwsh.exe
arguments=-NoLogo
directory=%USERPROFILE%

[environment:PowerShell 7 (custom)]
EDITOR=notepad.exe
```

`executable` 可填写绝对路径或 `PATH` 上的可执行文件名。`arguments` 使用 Windows 命令行的引号规则。如需启动批处理文件，把 `executable` 设为 `cmd.exe`，再通过 `arguments` 指定批处理文件。`[environment:名称]` 为该配置的子进程设置环境变量。

### 终端应用

如果需要使用 Codex CLI、Claude Code 等应用自身的快捷键，可选用 `tui` 预设。若应用以 Ctrl+J 插入换行，可在启动配置中设置 `shift-enter=ctrl-j`。

在 Windows 原生 Codex CLI 中附加截图时，先将截图复制到系统剪贴板，再按 `Ctrl+Alt+V`。剪贴板里只有图片时，Still 的粘贴快捷键也会把图片粘贴请求交给应用。默认 `mac` 预设用 `Alt+V`，`windows` 和 `tui` 预设用 `Ctrl+Shift+V`。

对于受信任的启动配置，可设置 `clipboard-write=on`，允许焦点分屏通过 OSC 52 写入剪贴板文本，或设置 `clipboard-read=on` 允许读取文本。两项默认关闭。读取权限也适用于经该配置连接的远程程序。

客户端协商 Kitty 键盘协议时，Still 会使用该协议。在 `input-mode=vt` 下，Shift+Tab 和 Esc 使用标准 VT 序列。未配置映射的 Shift/Ctrl+Enter 会被忽略，避免按普通 Enter 提交命令。

终端应用启用鼠标报告时，`tui` 预设会将 `Ctrl+滚轮` 交给应用。使用 `Shift+滚轮` 可滚动终端历史。应用占用备用屏幕时，请使用应用自己的历史浏览操作。

## 终端兼容性

Still 使用 Ghostty VT 进行终端仿真，随包附带的 Microsoft ConPTY 和 OpenConsole 处理 Shell 输入输出，DirectWrite 负责绘制文本。会话会收到 `TERM=xterm-256color`、`COLORTERM=truecolor` 和 `TERM_PROGRAM=Still`。

| 范围 | 行为 |
| --- | --- |
| 文本与颜色 | 支持 256 色、RGB 真彩、反色、闪烁和可单独设色的下划线样式。默认启用字素簇，DirectWrite 使用系统字体回退。 |
| 输出 | 支持备用屏幕、滚动历史和同步输出。如果应用未结束同步更新，Still 会在约一秒后显示待提交的输出。 |
| 键盘与鼠标 | 支持应用光标和数字键盘模式、焦点报告、纵向及横向滚轮报告。协商了 Kitty 键盘模式的应用可收到不同的修饰键序列。 |
| 剪贴板 | 复制终端选区时同时提供 HTML 富文本和 Unicode 纯文本。括号粘贴依赖 ConPTY 转发标记。启用对应选项后，焦点分屏可通过 OSC 52 读写 Unicode 文本。 |
| Kitty 图像 | 支持直接传输 PNG、RGB 和 RGBA，以及分块、放置、分层和删除。首版支持范围为直接传输的静态图像。 |
| 辅助功能 | Windows UI Automation 提供标签页导航、分屏结构和会话恢复操作。搜索和多行粘贴编辑使用原生 Windows 控件。 |

### 在终端内显示图片

应用可以通过 Kitty Graphics Protocol 在 Still 窗格里绘制图片。使用 Still.exe 内置的 `--show-image` 命令可以显示本地 PNG。在 PowerShell 中用 `-Wait` 等待命令完成，提示符就会出现在预览下方。

```powershell
$still = "$env:LOCALAPPDATA\Programs\Still Terminal\Still.exe"
Start-Process -FilePath $still -NoNewWindow -Wait -ArgumentList '--show-image ".\example.png" --columns 40'
```

使用便携版时，把 `$still` 改为解压后的 `Still.exe` 路径。`--columns` 设置最大列数。Still 会让预览适应窗格，并在传输前缩小大图。

## 常见问题

- **复制诊断。** Mac 预设用 `左 Alt+Shift+F12`，Windows 和 TUI 预设用 `Ctrl+Shift+F12`。摘要包含应用版本、依赖版本和近期错误码。应用启动失败时，可以重定向 `Still.exe --dependency-report` 的标准输出查看依赖检查结果。
- **菜单里没有 Git Bash。** 点击 **Add Git Bash…**，或填写 `[terminal]` 下的 `bash`。请选择 Git for Windows 的 `bin\bash.exe`。
- **启动时提示缺少或无法加载依赖。** 重新解压或安装完整软件包，让同一版本的 `ghostty-vt.dll`、`conpty.dll` 和 `OpenConsole.exe` 与 `Still.exe` 位于同一目录。
- **会话在其他文件夹启动。** 检查启动配置的 `directory`、Shell 的启动脚本，以及前一会话是否通过 OSC 7 报告了本地目录。
