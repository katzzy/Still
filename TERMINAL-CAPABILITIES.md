# Terminal capabilities / 终端能力

Still advertises `TERM=xterm-256color` and `COLORTERM=truecolor` to shell sessions. These values let applications select terminal capabilities through terminfo. The table describes the effects Still implements through its pinned Ghostty VT library and Windows ConPTY.

Still 向 Shell 会话声明 `TERM=xterm-256color` 和 `COLORTERM=truecolor`。应用通常通过 terminfo 选择终端能力，实际效果还受 Windows ConPTY 转发行为影响。

| Area / 范围 | Behavior / 行为 |
|---|---|
| Text and color / 文本与颜色 | 256-color and RGB foreground and background, inverse video, blinking text, and single, double, curly, dotted and dashed underlines with independent color. DirectWrite applies system font fallback and clips each grapheme to its one- or two-cell layout. Shaping is scoped to each grapheme. / 支持 256 色、RGB 前景与背景、反色、文字闪烁，以及带独立颜色的单线、双线、波浪、点线和虚线下划线。DirectWrite 使用系统字体回退，按字符簇占用的一格或两格裁剪。 |
| Grid and history / 网格与历史 | Alternate screen, scrollback, search and selection, and common cursor styles. Closing a synchronized-output block releases the frame. An unclosed block has a one-second display deadline. / 支持备用屏幕、历史、搜索、选区和常见光标样式。同步输出结束时提交帧，缺失结束序列时约一秒后解除冻结。 |
| Input / 输入 | Application cursor and keypad modes, focus reports, mouse reporting and wheel events, device-query replies provided by Ghostty, and bracketed paste where ConPTY forwards the markers. A multiline paste requires confirmation. / 支持应用光标和数字键盘模式、焦点报告、鼠标及滚轮报告、Ghostty 提供的设备查询响应，并在 ConPTY 转发标记时支持括号粘贴。多行粘贴需要确认。 |
| Desktop effects / 桌面行为 | OSC 7 can report a local directory as the starting-folder suggestion for a later user action. Clipboard interaction is available through the app's explicit copy and paste controls. OSC clipboard access, desktop notifications, and application-driven window resizing are disabled. / OSC 7 可提供后续新会话的本地目录建议。剪贴板由用户显式复制和粘贴操作控制。OSC 剪贴板访问、桌面通知及应用发起的窗口调整均禁用。 |
| Accessibility / 辅助功能 | UI Automation exposes tab navigation, the visible pane structure, and session recovery actions. Search and paste review also use native Win32 controls. / UI Automation 提供标签导航、可见分屏结构和会话恢复操作。搜索与粘贴编辑使用原生 Win32 控件。 |

The integration suite exercises Git Bash, CMD, Windows PowerShell, Vim, less, true color, wide glyphs, scrollback and search, resize, paste editing, Ctrl+C, and shutdown. Synthetic VT cases cover render styles and failure recovery at the frame boundary.

集成测试覆盖 Git Bash、CMD、Windows PowerShell、Vim、less、真彩、双宽字符、历史与搜索、调整尺寸、粘贴编辑、Ctrl+C 和退出。合成 VT 用例验证渲染样式与帧更新恢复。
