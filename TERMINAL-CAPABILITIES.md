# Terminal capabilities / 终端能力

Still advertises `TERM=xterm-256color`, `COLORTERM=truecolor`, and `TERM_PROGRAM=Still` to shell sessions. These values let applications select terminal capabilities through terminfo and identify the host. The table describes the effects Still implements through its pinned Ghostty VT library and Windows ConPTY.

Still 向 Shell 会话声明 `TERM=xterm-256color`、`COLORTERM=truecolor` 和 `TERM_PROGRAM=Still`。应用可通过 terminfo 选择终端能力，并识别当前宿主。实际效果还受 Windows ConPTY 转发行为影响。

| Area / 范围 | Behavior / 行为 |
|---|---|
| Text and color / 文本与颜色 | 256-color and RGB foreground and background, inverse video, blinking text, and single, double, curly, dotted and dashed underlines with independent color. DirectWrite applies system font fallback and clips each grapheme to its one- or two-cell layout. Shaping is scoped to each grapheme. / 支持 256 色、RGB 前景与背景、反色、文字闪烁，以及带独立颜色的单线、双线、波浪、点线和虚线下划线。DirectWrite 使用系统字体回退，按字符簇占用的一格或两格裁剪。 |
| Grid and history / 网格与历史 | Alternate screen, scrollback, search and selection, and common cursor styles. Closing a synchronized-output block releases the frame. An unclosed block has a one-second display deadline. / 支持备用屏幕、历史、搜索、选区和常见光标样式。同步输出结束时提交帧，缺失结束序列时约一秒后解除冻结。 |
| Input / 输入 | Application cursor and keypad modes, focus reports, mouse reporting and wheel events, device-query replies provided by Ghostty, and bracketed paste where ConPTY forwards the markers. A multiline paste requires confirmation. / 支持应用光标和数字键盘模式、焦点报告、鼠标及滚轮报告、Ghostty 提供的设备查询响应，并在 ConPTY 转发标记时支持括号粘贴。多行粘贴需要确认。 |
| Desktop effects / 桌面行为 | OSC 7 suggests a starting folder for later sessions. BEL marks a background tab. A launch profile can opt into focused-pane OSC 52 text writes. Clipboard reads, desktop notifications, and application-driven window resizing are disabled. / OSC 7 可建议后续会话的起始目录。BEL 会标记后台标签。启动配置可为前台分屏开启 OSC 52 文本写入。应用读取剪贴板、桌面通知和应用调整窗口尺寸的功能均禁用。 |
| Accessibility / 辅助功能 | UI Automation exposes tab navigation, the visible pane structure, and session recovery actions. Search and paste review also use native Win32 controls. / UI Automation 提供标签导航、可见分屏结构和会话恢复操作。搜索与粘贴编辑使用原生 Win32 控件。 |

The integration suite exercises Git Bash, CMD, Windows PowerShell, Vim, less, true color, wide glyphs, scrollback and search, resize, paste editing, Ctrl+C, and shutdown. Synthetic VT cases cover render styles and failure recovery at the frame boundary.

集成测试覆盖 Git Bash、CMD、Windows PowerShell、Vim、less、真彩、双宽字符、历史与搜索、调整尺寸、粘贴编辑、Ctrl+C 和退出。合成 VT 用例验证渲染样式与帧更新恢复。

## Shortcut overrides / 快捷键覆盖

`[shortcuts]` values use `Ctrl`, `Shift`, and `Alt` with a key, or `none`. Letters, digits, function keys, and common navigation keys are supported. An override takes precedence over the preset. / 在 `[shortcuts]` 中使用 `Ctrl`、`Shift`、`Alt` 加一个键，或使用 `none` 禁用动作。支持字母、数字、功能键和常用导航键。覆盖项优先于预设。

| Area / 范围 | Action names / 动作名 |
|---|---|
| Tabs and windows / 标签和窗口 | `new-tab`, `shell-menu`, `next-tab`, `previous-tab`, `new-window`, `close` |
| Panes / 分屏 | `split-right`, `split-down`, `next-pane`, `previous-pane` |
| Text and history / 文本和历史 | `copy`, `paste`, `search`, `scroll-up`, `scroll-down` |
| Settings and zoom / 设置和缩放 | `open-config`, `zoom-in`, `zoom-out`, `reset-zoom` |

## Windows TUI verification / Windows TUI 验证

Still ships Microsoft's OpenConsole and ConPTY together and selects grapheme-based grid measurement. The native probe on Windows 10 22H2 receives modified Enter, Shift+Tab, keypad identity, and Escape as Win32 key records. In VT mode, the host sends conventional VT sequences. Apps that negotiate Kitty keyboard mode receive distinct CSI-u sequences for modified Enter, Shift+Tab, and Escape. The `shift-enter=ctrl-j` profile option sends LF. During VT paste, bracket markers, blank lines, and the final newline reach the child. Multiline paste uses the review dialog.

Still 随程序提供微软 OpenConsole 和 ConPTY，并按字素簇计算网格宽度。Windows 10 22H2 的探针通过 Win32 输入记录收到了带修饰键的 Enter、Shift+Tab、数字键盘身份和 Esc。常规 VT 模式由宿主发送标准转义序列，协商了 Kitty 键盘模式的应用可收到独立的 CSI-u 序列。启动配置中的 `shift-enter=ctrl-j` 会发送 LF。VT 粘贴会将括号标记、空行及末尾换行传给子进程。多行粘贴会打开预览。

When the application captures the mouse, the wheel follows the captured pane and supports horizontal reports. The TUI shortcut preset passes Ctrl+wheel to a mouse-reporting application. Shift+wheel uses terminal history. A full-screen program can request alternate scrolling to receive Up and Down keys.

应用捕获鼠标时，滚轮跟随捕获所在的分屏，也支持横向滚轮报告。TUI 快捷键预设会把 Ctrl+滚轮交给启用了鼠标报告的应用。Shift+滚轮用于查看终端历史。全屏应用可通过备用屏幕滚动模式接收上下方向键。

Set `STILL_TEST_CODEX` to the absolute path of an installed Codex executable before running CTest to include a sign-in and quit check with a temporary Codex home. When checking an installed TUI, exercise multiline editing, paste with a final newline, cancel, select and scroll during streaming, resize a split, switch tabs, and exit back to the shell. Run both inline and alternate-screen modes when the application supports them. `scripts/benchmark.ps1 -Stress` reports input-to-echo presentation latency, failed presents and the longest interval between presents during the Git Bash workload.

运行 CTest 前将 `STILL_TEST_CODEX` 设为已安装 Codex 的可执行文件绝对路径，可用临时 Codex 配置目录额外检查登录界面和退出。使用已安装的 TUI 验收时，检查多行编辑、含末尾换行的粘贴、取消、输出期间的选择和滚动、拖动分屏、切换标签，以及退出后恢复 Shell。对支持两种布局的应用，分别检查内联和备用屏幕模式。`scripts/benchmark.ps1 -Stress` 会报告 Git Bash 流式输出负载下的回显呈现延迟、提交失败次数和最长帧间隔。
