[CmdletBinding(DefaultParameterSetName = 'Stream')]
param(
    [string]$Still = "$PSScriptRoot\..\build\Release\Still.exe",
    [string]$Alacritty = "$env:ProgramFiles\Alacritty\alacritty.exe",
    [string]$WindowsTerminal,
    [switch]$StillOnly,
    [string]$WindowsTerminalProfile,
    [string]$Shell,
    [ValidatePattern('^[1-9][0-9]{0,3},[1-9][0-9]{0,3}$')][string]$Size = '160,44',
    [switch]$IncludeSharedConpty,
    [ValidateRange(1, 100)][int]$Count = 10,
    [Parameter(ParameterSetName = 'Stream')]
    [ValidateRange(10, 200)][int]$Batches = 100,
    [Parameter(ParameterSetName = 'Stream')]
    [switch]$FullViewport,
    [Parameter(ParameterSetName = 'Stream')]
    [ValidateRange(0, 100)][int]$BatchDelayMs = 8,
    [Parameter(ParameterSetName = 'Stream')]
    [ValidateSet('Clear', 'Row')][string]$Marker = 'Row',
    [string]$OutputFile = '',
    [Parameter(ParameterSetName = 'Input', Mandatory)]
    [ValidateRange(1, 200)][int]$InputSamples
)

$ErrorActionPreference = 'Stop'
if ($InputSamples -and ![Environment]::Is64BitProcess) {
    throw 'Input latency measurement requires 64-bit PowerShell.'
}
$Project = Split-Path -Parent $PSScriptRoot
$Still = (Resolve-Path -LiteralPath $Still).Path
if ($StillOnly -and $IncludeSharedConpty) { throw '-IncludeSharedConpty requires Alacritty.' }
if (!$StillOnly) {
    if (!$WindowsTerminal) { $WindowsTerminal = (Get-Command wt.exe -CommandType Application -TotalCount 1 -ErrorAction Stop).Source }
    $Alacritty = (Resolve-Path -LiteralPath $Alacritty).Path
    $WindowsTerminal = (Resolve-Path -LiteralPath $WindowsTerminal).Path
}
. (Join-Path $PSScriptRoot 'benchmark-shell.ps1')
$Shell = Resolve-BenchmarkShell $Shell
$ExpectedGrid = $Size.Replace(',', 'x')
$TargetColumns, $TargetRows = $Size.Split(',') | ForEach-Object { [int]$_ }
if ($TargetColumns -le 96 -or $TargetColumns -gt 1000 -or $TargetRows -gt 1000 -or
    $TargetRows -lt 3 -or (!$InputSamples -and !$FullViewport -and $TargetRows -le 40)) {
    throw "The $ExpectedGrid grid is outside the bounds of the comparison workload."
}
$Workload = Join-Path $PSScriptRoot 'benchmark-workload.ps1'
$Work = Join-Path $Project ('build\compare-' + [Guid]::NewGuid().ToString('N'))
$LocalAppData = Join-Path $Work 'localappdata'
$StillConfig = Join-Path $LocalAppData 'Still'
$AlacrittyConfig = Join-Path $Work 'alacritty.toml'
New-Item -ItemType Directory -Path $StillConfig -Force | Out-Null
$ShellArguments = '-NoLogo -NoProfile -NoExit -ExecutionPolicy RemoteSigned -File "{0}"' -f $Workload
@"
version = 2
[font]
font = "Cascadia Mono"
font-size = 12
[window]
confirm-close-surface = "false"

[profiles.Benchmark]
executable = $(ConvertTo-Json -InputObject $Shell -Compress)
arguments = $(ConvertTo-Json -InputObject $ShellArguments -Compress)
"@ | Set-Content -LiteralPath (Join-Path $StillConfig 'config.toml') -Encoding utf8NoBOM
@"
[font]
normal = { family = "Cascadia Mono", style = "Regular" }
size = 12

[window]
dimensions = { columns = $TargetColumns, lines = $TargetRows }
"@ | Set-Content -LiteralPath $AlacrittyConfig -Encoding ASCII
$Display = @{ Monitor = [IntPtr]::Zero }

if ($IncludeSharedConpty) {
    $PinnedConpty = Get-Content -LiteralPath (Join-Path $Project 'conpty-dependency.json') -Raw | ConvertFrom-Json
    $StillDirectory = Split-Path -Parent $Still
    $SharedDirectory = Join-Path $Work 'alacritty-shared-conpty'
    New-Item -ItemType Directory -Path $SharedDirectory | Out-Null
    $SharedAlacritty = Join-Path $SharedDirectory 'alacritty.exe'
    Copy-Item -LiteralPath $Alacritty -Destination $SharedAlacritty
    $SharedDll = Join-Path $SharedDirectory 'conpty.dll'
    $SharedHost = Join-Path $SharedDirectory 'OpenConsole.exe'
    Copy-Item -LiteralPath (Join-Path $StillDirectory 'conpty.dll') -Destination $SharedDll
    Copy-Item -LiteralPath (Join-Path $StillDirectory 'OpenConsole.exe') -Destination $SharedHost
    if ((Get-FileHash -LiteralPath $SharedDll).Hash -ne $PinnedConpty.dllSha256 -or
        (Get-FileHash -LiteralPath $SharedHost).Hash -ne $PinnedConpty.hostSha256) {
        throw 'The shared Alacritty ConPTY files did not match the Still dependency pin.'
    }
}

if (!('TerminalBenchmarkDisplay' -as [type])) {
    Add-Type @'
using System;
using System.Runtime.InteropServices;

public static class TerminalBenchmarkDisplay {
    [StructLayout(LayoutKind.Sequential)]
    private struct Point { public int X, Y; }
    [StructLayout(LayoutKind.Sequential)]
    private struct Rect { public int Left, Top, Right, Bottom; }

    [DllImport("user32.dll")]
    public static extern IntPtr MonitorFromWindow(IntPtr window, uint flags);
    [DllImport("user32.dll")]
    private static extern bool SetWindowPos(IntPtr window, IntPtr insertAfter, int x, int y, int width, int height, uint flags);
    [DllImport("user32.dll")]
    private static extern bool GetClientRect(IntPtr window, out Rect rect);
    [DllImport("user32.dll")]
    private static extern bool ClientToScreen(IntPtr window, ref Point point);
    [DllImport("user32.dll")]
    private static extern IntPtr GetDC(IntPtr window);
    [DllImport("user32.dll")]
    private static extern int ReleaseDC(IntPtr window, IntPtr dc);
    [DllImport("user32.dll")]
    private static extern IntPtr WindowFromPoint(Point point);
    [DllImport("user32.dll")]
    private static extern IntPtr GetAncestor(IntPtr window, uint flags);
    [DllImport("gdi32.dll")]
    private static extern uint GetPixel(IntPtr dc, int x, int y);
    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool QueryProcessCycleTime(IntPtr process, out ulong cycles);

    public static bool KeepVisible(IntPtr window) {
        return SetWindowPos(window, new IntPtr(-1), 0, 0, 0, 0, 0x0013);
    }

    public static ulong CpuCycles(IntPtr process) {
        ulong cycles;
        if (!QueryProcessCycleTime(process, out cycles)) throw new System.ComponentModel.Win32Exception();
        return cycles;
    }

    [DllImport("user32.dll")]
    private static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")]
    public static extern bool SetForegroundWindow(IntPtr window);
    [DllImport("user32.dll", SetLastError = true)]
    private static extern uint SendInput(uint count, Input[] inputs, int size);

    // Win32 INPUT with the KEYBDINPUT fields used here, padded to the x64 union size.
    [StructLayout(LayoutKind.Explicit, Size = 40)]
    private struct Input {
        [FieldOffset(0)] public uint Type;
        [FieldOffset(8)] public ushort Key;
        [FieldOffset(12)] public uint Flags;
    }
    private static readonly Input[] F8 = {
        new Input { Type = 1, Key = 0x77 },
        new Input { Type = 1, Key = 0x77, Flags = 2 }
    };

    public static double MeasureInput(IntPtr window, bool green) {
        if (!MarkerVisible(window, !green) || GetForegroundWindow() != window)
            throw new InvalidOperationException("The input window lost focus or its previous marker.");
        int size = Marshal.SizeOf<Input>();
        var timer = System.Diagnostics.Stopwatch.StartNew();
        if (SendInput(2, F8, size) != 2)
            throw new System.ComponentModel.Win32Exception();
        do {
            if (GetForegroundWindow() != window) throw new InvalidOperationException("Input focus changed.");
            if (MarkerVisible(window, green)) return Math.Round(timer.Elapsed.TotalMilliseconds, 3);
            System.Threading.Thread.SpinWait(1000);
        } while (timer.Elapsed.TotalSeconds < 3);
        throw new TimeoutException("No matching desktop marker after F8.");
    }

    public static bool EndMarkerVisible(IntPtr window) { return MarkerVisible(window, true); }

    public static bool MarkerVisible(IntPtr window, bool green) {
        Rect rect;
        if (!GetClientRect(window, out rect) || rect.Right < 16 || rect.Bottom < 16) return false;
        var point = new Point { X = rect.Right / 2, Y = rect.Bottom / 2 };
        if (!ClientToScreen(window, ref point) || GetAncestor(WindowFromPoint(point), 2) != window) return false;
        IntPtr dc = GetDC(IntPtr.Zero);
        if (dc == IntPtr.Zero) return false;
        try {
            uint pixel = GetPixel(dc, point.X, point.Y);
            return Math.Abs((int)(pixel & 255) - (green ? 17 : 243)) <= 4 &&
                   Math.Abs((int)((pixel >> 8) & 255) - (green ? 243 : 17)) <= 4 &&
                   Math.Abs((int)((pixel >> 16) & 255) - 89) <= 4;
        }
        finally { ReleaseDC(IntPtr.Zero, dc); }
    }
}
'@
}

. (Join-Path $PSScriptRoot 'benchmark-statistics.ps1')

function Invoke-Comparison([string]$App, [int]$Index, [int]$Attempt) {
    $Run = Join-Path $Work "$App-$Index-$Attempt"
    $Ready = "$Run.ready"
    $Gate = "$Run.go"
    $Probe = "$Run.probe"
    $GridFile = "$Run.grid"
    $Requests = "$Run.requests"
    $Launch = if ($App -like 'Alacritty*') {
        $Arguments = '--config-file "{0}" --working-directory "{1}" -e "{2}" {3}' -f $AlacrittyConfig, $Work, $Shell, $ShellArguments
        $Executable = if ($App -eq 'AlacrittySharedConpty') { $SharedAlacritty } else { $Alacritty }
        [Diagnostics.ProcessStartInfo]::new($Executable, $Arguments)
    } elseif ($App -eq 'WindowsTerminal') {
        if (Get-Process -Name WindowsTerminal -ErrorAction SilentlyContinue) {
            throw 'Close Windows Terminal before benchmarking so its process CPU and memory are isolated.'
        }
        $ProfileArgument = if ($WindowsTerminalProfile) { '-p "{0}"' -f $WindowsTerminalProfile }
        $Arguments = '--window new --size {0} new-tab --inheritEnvironment {1} -d "{2}" "{3}" {4}' -f
            $Size, $ProfileArgument, $Work, $Shell, $ShellArguments
        [Diagnostics.ProcessStartInfo]::new($WindowsTerminal, $Arguments)
    } else {
        [Diagnostics.ProcessStartInfo]::new($Still, ('--size {0} --profile Benchmark --working-directory "{1}"' -f $Size, $Work))
    }
    $Launch.UseShellExecute = $false
    $Launch.WorkingDirectory = $Work
    $Launch.EnvironmentVariables.Remove('STILL_BENCH_LOG')
    $Launch.EnvironmentVariables.Remove('STILL_FORCE_WARP')
    if ($App -eq 'StillWarp') { $Launch.EnvironmentVariables['STILL_FORCE_WARP'] = '1' }
    if ($App -like 'Still*') { $Launch.EnvironmentVariables['LOCALAPPDATA'] = $LocalAppData }
    $Launch.EnvironmentVariables['STILL_BENCH_SCENARIO'] = if ($InputSamples) { 'Input' } else { 'Stream' }
    $Launch.EnvironmentVariables['STILL_BENCH_READY'] = $Ready
    $Launch.EnvironmentVariables['STILL_BENCH_GATE'] = $Gate
    $Launch.EnvironmentVariables['STILL_BENCH_GRID_PROBE'] = $Probe
    $Launch.EnvironmentVariables['STILL_BENCH_GRID_REPORT'] = $GridFile
    $Launch.EnvironmentVariables['STILL_BENCH_REQUESTS'] = $Requests
    $Launch.EnvironmentVariables['STILL_BENCH_UPDATES'] = [string]$Batches
    $Launch.EnvironmentVariables['STILL_BENCH_SCROLL_ROWS'] = if ($FullViewport) { '0' } else { '40' }
    $Launch.EnvironmentVariables['STILL_BENCH_BATCH_DELAY_MS'] = [string]$BatchDelayMs
    $Launch.EnvironmentVariables['STILL_BENCH_MARKER'] = $Marker
    $Start = [Diagnostics.Stopwatch]::GetTimestamp()
    $Launcher = [Diagnostics.Process]::Start($Launch)
    $Process = if ($App -ne 'WindowsTerminal') { $Launcher }
    try {
        $Deadline = [Diagnostics.Stopwatch]::StartNew()
        $Shown = 0L
        $ShellReady = $null
        do {
            if (!$Process) { $Process = Get-Process -Name WindowsTerminal -ErrorAction SilentlyContinue }
            if ($Process -and !$Shown) {
                $Process.Refresh()
                $Window = $Process.MainWindowHandle
                if ($Window) { $Shown = [Diagnostics.Stopwatch]::GetTimestamp() }
            }
            if (!$ShellReady) { $ShellReady = Read-BenchmarkReady $Ready }
            if (!$Shown -or !$ShellReady) { Start-Sleep -Milliseconds 5 }
        } until (($Shown -and $ShellReady) -or $Process.HasExited -or $Deadline.Elapsed.TotalSeconds -ge 15)
        if (!$Shown -or !$ShellReady) { throw "$App did not open a window and start PowerShell 7. Files: $Run" }
        if ($ShellReady.Grid -ne $ExpectedGrid) {
            throw "$App started at $($ShellReady.Grid); expected $ExpectedGrid. Files: $Run"
        }
        $Process.Refresh()
        $Window = $Process.MainWindowHandle
        if (!$Window) { throw "Could not find the $App window." }
        if ($App -eq 'AlacrittySharedConpty') {
            if ($SharedDll -notin @($Process.Modules.FileName) -or
                $SharedHost -notin @(Get-Process -Name OpenConsole -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Path)) {
                throw "Alacritty did not load the shared ConPTY DLL and host. Files: $Run"
            }
        }
        if (![TerminalBenchmarkDisplay]::KeepVisible($Window)) { throw "Could not keep $App visible." }
        Start-Sleep -Milliseconds 250
        $Monitor = [TerminalBenchmarkDisplay]::MonitorFromWindow($Window, 0)
        if ($Monitor -eq [IntPtr]::Zero -or ($Display.Monitor -ne [IntPtr]::Zero -and $Monitor -ne $Display.Monitor)) {
            throw "$App did not open on the benchmark monitor."
        }
        $Display.Monitor = $Monitor
        [IO.File]::WriteAllText($Probe, '')
        $Deadline.Restart()
        do {
            $ActualGrid = Get-Content -LiteralPath $GridFile -Raw -ErrorAction SilentlyContinue
            if ($ActualGrid -match '^(\d+) (\d+)$') { break }
            Start-Sleep -Milliseconds 5
        } until ($Process.HasExited -or $Deadline.Elapsed.TotalSeconds -ge 5)
        if ($ActualGrid -notmatch '^(\d+) (\d+)$') { throw "$App did not report its grid. Files: $Run" }
        $Columns, $Rows = [int]$Matches[1], [int]$Matches[2]
        if ($Columns -ne $TargetColumns -or $Rows -ne $TargetRows) {
            throw "$App reported ${Columns}x${Rows}; expected $ExpectedGrid. Files: $Run"
        }
        if ($InputSamples) {
            [void][TerminalBenchmarkDisplay]::SetForegroundWindow($Window)
            [IO.File]::WriteAllText($Gate, '')
            $Deadline.Restart()
            while (![TerminalBenchmarkDisplay]::MarkerVisible($Window, $false)) {
                if ($Deadline.Elapsed.TotalSeconds -ge 5) { throw "No initial input marker in $App." }
                Start-Sleep -Milliseconds 5
            }
            $Times = @(for ($Key = -2; $Key -lt $InputSamples; $Key++) {
                Start-Sleep -Milliseconds (Get-Random -Minimum 100 -Maximum 151)
                $Ms = [TerminalBenchmarkDisplay]::MeasureInput($Window, ($Key % 2 -eq 0))
                if ($Key -ge 0) { $Ms }
            })
            return [pscustomobject]@{
                App = $App
                Grid = $ExpectedGrid
                ShellVersion = $ShellReady.Version
                InputToVisibleMs = $Times
            }
        }
        if ([TerminalBenchmarkDisplay]::EndMarkerVisible($Window)) { throw "The end-marker color is already visible in $App." }

        $Process.Refresh()
        $CpuBefore = [TerminalBenchmarkDisplay]::CpuCycles($Process.Handle)
        [IO.File]::WriteAllText($Gate, '')
        $Visible = 0L
        $Deadline.Restart()
        do {
            if ([TerminalBenchmarkDisplay]::EndMarkerVisible($Window)) {
                $Visible = [Diagnostics.Stopwatch]::GetTimestamp()
                break
            }
            Start-Sleep -Milliseconds 5
        } until ($Process.HasExited -or $Deadline.Elapsed.TotalSeconds -ge 30)
        if (!$Visible) {
            if (!$Process.HasExited -and [IO.File]::Exists($Requests) -and $Attempt -lt 3) {
                Write-Warning "The desktop missed the end marker in $App. Retrying. Files: $Run"
                return
            }
            throw "The desktop end marker was not visible in $App. Keep the benchmark window unobstructed. Files: $Run"
        }
        $Process.Refresh()
        $Cycles = [TerminalBenchmarkDisplay]::CpuCycles($Process.Handle) - $CpuBefore
        $WorkingSetMiB = [math]::Round($Process.WorkingSet64 / 1MB, 1)
        $Deadline.Restart()
        while (![IO.File]::Exists($Requests) -and $Deadline.Elapsed.TotalSeconds -lt 2) { Start-Sleep -Milliseconds 5 }
        $Line = [IO.File]::ReadAllText($Requests)
        if ($Line -notmatch '^(\d+) (\d+) (\d+) (\d+)$') { throw "Invalid workload timing file: $Requests" }
        if ([int]$Matches[1] -ne $Columns -or [int]$Matches[2] -ne $Rows) {
            throw "$App changed its grid after the preflight check. Files: $Run"
        }
        $StreamStart, $MarkerWrite = [long]$Matches[3], [long]$Matches[4]
        if ($Visible -lt $MarkerWrite -or $MarkerWrite -le $StreamStart) { throw "Invalid desktop marker ordering in $App." }
        $Elapsed = Convert-Ms ($Visible - $StreamStart)
        [pscustomobject]@{
            App = $App
            Attempt = $Attempt
            ShellVersion = $ShellReady.Version
            ShellHome = $ShellReady.Home
            WindowHandleMs = Convert-Ms ($Shown - $Start)
            ShellReadyMs = Convert-Ms ($ShellReady.Tick - $Start)
            Grid = "${Columns}x${Rows}"
            StreamToVisibleMs = $Elapsed
            ShellOutputMs = Convert-Ms ($MarkerWrite - $StreamStart)
            LinesPerSecond = [math]::Round(120000.0 * $Batches / $Elapsed, 2)
            FinalWriteToVisibleMs = Convert-Ms ($Visible - $MarkerWrite)
            TerminalMillionCpuCycles = [math]::Round($Cycles / 1e6, 2)
            WorkingSetMiB = $WorkingSetMiB
        }
    } finally {
        try {
            if ($Process -and !$Process.HasExited) {
                [void]$Process.CloseMainWindow()
                if (!$Process.WaitForExit(5000)) {
                    if ($App -ne 'WindowsTerminal') { $Process.Kill() }
                    throw "$App did not shut down cleanly."
                }
            }
        } finally {
            if ($Process -and $Process -ne $Launcher) { $Process.Dispose() }
            $Launcher.Dispose()
        }
    }
}

$Apps = 'StillHardware', 'StillWarp'
if (!$StillOnly) { $Apps += 'Alacritty', 'WindowsTerminal' }
if ($IncludeSharedConpty) { $Apps += 'AlacrittySharedConpty' }
$Samples = @(for ($Index = 0; $Index -lt $Count; $Index++) {
    for ($Offset = 0; $Offset -lt $Apps.Count; $Offset++) {
        $App = $Apps[($Index + $Offset) % $Apps.Count]
        Write-Verbose "$App ($($Index + 1)/$Count)"
        for ($Attempt = 1; $Attempt -le 3; $Attempt++) {
            $Sample = Invoke-Comparison $App ($Index + 1) $Attempt
            if ($Sample) { $Sample; break }
        }
    }
})
$Summary = @(foreach ($Group in ($Samples | Group-Object App)) {
    $Runs = $Group.Group
    if ($InputSamples) {
        $Times = @($Runs | ForEach-Object InputToVisibleMs)
        [pscustomobject]@{
            App = $Group.Name
            Runs = $Runs.Count
            Samples = $Times.Count
            InputToVisibleMedianMs = Get-Percentile $Times 0.5
            InputToVisibleP95Ms = Get-Percentile $Times 0.95
            InputToVisibleP99Ms = Get-Percentile $Times 0.99
        }
        continue
    }
    [pscustomobject]@{
        App = $Group.Name
        Runs = $Runs.Count
        MarkerRetries = ($Runs | ForEach-Object { $_.Attempt - 1 } | Measure-Object -Sum).Sum
        Grid = @($Runs.Grid | Sort-Object -Unique)
        WindowHandleMedianMs = Get-Percentile $Runs.WindowHandleMs 0.5
        ShellReadyMedianMs = Get-Percentile $Runs.ShellReadyMs 0.5
        LinesPerSecondMedian = Get-Percentile $Runs.LinesPerSecond 0.5
        StreamToVisibleMedianMs = Get-Percentile $Runs.StreamToVisibleMs 0.5
        FinalWriteToVisibleMedianMs = Get-Percentile $Runs.FinalWriteToVisibleMs 0.5
        FinalWriteToVisibleP95Ms = Get-Percentile $Runs.FinalWriteToVisibleMs 0.95
        TerminalMillionCpuCyclesMedian = Get-Percentile $Runs.TerminalMillionCpuCycles 0.5
        WorkingSetMedianMiB = Get-Percentile $Runs.WorkingSetMiB 0.5
    }
})
$Report = [ordered]@{
    Shell = $Shell
    Grid = $ExpectedGrid
    SharedConptyVersion = $PinnedConpty.version
    ArtifactDirectory = $Work
    Summary = $Summary
    Samples = $Samples
}
if ($InputSamples) {
    $Report.InputSamplesPerRun = $InputSamples
} else {
    $Report.LinesPerRun = 120 * $Batches
    $Report.BatchDelayMs = $BatchDelayMs
    $Report.Marker = $Marker
    $Report.ScrollRegion = if ($FullViewport) { 'Full viewport' } else { '40 rows' }
}
$Json = $Report | ConvertTo-Json -Depth 4
if ($OutputFile) { Set-Content -LiteralPath $OutputFile -Value $Json -Encoding UTF8 }
else { $Json }
