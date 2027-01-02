# Still Terminal 使用手册

Still 支持 x64 和 ARM64，需要 Windows 11 24H2（内部版本 26100）或更高版本。

[English](user-guide.md) · [项目首页](../README.zh-CN.md)

| 任务 | 相关章节 |
| --- | --- |
| 开始使用 | [安装偏好](#在安装时选择偏好) · [会话与目录](#会话与目录) · [命令行启动](#从命令行启动) |
| 处理输出 | [搜索与复制](#搜索复制和粘贴) · [检查粘贴内容](#检查粘贴内容) · [终端快照](#终端快照) |
| 运行交互式工具 | [终端应用](#终端应用) · [图片和视频](#显示内联图像和视频) · [剪贴板权限](#终端程序的剪贴板权限) |
| 自定义 Still | [配置文件](#配置文件) · [启动配置](#启动配置) · [快捷键](#快捷键) |
| 获取帮助 | [更新](#更新) · [终端兼容性](#终端兼容性) · [排查问题](#排查问题) |

## 在安装时选择偏好

安装版会创建开始菜单快捷方式。可在 **Installation options** 中添加桌面快捷方式和资源管理器菜单项 **Open Still here**。

| **Terminal preferences** | 设置方式 |
| --- | --- |
| 首次安装 | 检测到 PowerShell 7 时优先选择它，否则使用 Windows PowerShell。默认使用 Still 快捷键预设、12 pt 字号和用户主目录。 |
| 已有配置，包括便携版配置 | 每项默认选中 **Keep current setting**。手动选择 Shell 会替换默认启动配置。 |
| 静默安装 | 首次安装沿用上述 Shell 选择规则，已有偏好会保留。 |

自定义按键优先于快捷键预设。命令行或资源管理器指定的目录优先于配置中的启动目录。

[在 GitHub 查看安装界面](https://github.com/katzzy/Still/blob/main/docs/installer-preferences.jpg)

## 会话与目录

### 用标签页和分屏安排任务

- 点击 **+** 打开默认会话，点击旁边的箭头选择其他 Shell 或启动配置。拖动标签页可调整顺序。
- 默认快捷键 **左 Alt+D** 向右分屏，**左 Alt+Shift+D** 向下分屏。新分屏沿用当前分屏的 Shell 或启动配置，运行独立会话。拖动分隔线可调整大小。
- 启用 **Open Still here** 后，可右键单击文件夹或文件夹内的空白处。安装程序成功注册资源管理器扩展后，命令可直接显示在右键菜单中。经典菜单命令位于 **显示更多选项**。
- 右键单击任务栏中的安装版 Still，可用默认启动配置或可用的内置 Shell 打开新窗口。跳转列表不显示最近目录和自定义配置名称。便携版不会修改安装版的跳转列表。
- 在命令面板选择 **Move Tab to New Window** 或 **Move Tab to Another Window**，即可将标签页和正在运行的分屏一起移到新窗口或同一 Still 进程中的另一个窗口。移动前请完成待处理的文件操作。

[在 GitHub 查看启动菜单截图](https://github.com/katzzy/Still/blob/main/docs/launch-menu.png)

### 从命令行启动

在 `Still.exe` 所在目录运行下列命令。第三条命令使用[启动配置](#启动配置)中的 **PowerShell 7 (custom)** 示例。

```powershell
.\Still.exe --working-directory "C:\Projects\My Project"
.\Still.exe --shell cmd --working-directory "C:\Projects\My Project"
.\Still.exe --profile "PowerShell 7 (custom)"
.\Still.exe --size 160,44 --shell pwsh
.\Still.exe --help
```

用 `--shell` 或 `--profile` 指定首个标签页的启动方式，两项只能选其一。内置 Shell 名称为 `bash`、`cmd`、`powershell` 和 `pwsh`。

Still 会记住关闭时的普通窗口尺寸。若关闭时窗口处于最大化或最小化状态，下次使用还原后的尺寸。用 `--size 列数,行数` 可指定本次启动的字符网格。实际尺寸受最小窗口尺寸和显示器可用区域限制。关闭以 `--size` 启动的窗口时，原有尺寸记录会保留。

首个会话优先使用命令行指定的目录，其次是启动配置的 `directory`，最后是 `[terminal]` 中的后备目录。Shell 通过 OSC 7 报告当前本地目录后，普通新标签页、分屏和窗口可以沿用该目录。通过启动配置新建标签页时，如果配置指定了目录，则使用该目录。拆分使用启动配置的会话时，还可沿用会话原来的起始目录。

### Shell 集成

Still 会为内置的 Git Bash、Windows PowerShell 和 PowerShell 7 会话启用 Shell 集成。这些 Shell 会报告当前本地目录，并在历史记录中标记提示符。按 **Ctrl+Alt+PageUp** 或 **Ctrl+Alt+PageDown** 可以跳到上一处或下一处提示符。提示符使用闪烁竖线，命令运行时，终端应用可以设置自己的光标样式。

在 `[terminal]` 中设置 `shell-integration = false` 可以关闭自动加载。设置 `shell-integration-cursor = false` 可以保留提示符标记和目录上报，同时沿用 Shell 原有的光标。自定义启动配置可以在自己的 Shell 启动脚本中，用 `source` 加载 Still 安装目录中的 `still-integration.bash`，或用 PowerShell 的点号语法加载 `still-integration.ps1`。

在 PowerShell 7 中使用 PSReadLine 2.2 或更高版本时，按 **F7** 搜索历史命令。输入文字筛选，按 **↑/↓** 选择，按 **Enter** 填入并继续编辑，按 **Esc** 取消。在行尾按 **→** 接受整条内联预测，按 **Ctrl+→** 接受一个词。括号和引号会自动配对，退格可删除空配对，Esc 可清空输入。这些编辑增强跳过 Vi 模式并保留自定义按键。

F7 会打开支持鼠标操作的原生搜索菜单。历史来自当前 PSReadLine 会话，Still 不另存历史文件。原生菜单不可用时，会切换到终端内的键盘列表。

右击带有命令标记的输出，可选择 **Copy Command** 复制命令，或在 Shell 提示符下选择 **Insert Command** 填入命令。多行输入会先进入粘贴审阅。**Open Current Directory** 在资源管理器打开当前目录。**Recent Directories** 在新标签页打开所选目录，每个窗口只在内存中保留最近 12 个目录。耗时至少两秒的命令结束后，悬停在标签页上可查看运行秒数。

在已启用集成的 PowerShell 7 中，直接输入 `src` 等子目录名即可进入，同名命令优先。输入 `..` 返回上一级，`...` 返回上两级。路径包含空格时请用 `cd`。安装 zoxide 后，可开启 `pwsh-zoxide` 并新建会话，用 `z 项目名` 跳转到访问过的目录。已有的 `z` 命令优先。

命令运行时，标签页左侧显示三角形，成功后显示对勾，失败后显示叉号。后台命令完成通知不包含命令内容。

安装版使用 Windows 系统通知显示后台消息。未收到提醒时，请检查 Windows 的 **设置 → 系统 → 通知**。在 `[terminal]` 下设置 `long-command-notifications = false` 可关闭长命令自动完成提醒，程序仍可通过 OSC 消息请求关注。便携版使用通知区域。

### 关闭会话

默认情况下，如果要关闭的活跃会话未处于可识别的 Shell 提示符，或没有提示符标记，Still 会先弹出确认。可通过 [`confirm-close-surface`](#终端设置) 调整此行为。

关闭分屏、标签页或窗口时，对应的 Shell 及它在会话中启动的进程也会停止。Still 在后台清理这些进程，其他会话可以继续使用。如果最后一个窗口关闭时清理卡住，Still 会在等待五秒后退出。

### 命令进度

程序可以发送 `OSC 9;4`，在所属标签页下沿显示进度。Windows 任务栏同步当前标签页的进度。多个分屏同时上报时，按错误、暂停、确定进度、不确定进度的顺序显示，同级优先显示焦点分屏。收到 `OSC 9;4;0` 或终端会话退出时清除进度。

自动标题跟随焦点分屏。悬停可查看目录、启动配置和状态。图标显示 Shell 集成报告的命令活动和失败，以及 OSC 7501 程序状态。多个分屏同时报告时优先显示错误和等待输入的请求，同级优先显示焦点分屏。

## 搜索、复制和粘贴

- **浏览终端历史。** 有可滚动历史的分屏会显示滚动条。拖动滑块可定位到历史输出，点击轨道可翻一屏，拖到底部即可返回实时输出。
- **找回之前的输出。** 使用默认预设时，在当前分屏按 **左 Alt+F** 打开搜索。按 **Enter** 跳到下一个结果，按 **Shift+Enter** 跳到上一个，按 **Esc** 关闭搜索。
- **选择并复制输出。** 用鼠标拖选文字，再按复制快捷键。Still 会同时提供 Unicode 纯文本和 HTML 富文本。如果 Vim 等应用捕获了鼠标，按住 **Shift** 再拖动可选中文字，按住 **Shift** 滚轮可浏览终端历史。
- **选择和导出。** 三击可选中整行，按住 **Alt** 拖动可建立矩形选区。终端右键菜单提供 **Select All**。如果 Shell 提供了命令标记，可在某条命令的输出上右击，选择 **Copy This Command's Output**。**Save Screen**、**Save Selection** 和 **Save History** 可将对应范围保存为纯文本、HTML 或带样式的 VT 序列。

![Still 的搜索栏在右侧分屏中高亮 window-regressions 的唯一匹配项](pane-search.jpg)

### 检查粘贴内容

粘贴多行文本时，Still 会打开编辑框。按 **Enter** 添加换行，按 **Ctrl+Enter** 或点击 **Paste into terminal** 发送，按 **Esc** 取消。单行文本会直接发给会话。

![多行粘贴审阅对话框显示两行可编辑的 PowerShell 命令，以及取消和粘贴到终端按钮](paste-review.jpg)

### 打开链接

- **打开网页链接。** 使用 `mac` 预设时按住 **左 Alt**，`windows` 按住 **Ctrl**，`tui` 按住 **Ctrl+Shift**，再点击链接。终端里的 HTTP、HTTPS 网址和指向网页的 OSC 8 超链接都会在默认浏览器中打开。
- **打开本机文件。** 按住同样的修饰键，点击输出中的 Windows 路径或本机文件的 OSC 8 链接。相对路径以终端工作目录为准。图片在 Still 中打开。源文件优先交给已注册的 VS Code 文件处理程序，并传入行号和列号，未注册时用记事本打开。带空格的路径可用 OSC 8 链接或经过 URL 编码的文件链接。

### 终端快照

要在其他应用中阅读输出，选择 **Save History** 并导出纯文本或 HTML。要在 Still 中重新打开可搜索的终端画面，请保存快照。

通过终端右键菜单的 **Save Snapshot** 和 **Open Snapshot** 保存及打开快照。Still 在后台读写快照数据。快照在只读标签页中打开，先显示保存的画面，再分步加载旧历史，可继续搜索和复制。当前屏幕的内联图片以静态帧保存。快照文件绑定保存时使用的 libghostty-vt 版本。运行中的进程不属于快照。

每个窗口一次只能保存一个文件。保存期间关闭窗口，Still 会先等待。五秒后可选择 **Cancel** 让窗口保持打开并继续保存。**Close anyway** 可能中断保存，尤其是关闭最后一个窗口时。请检查目标文件是否完整。

[在 GitHub 查看保存中的关闭提示截图](https://github.com/katzzy/Still/blob/main/docs/save-close.png)

## 终端应用

### 使用应用自己的快捷键

如果应用需要 Alt 加字母、Ctrl+Tab 或 Shift+PageUp/PageDown，选择 `tui` 快捷键预设。

应用协商 Kitty 键盘模式后，Still 会使用该协议。ConPTY 启用 9001 模式时使用 Win32 键记录，其余情况使用标准 VT 序列。旧配置中的 `input-mode` 和 `shift-enter` 会被忽略。如果应用用 Ctrl+J 插入换行，可以直接按 Ctrl+J。

应用启用鼠标报告后，`tui` 预设会把 **Ctrl+滚轮** 交给应用。用 **Shift+滚轮** 浏览终端历史。应用占用备用屏幕时，请使用应用自己的历史浏览操作。

### 在 Codex CLI 中附加截图

1. 将截图复制到 Windows 剪贴板。
2. 在 Windows 原生 Codex CLI 中按 **Ctrl+Alt+V**。如果剪贴板里只有图片，也可以按 Still 的粘贴快捷键，由 Still 把请求交给应用。`mac` 预设用 **左 Alt+V**，`windows` 和 `tui` 用 **Ctrl+Shift+V**。

要在回复正文中查看本地 Markdown 图片的缩略图，请在 Codex 的 `/tui` 菜单选择 **Fullscreen**。全屏模式下，普通左键单击由 Codex 处理。要用 Still 的 **Image Viewer** 打开缩略图，`mac` 预设下按住 **左 Alt** 再左键点击，`windows` 用 **Ctrl**，`tui` 用 **Ctrl+Shift**。也可以按住 **Shift** 右击缩略图，选择 **View Image**。

如果 Codex 只显示 `[Image #1]` 之类的文字标签，Still 需要实际的内联缩略图或本机图片文件链接才能打开图片。Codex CLI 0.179.0 在 Scrollback 模式（`--no-alt-screen`）也只显示 Markdown 图片的说明文字。

后台 Codex 分屏请求注意时，Still 会标记对应的标签页和来源分屏。切换到来源分屏后清除标记。要收到带文字的 Windows 通知，在 Codex 的 `config.toml` 的 `[tui]` 中设置 `notification_method = "osc777"`，然后重启 Codex。自动通知方式可能使用终端响铃，Still 启用响铃时也会标记来源分屏。

### 显示内联图像和视频

Still 可以显示通过 Kitty、Sixel 或 iTerm2 内联图像协议发送的图像。应用可在终端会话内主动探测。Windows 子进程也可以通过 `TERM_FEATURES` 识别 Sixel 和 iTerm2。开启 Kitty 预览时，依赖环境变量的本地应用可以读取 `KITTY_WINDOW_ID`。

[在 GitHub 查看内联图片截图](https://github.com/katzzy/Still/blob/main/docs/inline-image.png)

点击内联图片可打开 Still 的 **Image Viewer**。如果终端应用已捕获鼠标，按住当前快捷键预设的链接修饰键再点击，或者按住 **Shift** 右击图片并选择 **View Image**。看图器默认适应窗口。点 **100%** 可按原始像素查看，也可以滚轮缩放、拖动或用方向键平移，按 **Esc** 返回终端。

本机图片文件链接也会在同一个看图器中打开。要看清 Codex 回复中的图片细节，可以请它在缩略图旁附上原图链接。点击缩略图会看到 Codex 发来的像素，点击文件链接会读取原图。看图器以静态画面显示动图。

Kitty 文件和临时文件传输会访问 Windows 本机文件系统。临时文件传输可以删除 Windows 临时目录中符合条件的文件。SSH 或 WSL 中的应用可使用直接传输。Windows 不支持 Kitty 共享内存传输。内联视频在终端的图像大小和播放限制内静音播放，支持的格式取决于 Windows Media Foundation。

### 终端程序的剪贴板权限

OSC 52 读写权限默认都是 `ask`。焦点分屏中的程序请求读写剪贴板时，Still 会预览文本并等待用户确认。`ask` 会拒绝后台分屏发出的请求。可在 `[terminal]` 中将 `clipboard-read` 和 `clipboard-write` 设为 `ask`、`allow` 或 `deny`，也可在启动配置中覆盖。显式设为 `allow` 的操作也适用于后台分屏。如果旧配置中有 `clipboard-write = "allow"`，可将其改为 `ask` 以启用确认。剪贴板权限修改对新会话生效。旧值 `clipboard-write = "on"` 等同于 `allow`，`clipboard-read=on` 等同于 `ask`，两项的 `off` 都等同于 `deny`。

Still 的粘贴快捷键仍会确认多行内容。Codex CLI 等 Windows 原生应用仍可直接使用 Windows 剪贴板附加图片。

## 配置文件

### 打开并编辑配置

要更改默认 Shell，请在 **Settings → General → Default profile** 中选择 Shell 或启动配置，应用后新建标签页。如果启动的是其他命令，检查 `[terminal]` 下的 `default-profile`。指定的启动配置优先于 `shell`。

[在 GitHub 查看外观设置截图](https://github.com/katzzy/Still/blob/main/docs/settings-appearance.png)

默认预设按 **左 Alt+,**，Windows 和 TUI 预设按 **Ctrl+,**。也可从 **+** 旁的菜单选择 **Settings…**。设置页显示 Still 当前生效的值，包括默认值和继承值。**Apply** 将改动写入配置文件，**OK** 保存后关闭窗口。**↺** 会在保存时移除所选字段的覆盖值。

在设置窗口按 **Ctrl+F**，按页面名称、字段标签或配置键筛选。按 **Enter** 打开首个匹配页，按 **↓** 浏览结果。搜索框或列表获得焦点时，按 **Esc** 清除筛选。字体、主题和窗口内边距分别位于 **Font**、**Appearance** 和 **Workspace**，三个页面共享未保存的预览。

**•** 标出未保存的页面和字段。**↺** 恢复单个字段的默认值，**Reset page** 恢复当前页的默认值，包括外观页的自定义颜色或按键绑定页的快捷键覆盖。**Profiles → Reset options** 仅重置所选自定义启动配置的参数、目录和剪贴板权限，保留名称、可执行文件和环境变量。这些变化在 **Apply** 或 **OK** 后保存。外部编辑与草稿冲突时，按 **Apply** 可逐项选择。

在 **Advanced** 页可用记事本打开 `%LOCALAPPDATA%\Still\config.toml`，也可手动重载。外部编辑器保存后，Still 会自动读取配置。启动时若无法读取配置或配置校验失败，Still 会使用默认设置，并在设置窗口显示原因。重载失败时，当前生效的设置会保留。请使用 UTF-8。

设置页保存时会检查冲突。使用外部编辑器时，请先完成文件保存，再在 Still 中应用改动。如果外部编辑器恰好在最后一次替换时保存，Still 会将被替换的版本保存在 `config.toml.*.conflict.bak` 中，并显示路径，方便查看和合并。

外观、快捷键、铃声和键入后滚动会更新到已打开的窗口。Shell、启动目录、环境变量、回滚容量和 Shell 集成设置在新建会话时生效。

安装版和便携版共用此文件。使用 UTF-8，首行写 `version = 2`，上限 1 MiB。请使用显式表头，字符串要加引号。每次替换前的版本保存在 `config.toml.bak`。旧 INI 不会自动导入。[配置示例](../config.toml.example)

### 手动导入旧配置

在 **Settings → Advanced → Import legacy INI…** 中选择 `%LOCALAPPDATA%\Still Terminal\config.ini` 或其他 INI 文件。先应用或放弃未保存的修改。预览会列出对应关系、跳过的项目和将被替换的设置。重复绑定和无效值会阻止导入。确认 **Import** 后，Still 才会合并设置，并将已有 TOML 备份为 `config.toml.*.import.bak`。取消时不写文件。

源 INI 和旧资源不会被改动。自定义预设需手动复制到新配置旁的对应目录。如果导入引用了自定义键位方案，请先在副本中更新命令 ID。

### 自定义资源

在 `config.toml` 旁创建 `themes`、`keymaps` 和 `fonts` 目录。每个 INI 文件定义一项资源，可以直接使用 UTF-8。文件名自定，`id` 在同类中必须唯一，不区分大小写。可用英文字母、数字、短横线、下划线和点，最长 80 个字符。保存后 Still 会重新读取资源。若正在使用的资源无效，仍沿用上一次有效配置。可参考[内置资源](../resources)。

例如在 `themes/ocean.ini` 中继承 Still Dark，修改背景和警告色。

```ini
[theme]
version=1
id=ocean
name=Ocean
extends=still-dark

[terminal]
background=#101820

[semantic]
warning=#ffb040
```

在 `keymaps/personal.ini` 中继承默认键位，为复制设置两个组合键。用 `Comma` 表示逗号键，`none` 禁用操作。`[keybindings]` 的显式绑定优先于方案。

```ini
[keymap]
version=1
id=personal
extends=mac

[bindings]
terminal.copy=Ctrl+Shift+C, F8
```

在 `fonts/dev.ini` 中定义字体方案。私有 TTF、OTF 可放在 `fonts` 或它的一级子目录中。在字体框中输入部分名称，展开箭头可查看匹配的等宽字体。选择 **Font profile** 会清除之前的字体、字号和连字覆盖，点击 **Apply** 后保存。

```ini
[font]
version=1
id=dev
family=Consolas
size=14
ligatures=off
fallback=JetBrains Mono, Courier New
```

在 `[appearance]` 下设置 `theme = "ocean"`，在 `[keybindings]` 下设置 `shortcut-style = "personal"`，在 `[font]` 下设置 `font-profile = "dev"`。显式值优先。

### 启动配置

从 **+** 旁的菜单选择 **Manage profiles…**。复制内置或自动检测的配置后即可编辑。用 **Set as default** 更改 **+** 的启动项。**Clipboard permissions** 可切换到剪贴板权限设置，**Environment** 返回环境变量。用 **Apply** 或 **OK** 保存。

在 **Profiles** 页可以复制本机可用的内置 Shell。设置 `executable=shell:pwsh` 可复用 PowerShell 7 的路径发现机制，也支持 `shell:cmd`、`shell:powershell` 和 `shell:bash`。保留默认启动参数时使用原有 Shell 集成。自定义启动参数会关闭自动集成。

在 `[profiles."名称"]` 中保存命令、参数和起始目录，再从 **+** 旁的菜单启动。如果希望普通启动和 **+** 按钮都使用该配置，在 `[terminal]` 下设置 `default-profile = "名称"`。拆分会话或重启失败的会话时，Still 会沿用原来的启动配置。

Still 会在 `PATH` 和常见的 Windows 安装位置查找 **Codex CLI** 和 **Claude Code**，包括原生安装器目录、WinGet 链接和 npm 启动器。检测到哪个，菜单就显示哪个。点击后会在当前终端所在目录新开标签页。也可以用 `--profile "Codex CLI"` 或 `--profile "Claude Code"` 从命令行启动，或将相同名称设为 `default-profile`。手动配置了 **Codex**、**Codex CLI** 或 **Claude Code** 时，Still 会优先使用对应的手动配置。安装在 WSL 内的 CLI 可以通过调用 `wsl.exe` 的自定义配置启动。

```toml
[profiles."PowerShell 7 (custom)"]
executable = "pwsh.exe"
arguments = "-NoLogo"
directory = "%USERPROFILE%"

[profiles."PowerShell 7 (custom)".environment]
EDITOR = "notepad.exe"
```

`executable` 可填写绝对路径或 `PATH` 中的可执行文件名。`arguments` 使用 Windows 命令行的引号规则。要运行批处理文件，将 `executable` 设为 `cmd.exe`，再通过 `arguments` 调用批处理文件。使用同名的 `[profiles."名称".environment]` 为该配置的子进程设定环境变量。

### 终端设置

下表列出内置默认值。安装时的选择和已保存的设置可以覆盖这些值。

Windows 透明效果可用时，主窗口标题栏采用 Mica Alt，设置窗口标题栏采用 Mica。终端背景始终不透明。启用对比度主题或关闭透明效果后，标题栏使用系统纯色。

在 **Settings → Appearance → Theme** 中预览 Still Dark 或 Still Light。展开 **Customize colors…** 可逐项调整终端、ANSI、窗口和分屏配色。留空即可使用预设值，也可用 **Reset all colors** 清除所有覆盖。应用后，已经打开的会话会立即更新。配置键见[示例配置](../config.toml.example)。

| TOML 表与配置项 | 默认值 | 取值或用途 |
| --- | --- | --- |
| `[terminal]` `shell` | `powershell` | `bash`（Git Bash）、`cmd`（命令提示符）、`powershell`（Windows PowerShell）或 `pwsh`（PowerShell 7）。如果选中的 Git Bash 或 PowerShell 7 不可用，Still 会打开 Windows PowerShell。 |
| `[terminal]` `bash` | 空 | Git for Windows 的 `bin\bash.exe` 路径。留空时自动查找。 |
| `[terminal]` `directory` | `%USERPROFILE%` | 后备起始目录 |
| `[font]` `font-profile` | `default` | `fonts/` 下的字体方案 ID。默认方案依次回退到 JetBrains Mono、Consolas、Courier New。 |
| `[font]` `font` | `JetBrains Mono` | 内置、私有或系统已安装的等宽字体族，要求各字形样式格宽一致。 |
| `[font]` `font-ligatures` | `true` | JetBrains Mono 等支持编程连字的字体会对相邻的 ASCII 字符显示连字。字符各自保留原来的列，光标移到连字上时会显示独立字符。设为 `false` 可关闭。 |
| `[font]` `font-size` | `12` | 整数磅值，配置和缩放范围均为 8–36 |
| `[window]` `padding` | `12` | 终端网格四周的留白，96 DPI 下范围 0–40 |
| `[appearance]` `theme` | `still-dark` | `still-dark`、`still-light` 或 `themes/` 下的主题 ID |
| `[appearance]` `background` / `foreground` | 由主题提供 | 十六进制 RGB 覆盖值 |
| `[terminal]` `scrollback-mib` | `16` | 每个会话的历史缓冲区预算，范围 1–128 MiB |
| `[terminal]` `scrollback-lines` | `0` | 每个会话的额外历史行数上限。设为 `0` 时不限制行数。旧历史按整页淘汰。 |
| `[terminal]` `scrollback-compression` | `false` | 设为 `true` 后，新会话空闲时会压缩可压缩的历史。 |
| `[keybindings]` `shortcut-style` | `mac` | `mac`、`windows`、`tui` 或 `keymaps/` 下的键位方案 ID |
| `[terminal]` `bell` | `true` | 设为 `false` 可关闭后台标签页的提示标记。 |
| `[terminal]` `scroll-on-input` | `true` | 设为 `false` 可在输入时保留当前历史浏览位置。 |
| `[terminal]` `default-profile` | 空 | 默认使用的启动配置名称 |
| `[terminal]` `kitty-image-previews` | `true` | 为新会话设置 `KITTY_WINDOW_ID=0`，供 Codex CLI 等应用识别 Kitty 图像能力。启动配置可以覆盖该变量。 |
| `[terminal]` `shell-integration` | `true` | 为内置的 Git Bash、Windows PowerShell 和 PowerShell 7 会话加载 Shell 集成。在 PowerShell 7 中，PSReadLine 搜索历史记录后会将光标移到命令末尾。 |
| `[terminal]` `shell-integration-cursor` | `true` | 将集成 Shell 的提示符光标设为闪烁竖线。设为 `false` 可沿用 Shell 的光标样式。 |
| `[terminal]` `pwsh-auto-cd` | `true` | 在 PowerShell 7 中直接输入子目录名进入目录，或输入 2 至 8 个点返回上级目录。 |
| `[terminal]` `pwsh-zoxide` | `false` | 使用 PATH 中的 `zoxide.exe` 将访问过的目录记入 zoxide 数据库，并在 PowerShell 7 启用 `z` 命令。 |
| `[terminal]` `long-command-notifications` | `true` | 后台 Shell 命令运行至少十秒并结束后发送通知。 |
| `[window]` `confirm-close-surface` | `"true"` | 关闭分屏、标签页或窗口时，如果任一受影响的活跃会话未处于可识别的 Shell 提示符，会确认一次。没有提示符标记的会话也会确认。设为 `"always"` 时，处于提示符的活跃会话也会确认。设为 `"false"` 可跳过确认。 |
| `[terminal]` `clipboard-read` / `clipboard-write` | `ask` / `ask` | [OSC 52 剪贴板权限](#终端程序的剪贴板权限) |
| `[window]` `tab-title` | `auto` | 可选 `auto`、`directory`、`profile` 或 `application`。手动命名优先。 |
| `[terminal]` `title-report` | `false` | 设为 `true` 可通过 CSI 21 t 回报窗口标题。 |
| `[window]` `allow-window-resize` | `false` | 允许前台未分屏标签页中的程序请求调整窗口大小。对新会话生效。 |
| `[terminal]` `answerback` | 空 | 收到 ENQ 时返回的可打印 ASCII 文本，最多 128 个字符。对新会话生效。 |
| `[terminal]` `check-for-updates` / `update-channel` | `true` / `auto` | [后台更新检查与发布渠道](#更新) |

## 快捷键

在 **Settings → Keybindings** 中按操作名称或按键组合搜索。选中操作后，用 **Record** 录制或用 **Disable** 禁用。点击绑定旁的 **↺** 可恢复预设。

在 `[keybindings]` 中用 `shortcut-style` 选择预设。默认的 `mac` 预设使用左 Alt，并把 Ctrl+C 等组合键交给 Shell。`windows` 使用 Windows 风格的快捷键。`tui` 会把常用组合键留给[终端应用](#终端应用)。

| 操作与配置键 | `mac` | `windows` | `tui` |
| --- | --- | --- | --- |
| 新建标签页 `tab.new` | Alt+T | Ctrl+Shift+T | Ctrl+Shift+T |
| 选择 Shell `window.shellMenu` | Alt+↓ | Ctrl+Shift+↓ | Ctrl+Shift+↓ |
| 新建窗口 `window.new` | Alt+N | Ctrl+Shift+N | Ctrl+Shift+N |
| 前后切换标签页 `tab.previous` / `tab.next` | Alt+Shift+[ / Alt+Shift+] | Ctrl+Shift+Tab / Ctrl+Tab | Ctrl+Shift+PageUp / Ctrl+Shift+PageDown |
| 向右或向下分屏 `pane.splitRight` / `pane.splitDown` | Alt+D / Alt+Shift+D | Ctrl+Shift+D / Ctrl+Shift+E | Ctrl+Shift+D / Ctrl+Shift+E |
| 前后切换分屏 `pane.previous` / `pane.next` | Alt+[ / Alt+] | Ctrl+[ / Ctrl+] | Ctrl+Shift+[ / Ctrl+Shift+] |
| 关闭当前分屏或标签页 `pane.close` | Alt+W | Ctrl+Shift+W | Ctrl+Shift+W |
| 搜索 `terminal.search` | Alt+F | Ctrl+Shift+F | Ctrl+Shift+F |
| 复制或粘贴 `terminal.copy` / `terminal.paste` | Alt+C / Alt+V | Ctrl+Shift+C / Ctrl+Shift+V | Ctrl+Shift+C / Ctrl+Shift+V |
| 向上或向下滚动 `terminal.scrollUp` / `terminal.scrollDown` | Shift+PageUp / Shift+PageDown | Shift+PageUp / Shift+PageDown | 复制模式或滚轮 |
| 跳到历史开头或实时输出 `terminal.scrollTop` / `terminal.scrollBottom` | Shift+Home / Shift+End | Shift+Home / Shift+End | 复制模式或滚动条 |
| 上一处或下一处提示符 `terminal.previousPrompt` / `terminal.nextPrompt` | Ctrl+Alt+PageUp / Ctrl+Alt+PageDown | Ctrl+Alt+PageUp / Ctrl+Alt+PageDown | Ctrl+Alt+PageUp / Ctrl+Alt+PageDown |
| 打开设置 `settings.open` | Alt+, | Ctrl+, | Ctrl+, |
| 放大、缩小或重置 `window.zoomIn` / `window.zoomOut` / `window.resetZoom` | Alt+= / Alt+- / Alt+0 | Ctrl+= / Ctrl+- / Ctrl+0 | Ctrl+= / Ctrl+- / Ctrl+0 |
| 命令面板 `window.commandPalette` | Alt+P | Ctrl+Shift+P | Ctrl+Shift+P |
| 切换会话 `window.sessionSwitcher` | Alt+S | Ctrl+Shift+S | Ctrl+Shift+S |
| 重命名标签页 `tab.rename` | Alt+R | Ctrl+Shift+R | Ctrl+Shift+R |
| 直达标签页 `tab.select1` … `tab.select9` | Alt+1…9 | Ctrl+Shift+1…9 | — |
| 上次访问的标签页 `tab.last` | Alt+Q | Ctrl+Shift+Q | — |
| 移动标签页 `tab.moveLeft` / `tab.moveRight` | Alt+Shift+←/→ | Ctrl+Shift+←/→ | — |
| 将当前标签页及分屏移到新窗口 `tab.moveToNewWindow` | — | — | — |
| 移到同一 Still 进程中的另一个可见窗口 `tab.moveToNextWindow` | — | — | — |
| 向左、下、上、右切换分屏 `pane.focusLeft` / `pane.focusDown` / `pane.focusUp` / `pane.focusRight` | Alt+H/J/K/L | Ctrl+Shift+H/J/K/L | — |
| 移动分隔线 `pane.resizeLeft` / `pane.resizeDown` / `pane.resizeUp` / `pane.resizeRight` | Alt+Shift+H/J/K/L | Ctrl+Alt+Shift+H/J/K/L | — |
| 最大化或恢复分屏 `pane.maximize` | Alt+Enter | Ctrl+Shift+Enter | — |
| 均分布局 `pane.equalize` | Alt+Shift+B | Ctrl+Shift+B | — |
| 复制模式 `terminal.copyMode` | Alt+M | Ctrl+Shift+M | Ctrl+Shift+M |
| 快速提示 `terminal.quickHints` | Alt+O | Ctrl+Shift+O | Ctrl+Shift+O |
| 复制上一条命令的输出 `terminal.copyLastOutput` | Alt+Shift+C | — | — |
| 复制上一条命令 `terminal.copyLastCommand` | Alt+Shift+Y | — | — |
| 选中上一条命令的输出 `terminal.selectLastOutput` | Alt+U | — | — |
| 循环切换焦点 `window.focusNext` / `window.focusPrevious` | F6 / Shift+F6 | F6 / Shift+F6 | — |
| 上下文菜单 `terminal.contextMenu` | Shift+F10 | Shift+F10 | — |

在 `[keybindings]` 中覆盖某个操作的绑定。组合键可以用 Ctrl、Shift 或 Alt 搭配字母、数字或 PageUp 等按键，也可单独使用 **F1** 到 **F24**。设为 `none` 可禁用该快捷键。显式绑定优先于预设。不同操作的显式绑定须使用不同组合键。

命令面板和设置页都支持按名称或 ID 搜索。旧版命令名需要手动改为表中的 ID，例如将 `copy` 改为 `terminal.copy`。Still 不会自动转换旧键位。

```toml
[keybindings]
"terminal.search" = "Ctrl+Shift+F"
"terminal.paste" = "none"
```

### 只用键盘操作

- **找命令。** 按左 **Alt+P** 打开命令面板。输入英文名称中的几个字母，用 ↑/↓ 选择，Enter 执行，Esc 返回。右侧显示当前键位或不可用的原因。表中的 — 表示未预设快捷键，可从面板执行或自行绑定。
- **切换工作区。** 按左 **Alt+S**，按标题、Shell 或目录搜索标签页和分屏。Still 会向从同一可执行文件启动的其他可见窗口查询会话名称、目录、编号、最近聚焦时间和提醒状态。收到的结果会加入本次列表。按左 **Alt+R** 输入标签名，直接按 Enter 恢复自动标题。按住左 Alt 可临时查看已绑定的标签编号。
- **管理分屏。** H、J、K、L 分别对应左、下、上、右。按表中组合键聚焦相邻分屏，或连续移动最近的同方向分隔线。再次按最大化快捷键恢复原布局。均分按各子树的分屏数量分配空间。
- **导航控件。** 用 F6 或 Shift+F6 在终端、标签栏和已打开的搜索栏间循环。标签栏中用 ←/→ 切换标签页，Home/End 直达首尾，Tab 和 Shift+Tab 切换到新建和启动菜单按钮，Enter 激活，Esc 返回终端。菜单键打开上下文菜单。在搜索框按 Ctrl+Enter 可复制当前选区并关闭搜索。
- **复制命令。** Shell 提供命令标记时，左 Alt+Shift+C 复制上一条命令的输出，左 Alt+Shift+Y 复制命令本身，左 Alt+U 选中输出。没有可识别的标记时可用复制模式。
- **快速提示。** 左 Alt+O 标记可见区域中的前 26 个目标。按提示字母查看并确认打开网页、OSC 8 链接或本地路径。文件沿用 Still 的编辑器或图片查看器，目录在资源管理器打开。IPv4 地址和类似 Git 短哈希的字符串直接复制。Shift+字母复制任意目标，Esc 取消。

### 复制模式

按左 **Alt+M** 进入。终端程序继续运行。方向键或 H/J/K/L 移动光标，W/B 按空白分隔的词移动，0 和 $ 到行首和行末，PageUp/PageDown 翻页，G 和 Shift+G 到历史顶部和底部。

按 V 开始字符选择，Shift+V 选整行，Ctrl+V 选矩形，也可以按住 Shift 用方向键扩选。按 / 打开搜索，输入关键词后按 Enter 返回浏览，用 N 或 Shift+N 查找下一个或上一个匹配。Y 或 Enter 复制并退出。Esc 先取消选区，再退出模式。

### 可选前缀键

默认关闭。在 `[keybindings]` 下设置 `"window.leader" = "F12"` 或其他空闲组合键。按下前缀后，在 2.5 秒内按 D 或 Shift+D 分屏，H/J/K/L 切换分屏，Z 最大化或恢复，[ 进入复制模式，P 打开命令面板，? 查看帮助。Esc 取消，重复前缀键将该键交给终端应用。

## 更新

### 查看版本与检查更新

要查看当前运行的版本，请打开 **+** 旁的启动菜单并选择 **About Still Terminal…**。

Still 打开时会在后台检查 GitHub 发布。**+** 旁的菜单按钮显示圆点时，表示有新版本。在启动菜单中选择 **Update available** 可打开发布页并下载安装版或便携版 ZIP。选择 **Check for updates…** 可立即检查。

### 选择更新渠道

在 **Settings → About** 中选择 **Update channel**，设置同时适用于后台检查和手动检查。所有渠道都只提示比当前安装版本更新的版本。

- **Automatic (match installed version)** 为默认值。正式版只检查正式发布，预发布版也接收同级或更成熟的版本，顺序为 Alpha、Beta、候选版、正式版（`update-channel = "auto"`）。
- **Stable only** 只检查正式发布（`update-channel = "stable"`）。
- **Stable and prerelease** 检查正式发布和所有预发布阶段，包括 Alpha（`update-channel = "prerelease"`）。

要关闭后台检查，在 **Settings → About** 中取消勾选 **Automatic checks**，或在 `[terminal]` 中设置 `check-for-updates = false`。关闭后仍可手动检查。

## 终端兼容性

Still 使用 Ghostty VT 进行终端仿真，随包附带的 Microsoft ConPTY 和 OpenConsole 负责 Shell 输入输出。渲染使用 Direct3D 11 和 Direct2D，通过 DirectWrite 绘制文本，并提供 WARP 软件渲染回退。会话收到 `TERM=xterm-256color`、`COLORTERM=truecolor` 和 `TERM_PROGRAM=Still`。

| 范围 | 行为 |
| --- | --- |
| 文本与颜色 | 支持 256 色、RGB 真彩、反色、闪烁和可单独设色的下划线样式。默认启用字素簇，DirectWrite 使用系统字体回退。 |
| 输出 | 支持备用屏幕、滚动历史和同步输出。如果应用未结束同步更新，Still 会在约一秒后显示待提交的输出。 |
| 键盘与鼠标 | 支持应用光标和数字键盘模式、焦点报告、纵向及横向滚轮报告。协商了 Kitty 键盘模式的应用可收到不同的修饰键序列。 |
| 文本布局 | 终端采用固定网格，支持单元格内的字素簇。编程连字保留原有列位置。暂不支持双向文本视觉重排。 |
| 剪贴板 | 复制终端选区时同时提供 HTML 富文本和 Unicode 纯文本。括号粘贴依赖 ConPTY 转发标记。默认情况下，焦点分屏的 OSC 52 读写请求都需要确认。焦点分屏中的应用启用模式 5522 后，用户触发的 Kitty 粘贴事件支持 Unicode 文本和 Windows `PNG` 剪贴板格式。每次事件授权读取一次。应用主动发起的 Kitty 剪贴板读写仍待接入。 |
| Kitty 图像 | 支持 PNG、RGB、RGBA、索引色，直接传输和本地文件，支持 Unicode 占位符、相对放置和动画，并响应协议和功能查询。 |
| Sixel 图像 | 支持 DEC 位图序列、RGB/HLS 色表、透明背景和显示模式，并通过 DA1、XTSMGRAPHICS 和 `TERM_FEATURES` 发布能力。 |
| iTerm2 图像 | 支持 OSC 1337 单条和分块传输、内联图片、动画 GIF、PDF 页面预览，以及 Windows Media Foundation 可解码的视频。收到非内联文件时，当前分屏打开保存对话框。支持能力和单元格尺寸查询。 |
| 辅助功能 | Windows UI Automation 提供标签页导航、分屏结构和会话恢复操作，也提供可见分屏的只读文字、光标和选区。滚动后可读取新进入视野的历史内容。搜索和多行粘贴编辑使用原生 Windows 控件。 |

## 排查问题

| 遇到的问题 | 可以检查什么 |
| --- | --- |
| 菜单中没有 Git Bash | 用 **Manage profiles… → Locate Git Bash…** 选择 Git for Windows 的 `bin\bash.exe`，或在 `[terminal]` 中设置 `bash`。 |
| 启动时提示缺少依赖 | 重新安装或完整解压软件包，让同一版本的 `ghostty-vt.dll`、`conpty.dll` 和 `OpenConsole.exe` 与 `Still.exe` 位于同一目录。 |
| 会话在其他文件夹启动 | 检查启动配置的 `directory`、可能切换目录的 Shell 启动脚本，以及上一会话是否通过 OSC 7 报告过当前目录。 |
| 应用快捷键触发了 Still 的操作 | 切换到 `tui` 预设，或在 `[keybindings]` 中修改冲突的绑定。 |
| 修改配置后没有生效 | 打开 **Settings** 查看加载错误。Shell、回滚容量等设置在新建会话时生效。见[打开并编辑配置](#打开并编辑配置)。 |

复制诊断摘要时，`mac` 预设用 **左 Alt+Shift+F12**，`windows` 和 `tui` 用 **Ctrl+Shift+F12**。摘要包含 Still 版本、依赖版本和近期错误码。如果 Still 无法启动，可将依赖报告重定向到文本文件。

```powershell
.\Still.exe --dependency-report > dependency-report.txt
```

[提交问题](https://github.com/katzzy/Still/issues)时，请附上 Still 版本、Windows 版本和架构、所用 Shell 或启动配置，以及最短复现步骤。分享日志和截图前，请先检查并移除隐私信息。
