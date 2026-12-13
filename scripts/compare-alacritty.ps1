[CmdletBinding()]
param(
    [string]$Still = "$PSScriptRoot\..\build\Release\Still.exe",
    [string]$Alacritty = "$env:ProgramFiles\Alacritty\alacritty.exe",
    [ValidateRange(1, 30)][int]$Count = 10,
    [ValidateRange(10, 200)][int]$Batches = 100,
    [switch]$FullViewport,
    [ValidateRange(0, 100)][int]$BatchDelayMs = 8,
    [ValidateSet('Clear', 'Row')][string]$Marker = 'Clear',
    [string]$OutputFile = ''
)

$ErrorActionPreference = 'Stop'
$Project = Split-Path -Parent $PSScriptRoot
$Still = (Resolve-Path -LiteralPath $Still).Path
$Alacritty = (Resolve-Path -LiteralPath $Alacritty).Path
$Shell = Join-Path ([Environment]::SystemDirectory) 'WindowsPowerShell\v1.0\powershell.exe'
$Workload = Join-Path $PSScriptRoot 'benchmark-workload.ps1'
$Frequency = [Diagnostics.Stopwatch]::Frequency
$Work = Join-Path $Project ('build\compare-' + [Guid]::NewGuid().ToString('N'))
$LocalAppData = Join-Path $Work 'localappdata'
$StillConfig = Join-Path $LocalAppData 'Still Terminal'
$AlacrittyConfig = Join-Path $Work 'alacritty.toml'
New-Item -ItemType Directory -Path $StillConfig -Force | Out-Null
$ShellArguments = '-NoLogo -NoProfile -NoExit -ExecutionPolicy RemoteSigned -File "{0}"' -f $Workload
@"
[terminal]
font=Consolas
font-size=12
confirm-close-surface=false

[profile:Benchmark]
executable=$Shell
arguments=$ShellArguments
"@ | Set-Content -LiteralPath (Join-Path $StillConfig 'config.ini') -Encoding Unicode
@'
[font]
normal = { family = "Consolas", style = "Regular" }
size = 12
'@ | Set-Content -LiteralPath $AlacrittyConfig -Encoding ASCII
$Grid = @{ Columns = 0; Rows = 0; Monitor = [IntPtr]::Zero }

if (!('TerminalBenchmarkDisplay' -as [type])) {
    Add-Type @'
using System;
using System.Runtime.InteropServices;

public static class TerminalBenchmarkDisplay {
    [StructLayout(LayoutKind.Sequential)]
    private struct Point { public int X, Y; }
    [StructLayout(LayoutKind.Sequential)]
    private struct Rect { public int Left, Top, Right, Bottom; }

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool PostMessageW(IntPtr window, uint message, UIntPtr wparam, IntPtr lparam);
    [DllImport("user32.dll")]
    public static extern bool IsZoomed(IntPtr window);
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

    public static bool Maximize(IntPtr window) {
        return IsZoomed(window) || PostMessageW(window, 0x0112, new UIntPtr(0xF030), IntPtr.Zero);
    }

    public static bool KeepVisible(IntPtr window) {
        return SetWindowPos(window, new IntPtr(-1), 0, 0, 0, 0, 0x0013);
    }

    public static ulong CpuCycles(IntPtr process) {
        ulong cycles;
        if (!QueryProcessCycleTime(process, out cycles)) throw new System.ComponentModel.Win32Exception();
        return cycles;
    }

    public static bool EndMarkerVisible(IntPtr window) {
        Rect rect;
        if (!GetClientRect(window, out rect) || rect.Right < 16 || rect.Bottom < 16) return false;
        var point = new Point { X = rect.Right / 2, Y = rect.Bottom / 2 };
        if (!ClientToScreen(window, ref point) || GetAncestor(WindowFromPoint(point), 2) != window) return false;
        IntPtr dc = GetDC(IntPtr.Zero);
        if (dc == IntPtr.Zero) return false;
        try {
            uint pixel = GetPixel(dc, point.X, point.Y);
            return Math.Abs((int)(pixel & 255) - 17) <= 4 &&
                   Math.Abs((int)((pixel >> 8) & 255) - 243) <= 4 &&
                   Math.Abs((int)((pixel >> 16) & 255) - 89) <= 4;
        }
        finally { ReleaseDC(IntPtr.Zero, dc); }
    }
}
'@
}

function Convert-Ms([long]$Ticks) { [math]::Round($Ticks * 1000.0 / $Frequency, 3) }

function Get-Percentile($Values, [double]$P) {
    $Sorted = @($Values | Sort-Object)
    if ($P -eq 0.5 -and $Sorted.Count % 2 -eq 0) {
        return [math]::Round(($Sorted[$Sorted.Count / 2 - 1] + $Sorted[$Sorted.Count / 2]) / 2, 3)
    }
    return $Sorted[[int][math]::Ceiling($P * $Sorted.Count) - 1]
}

function Invoke-Comparison([string]$App, [int]$Index, [int]$Attempt) {
    $Run = Join-Path $Work "$App-$Index-$Attempt"
    $Ready = "$Run.ready"
    $Gate = "$Run.go"
    $Probe = "$Run.probe"
    $GridFile = "$Run.grid"
    $Requests = "$Run.requests"
    $Launch = if ($App -eq 'Alacritty') {
        $Arguments = '--config-file "{0}" --working-directory "{1}" -e "{2}" {3}' -f $AlacrittyConfig, $Work, $Shell, $ShellArguments
        [Diagnostics.ProcessStartInfo]::new($Alacritty, $Arguments)
    } else {
        [Diagnostics.ProcessStartInfo]::new($Still, ('--profile Benchmark --working-directory "{0}"' -f $Work))
    }
    $Launch.UseShellExecute = $false
    $Launch.WorkingDirectory = $Work
    $Launch.EnvironmentVariables.Remove('STILL_BENCH_LOG')
    $Launch.EnvironmentVariables.Remove('STILL_FORCE_WARP')
    if ($App -eq 'StillWarp') { $Launch.EnvironmentVariables['STILL_FORCE_WARP'] = '1' }
    $Launch.EnvironmentVariables['LOCALAPPDATA'] = $LocalAppData
    $Launch.EnvironmentVariables['STILL_BENCH_SCENARIO'] = 'Stream'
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
    $Process = [Diagnostics.Process]::Start($Launch)
    try {
        $Deadline = [Diagnostics.Stopwatch]::StartNew()
        $Shown = 0L
        $ShellReady = 0L
        do {
            if (!$Shown) {
                $Process.Refresh()
                $Window = $Process.MainWindowHandle
                if ($Window) { $Shown = [Diagnostics.Stopwatch]::GetTimestamp() }
            }
            if (!$ShellReady -and [IO.File]::Exists($Ready)) {
                $ReadyMarker = Get-Content -LiteralPath $Ready -Raw -ErrorAction SilentlyContinue
                if ($ReadyMarker -match '^(\d+) (5\.1\.[\d.]+)$') {
                    $ShellReady = [long]$Matches[1]
                    $ShellVersion = $Matches[2]
                }
            }
            if (!$Shown -or !$ShellReady) { Start-Sleep -Milliseconds 5 }
        } until (($Shown -and $ShellReady) -or $Process.HasExited -or $Deadline.Elapsed.TotalSeconds -ge 15)
        if (!$Shown -or !$ShellReady) { throw "$App did not open a window and start Windows PowerShell 5.1. Files: $Run" }
        $Process.Refresh()
        $Window = $Process.MainWindowHandle
        if (!$Window) { throw "Could not find the $App window." }
        if ($App -ne 'Alacritty') {
            if (![TerminalBenchmarkDisplay]::Maximize($Window)) { throw "Could not maximize $App." }
            $Deadline.Restart()
            do { Start-Sleep -Milliseconds 20 }
            until ([TerminalBenchmarkDisplay]::IsZoomed($Window) -or $Process.HasExited -or $Deadline.Elapsed.TotalSeconds -ge 5)
            if (![TerminalBenchmarkDisplay]::IsZoomed($Window)) { throw "Could not maximize $App." }
        }
        if (![TerminalBenchmarkDisplay]::KeepVisible($Window)) { throw "Could not keep $App visible." }
        Start-Sleep -Milliseconds 250
        $Monitor = [TerminalBenchmarkDisplay]::MonitorFromWindow($Window, 0)
        if ($Monitor -eq [IntPtr]::Zero -or ($Grid.Columns -and $Monitor -ne $Grid.Monitor)) {
            throw "$App did not open on the benchmark monitor."
        }
        [IO.File]::WriteAllText($Probe, '')
        $Deadline.Restart()
        do {
            $ActualGrid = Get-Content -LiteralPath $GridFile -Raw -ErrorAction SilentlyContinue
            if ($ActualGrid -match '^(\d+) (\d+)$') { break }
            Start-Sleep -Milliseconds 5
        } until ($Process.HasExited -or $Deadline.Elapsed.TotalSeconds -ge 5)
        if ($ActualGrid -notmatch '^(\d+) (\d+)$') { throw "$App did not report its grid. Files: $Run" }
        $Columns, $Rows = [int]$Matches[1], [int]$Matches[2]
        if ($Columns -le 96 -or $Rows -lt 3 -or (!$FullViewport -and $Rows -lt 40)) {
            throw "The ${Columns}x${Rows} grid is too small for the streaming workload."
        }
        if (!$Grid.Columns) {
            $Grid.Columns, $Grid.Rows, $Grid.Monitor = $Columns, $Rows, $Monitor
            Add-Content -LiteralPath $AlacrittyConfig -Encoding ASCII -Value @"

[window]
dimensions = { columns = $Columns, lines = $Rows }
"@
        }
        if ($Columns -ne $Grid.Columns -or $Rows -ne $Grid.Rows) {
            throw "$App reported ${Columns}x${Rows}; expected $($Grid.Columns)x$($Grid.Rows). Files: $Run"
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
            ShellVersion = $ShellVersion
            WindowHandleMs = Convert-Ms ($Shown - $Start)
            ShellReadyMs = Convert-Ms ($ShellReady - $Start)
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
            if (!$Process.HasExited) {
                [void]$Process.CloseMainWindow()
                if (!$Process.WaitForExit(5000)) {
                    $Process.Kill()
                    throw "$App did not shut down cleanly."
                }
            }
        } finally {
            $Process.Dispose()
        }
    }
}

$Apps = 'StillHardware', 'StillWarp', 'Alacritty'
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
    [pscustomobject]@{
        App = $Group.Name
        Runs = $Runs.Count
        MarkerRetries = ($Runs | ForEach-Object { $_.Attempt - 1 } | Measure-Object -Sum).Sum
        Grid = @($Runs.Grid | Sort-Object -Unique)
        WindowHandleMedianMs = Get-Percentile $Runs.WindowHandleMs 0.5
        ShellReadyMedianMs = Get-Percentile $Runs.ShellReadyMs 0.5
        LinesPerSecondMedian = Get-Percentile $Runs.LinesPerSecond 0.5
        StreamToVisibleMedianMs = Get-Percentile $Runs.StreamToVisibleMs 0.5
        FinalWriteToVisibleP95Ms = Get-Percentile $Runs.FinalWriteToVisibleMs 0.95
        TerminalMillionCpuCyclesMedian = Get-Percentile $Runs.TerminalMillionCpuCycles 0.5
        WorkingSetMedianMiB = Get-Percentile $Runs.WorkingSetMiB 0.5
    }
})
$Json = [pscustomobject]@{
    Shell = $Shell
    LinesPerRun = 120 * $Batches
    BatchDelayMs = $BatchDelayMs
    Marker = $Marker
    Grid = "$($Grid.Columns)x$($Grid.Rows)"
    ScrollRegion = if ($FullViewport) { 'Full viewport' } else { '40 rows' }
    ArtifactDirectory = $Work
    Summary = $Summary
    Samples = $Samples
} | ConvertTo-Json -Depth 4
if ($OutputFile) { Set-Content -LiteralPath $OutputFile -Value $Json -Encoding UTF8 }
else { $Json }
