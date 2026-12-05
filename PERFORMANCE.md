# Still Terminal 开发构建性能记录

以下数据来自首次预发布之前的开发构建。测试环境为 Windows 10 22H2 x64（19045）、Git for Windows 2.56.1。使用 MSVC Release 构建，从便携 ZIP 解压后运行。下表的启动样本为同机连续重开。首帧记录首次成功的 DXGI Present，Bash 就绪记录实际执行命令并通过 ConPTY 返回标记。P95 采用最近秩。

| Git Bash 启动方式 | 样本 | 首帧中位数 | 首帧 P95 | Bash 就绪中位数 | Bash 就绪 P95 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 默认登录交互 shell | 10 | 191 ms | 227 ms | 448 ms | 487 ms |
| 跳过 Bash 启动文件 | 10 | 191 ms | 222 ms | 217 ms | 237 ms |
| 跳过 Bash 启动文件，强制 WARP | 1 | 129 ms | 129 ms | 219 ms | 219 ms |

默认配置下 Still.exe 空闲工作集的中位数为 55.1 MiB，独立的 Bash 和 Windows 控制台进程另计。750 ms 空闲窗口内，Still.exe 的进程 CPU 增量中位数在系统计时精度下为 0 ms。持续输出 4,800 行彩色文本时，应用在 3.34 秒内完成 182 次 Present，平均约 55 次每秒。硬件与 WARP 两条渲染路径均完成了首帧。22 次便携包运行的标题栏探针均确认了三个按钮的 Win32 命中区域。

历史对照中，Still 和 Alacritty 各交替运行 8 次并读取 Bash 登录启动文件。当时未核对两端实际运行的 Bash 路径。Still 通过 Bash 的 `-c` 执行标记，Alacritty 通过脚本文件执行同一标记操作。窗口列测量系统首次向探针报告可见窗口句柄的时间。首帧以应用内 DXGI 计时为准。

| 应用 | 可见窗口句柄中位数 / P95 | Bash 写出标记中位数 / P95 |
| --- | ---: | ---: |
| Still Terminal | 7.6 / 64.6 ms | 366 / 408 ms |
| Alacritty | 9.4 / 10.5 ms | 534 / 543 ms |

Git Bash 集成测试覆盖含中文及空格的目录、Git、Vim 的备用屏幕、`less`、真彩色、中文双宽字符、OSC 7、滚动历史搜索、选区复制、终端网格缩放、Ctrl+C 和活动会话退出。

冷启动需要在重启后的首次运行采样，再按同样方式多次重启汇总。当前数据能够评价连续重开，Windows 11、重启后冷启动、跨屏 DPI、实际中文输入法候选窗和 Windows 11 贴靠布局仍待实机验证。

复测时可在 PowerShell 7 中运行 `scripts/benchmark.ps1`，使用 `-Executable` 指向解压后的程序。附加 `-Count 1 -Label cold-after-reboot` 可记录每次系统重启后的单次样本。运行 `scripts/compare-alacritty.ps1` 可进行同机对照。当前脚本向两端传入同一个 `-Bash` 可执行文件和探针脚本，并核对实际运行的 Bash 路径。
