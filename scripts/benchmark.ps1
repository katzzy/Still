[CmdletBinding()]
param(
    [string]$Executable = '',
    [ValidateRange(1, 50)][int]$Count = 10,
    [ValidateRange(10, 500)][int]$Updates = 60,
    [ValidateSet('Startup', 'Sparse', 'Full', 'Scroll', 'SmallScroll')][string[]]$Scenario = @('Startup', 'Sparse', 'Full', 'Scroll'),
    [ValidateSet('Both', 'Hardware', 'Warp')][string]$Backend = 'Both',
    [switch]$TraceStages,
    [string]$OutputFile = ''
)

$ErrorActionPreference = 'Stop'
$Project = Split-Path -Parent $PSScriptRoot
if (!$Executable) { $Executable = Join-Path $Project 'build\Release\Still.exe' }
$Executable = (Resolve-Path -LiteralPath $Executable).Path
$Frequency = [Diagnostics.Stopwatch]::Frequency
$Shell = Join-Path ([Environment]::SystemDirectory) 'WindowsPowerShell\v1.0\powershell.exe'
$Workload = Join-Path $PSScriptRoot 'benchmark-workload.ps1'
if (@($Scenario | Where-Object { $_ -ne 'Startup' }).Count -and !('StillBenchmarkWindow' -as [type])) {
    Add-Type @'
using System;
using System.Runtime.InteropServices;

public static class StillBenchmarkWindow {
    [DllImport("user32.dll")]
    public static extern bool ShowWindowAsync(IntPtr window, int command);

    [DllImport("user32.dll")]
    public static extern bool IsZoomed(IntPtr window);
}
'@
}
$Work = Join-Path $Project ('build\benchmark-' + [Guid]::NewGuid().ToString('N'))
$LocalAppData = Join-Path $Work 'localappdata'
$Config = Join-Path $LocalAppData 'Still Terminal'
New-Item -ItemType Directory -Path $Config -Force | Out-Null
@"
[terminal]
confirm-close-surface=false

[profile:Benchmark]
executable=$Shell
arguments=-NoLogo -NoProfile -NoExit -ExecutionPolicy RemoteSigned -File "$Workload"
"@ | Set-Content -LiteralPath (Join-Path $Config 'config.ini') -Encoding Unicode

function Get-Events([string]$Path) {
    if (!(Test-Path -LiteralPath $Path)) { return }
    foreach ($Line in (Get-Content -LiteralPath $Path -ErrorAction SilentlyContinue)) {
        if ($Line -match '^([a-z0-9-]+) (\d+)$') {
            [pscustomobject]@{ Name = $Matches[1]; Tick = [long]$Matches[2] }
        }
    }
}

function Convert-Ms([long]$Ticks) { [math]::Round($Ticks * 1000.0 / $Frequency, 3) }

function Get-Percentile($Values, [double]$P) {
    $Sorted = @($Values | Sort-Object)
    if (!$Sorted.Count) { return $null }
    if ($P -eq 0.5 -and $Sorted.Count % 2 -eq 0) {
        return [math]::Round(($Sorted[$Sorted.Count / 2 - 1] + $Sorted[$Sorted.Count / 2]) / 2, 3)
    }
    return $Sorted[[int][math]::Ceiling($P * $Sorted.Count) - 1]
}

function Invoke-Sample([string]$Mode, [string]$Renderer, [int]$Index) {
    $Run = Join-Path $Work "$Mode-$Renderer-$Index"
    $Log = "$Run.log"
    $Gate = "$Run.go"
    $RequestFile = "$Run.requests"
    $Launch = [Diagnostics.ProcessStartInfo]::new($Executable, '--profile Benchmark')
    $Launch.UseShellExecute = $false
    $Launch.WorkingDirectory = Split-Path -Parent $Executable
    $Launch.EnvironmentVariables['LOCALAPPDATA'] = $LocalAppData
    $Launch.EnvironmentVariables['STILL_BENCH_LOG'] = $Log
    $Launch.EnvironmentVariables.Remove('STILL_BENCH_STAGES')
    if ($TraceStages -and $Mode -ne 'Startup') { $Launch.EnvironmentVariables['STILL_BENCH_STAGES'] = '1' }
    $Launch.EnvironmentVariables['STILL_BENCH_SCENARIO'] = $Mode
    $Launch.EnvironmentVariables['STILL_BENCH_GATE'] = $Gate
    $Launch.EnvironmentVariables['STILL_BENCH_REQUESTS'] = $RequestFile
    $Launch.EnvironmentVariables['STILL_BENCH_UPDATES'] = [string]$Updates
    $Launch.EnvironmentVariables.Remove('STILL_FORCE_WARP')
    if ($Renderer -eq 'Warp') { $Launch.EnvironmentVariables['STILL_FORCE_WARP'] = '1' }
    $Started = [Diagnostics.Stopwatch]::GetTimestamp()
    $Process = [Diagnostics.Process]::Start($Launch)
    try {
        $Deadline = [Diagnostics.Stopwatch]::StartNew()
        do {
            Start-Sleep -Milliseconds 35
            $Events = @(Get-Events $Log)
            $Frame = $Events | Where-Object Name -like 'frame-*' | Select-Object -First 1
            $Ready = $Events | Where-Object Name -eq 'shell-ready' | Select-Object -First 1
        } until (($Frame -and $Ready) -or $Process.HasExited -or $Deadline.Elapsed.TotalSeconds -ge 15)
        if (!$Frame -or !$Ready -or $Frame.Name -ne "frame-$Renderer") {
            throw "Launch $Run did not reach its expected startup milestones and backend. Log: $Log"
        }
        if ($Mode -ne 'Startup') {
            $Process.Refresh()
            $Window = $Process.MainWindowHandle
            if (!$Window -or ![StillBenchmarkWindow]::ShowWindowAsync($Window, 3)) {
                throw "Cannot maximize the benchmark window for $Run."
            }
            $Deadline.Restart()
            do {
                Start-Sleep -Milliseconds 35
            } until ([StillBenchmarkWindow]::IsZoomed($Window) -or $Process.HasExited -or $Deadline.Elapsed.TotalSeconds -ge 5)
            if (![StillBenchmarkWindow]::IsZoomed($Window)) { throw "The benchmark window failed to maximize for $Run." }
            Start-Sleep -Milliseconds 200
            [IO.File]::WriteAllText($Gate, '')
            $Deadline.Restart()
            do {
                Start-Sleep -Milliseconds 100
                $Events = @(Get-Events $Log)
                $End = $Events | Where-Object Name -eq 'stress-end' | Select-Object -First 1
            } until ($End -or $Process.HasExited -or $Deadline.Elapsed.TotalSeconds -ge 45)
            if (!$End) { throw "Launch $Run did not complete the workload. Log: $Log" }
        }
    } finally {
        try {
            if (!$Process.HasExited) {
                [void]$Process.CloseMainWindow()
                if (!$Process.WaitForExit(5000)) {
                    $Process.Kill()
                    throw "Launch $Run did not exit cleanly."
                }
            }
        } finally {
            $Process.Dispose()
        }
    }

    $Events = @(Get-Events $Log)
    if ($Events | Where-Object Name -eq 'dropped') { throw "Launch $Run dropped benchmark events." }
    $Entry = $Events | Where-Object Name -eq 'entry' | Select-Object -First 1
    if (!$Entry) { throw "Launch $Run did not record its entry point." }
    $Sample = [ordered]@{
        Scenario = $Mode
        Backend = $Renderer
        FirstFrameMs = Convert-Ms ($Frame.Tick - $Started)
        EntryToFirstFrameMs = Convert-Ms ($Frame.Tick - $Entry.Tick)
        ShellReadyMs = Convert-Ms ($Ready.Tick - $Started)
    }
    if ($Mode -eq 'Startup') { return [pscustomobject]$Sample }

    $RequestLines = [IO.File]::ReadAllLines($RequestFile)
    $Columns, $Rows = @($RequestLines[0].Split(' ') | ForEach-Object { [int]$_ })
    $Requests = @($RequestLines | Select-Object -Skip 1 | ForEach-Object { [long]$_ })
    $Presented = @(foreach ($Event in $Events) {
        if ($Event.Name -match '^workload-frame-(\d+)-(\d+)$') {
            [pscustomobject]@{ Index = [int]$Matches[1]; CpuCycles = [long]$Matches[2]; Tick = $Event.Tick }
        }
    })
    if ($Requests.Count -ne ($Updates + 1) -or $Presented.Count -ne $Requests.Count) {
        throw "Launch $Run did not present all $Updates updates and the warm-up frame."
    }
    $Sample.UpdateLatencyMs = @(for ($Update = 1; $Update -le $Updates; $Update++) {
        if ($Presented[$Update].Index -ne $Update -or $Presented[$Update].Tick -lt $Requests[$Update]) {
            throw "Launch $Run has an invalid presentation record for update $Update."
        }
        Convert-Ms ($Presented[$Update].Tick - $Requests[$Update])
    })
    $Sample.PresentIntervalsMs = @(for ($Update = 2; $Update -le $Updates; $Update++) {
        Convert-Ms ($Presented[$Update].Tick - $Presented[$Update - 1].Tick)
    })
    if ($TraceStages) {
        $OutputStages = @{}
        $UiStages = @{}
        $TimerEvents = @(foreach ($Event in $Events) {
            if ($Event.Name -match '^workload-output-(\d+)-(\d+)-(\d+)$') {
                $OutputStages[[int]$Matches[1]] = [long]$Matches[2], [long]$Matches[3]
            } elseif ($Event.Name -match '^workload-ui-(\d+)-(\d+)-(\d+)-(\d+)-(\d+)-(\d+)$') {
                $UiStages[[int]$Matches[1]] = 2..6 | ForEach-Object { [long]$Matches[$_] }
            } elseif ($Event.Name -in 'workload-timer-armed', 'workload-timer-fired') { $Event }
        })
        $Sample.Stages = @(for ($Update = 1; $Update -le $Updates; $Update++) {
            if (!$OutputStages.ContainsKey($Update) -or !$UiStages.ContainsKey($Update)) {
                throw "Launch $Run did not trace the output and presentation of update $Update."
            }
            $Received, $Parsed = $OutputStages[$Update]
            $Snapshot, $Draw, $EndDraw, $Present, $PresentedAt = $UiStages[$Update]
            if ($Received -lt $Requests[$Update] -or $Parsed -lt $Received -or
                $Snapshot -lt $Requests[$Update] -or $Draw -lt $Snapshot -or $EndDraw -lt $Draw -or
                $Present -lt $EndDraw -or $PresentedAt -lt $Present) {
                throw "Launch $Run recorded out-of-order stages for update $Update."
            }
            $Armed = 0L
            $TimerWait = $null
            foreach ($Timer in $TimerEvents) {
                if ($Timer.Tick -lt $Requests[$Update] -or $Timer.Tick -gt $Snapshot) { continue }
                if ($Timer.Name -eq 'workload-timer-armed') { $Armed = $Timer.Tick }
                elseif ($Armed) { $TimerWait = Convert-Ms ($Timer.Tick - $Armed); $Armed = 0L }
            }
            [pscustomobject]@{
                WriteToMarkerReadMs = Convert-Ms ($Received - $Requests[$Update])
                MarkerReadToBatchParsedMs = Convert-Ms ($Parsed - $Received)
                BatchParsedToSnapshotMs = Convert-Ms ($Snapshot - $Parsed)
                FrameTimerMs = $TimerWait
                SnapshotToDrawMs = Convert-Ms ($Draw - $Snapshot)
                DrawMs = Convert-Ms ($EndDraw - $Draw)
                EndDrawMs = Convert-Ms ($Present - $EndDraw)
                PresentCallMs = Convert-Ms ($PresentedAt - $Present)
            }
        })
    }
    if (!$Presented[0].CpuCycles -or $Presented[-1].CpuCycles -le $Presented[0].CpuCycles) {
        throw "Launch $Run did not record valid process CPU cycle counts."
    }
    $Sample.MillionCpuCyclesPerUpdate = [math]::Round(($Presented[-1].CpuCycles - $Presented[0].CpuCycles) / (1e6 * $Updates), 3)
    $FirstRequest = $Requests[1]
    $LastPresent = $Presented[-1].Tick
    $Paints = @(foreach ($Event in $Events) {
        if ($Event.Tick -lt $FirstRequest -or $Event.Tick -gt $LastPresent) { continue }
        if ($Event.Name -match '^workload-paint-(hardware|warp)-(\d+)-(\d+)-(\d+)-(\d+)$') {
            if ($Matches[1] -ne $Renderer) { throw "Launch $Run switched renderers during the workload." }
            if ([int]$Matches[3] -ne $Columns -or [int]$Matches[4] -ne $Rows) {
                throw "Launch $Run changed grid size during the workload."
            }
            [pscustomobject]@{
                PaintedRows = [int]$Matches[2]
                PaneRows = [int]$Matches[4]
                PaintMs = Convert-Ms ([long]$Matches[5])
            }
        }
    })
    $ContentPaints = @($Paints | Where-Object PaintedRows -gt 0)
    if (!$ContentPaints.Count) { throw "Launch $Run did not record any rendering work." }
    $Sample.UpdatesPerSecond = [math]::Round($Updates * $Frequency / ($LastPresent - $FirstRequest), 2)
    $Sample.PaintAndPresentMs = @($ContentPaints.PaintMs)
    $Sample.PaintedRows = [int]($ContentPaints.PaintedRows | Measure-Object -Sum).Sum
    $Sample.PaneRows = [int]($ContentPaints.PaneRows | Measure-Object -Sum).Sum
    $Sample.Grid = "${Columns}x${Rows}"
    if ($Mode -in 'Scroll', 'SmallScroll') {
        $LinesPerUpdate = if ($Mode -eq 'Scroll') { 120 } else { 3 }
        $Sample.ScrollLinesPerSecond = [math]::Round($LinesPerUpdate * $Updates * $Frequency / ($LastPresent - $FirstRequest), 2)
    }
    $Sample.FailedPresents = @($Events | Where-Object {
        $_.Name -eq 'present-failed' -and $_.Tick -ge $FirstRequest -and $_.Tick -le $LastPresent
    }).Count
    [pscustomobject]$Sample
}

$Samples = @(foreach ($Mode in $Scenario) {
    for ($Index = 1; $Index -le $Count; $Index++) {
        $Renderers = if ($Backend -ne 'Both') { $Backend }
            elseif ($Index % 2) { 'Hardware', 'Warp' } else { 'Warp', 'Hardware' }
        foreach ($Renderer in $Renderers) {
            Write-Verbose "$Mode $Renderer ($Index/$Count)"
            Invoke-Sample $Mode $Renderer $Index
        }
    }
})

$Grids = @($Samples | Where-Object Scenario -ne 'Startup' | Select-Object -ExpandProperty Grid -Unique)
if ($Grids.Count -gt 1) { throw "Benchmark runs used different grid sizes: $Grids" }

$Summary = @(foreach ($Group in ($Samples | Group-Object Scenario,Backend)) {
    $Runs = $Group.Group
    $Result = [ordered]@{
        Scenario = $Runs[0].Scenario
        Backend = $Runs[0].Backend
        Runs = $Runs.Count
        FirstFrameMedianMs = Get-Percentile $Runs.FirstFrameMs 0.5
        FirstFrameP95Ms = Get-Percentile $Runs.FirstFrameMs 0.95
        ShellReadyMedianMs = Get-Percentile $Runs.ShellReadyMs 0.5
        ShellReadyP95Ms = Get-Percentile $Runs.ShellReadyMs 0.95
    }
    if ($Runs[0].Scenario -ne 'Startup') {
        $Latency = @($Runs | ForEach-Object UpdateLatencyMs)
        $Paint = @($Runs | ForEach-Object PaintAndPresentMs)
        $Intervals = @($Runs | ForEach-Object PresentIntervalsMs)
        $Result.Grid = $Grids[0]
        $Result.UpdatesPerSecondMedian = Get-Percentile $Runs.UpdatesPerSecond 0.5
        $Result.UpdateMedianMs = Get-Percentile $Latency 0.5
        $Result.UpdateP95Ms = Get-Percentile $Latency 0.95
        $Result.UpdateP99Ms = Get-Percentile $Latency 0.99
        $Result.PresentIntervalP95Ms = Get-Percentile $Intervals 0.95
        $Result.MillionCpuCyclesPerUpdateMedian = Get-Percentile $Runs.MillionCpuCyclesPerUpdate 0.5
        $Result.PaintAndPresentMedianMs = Get-Percentile $Paint 0.5
        $Result.PaintAndPresentP95Ms = Get-Percentile $Paint 0.95
        $Result.RowsPaintedPercent = [math]::Round(100.0 * ($Runs.PaintedRows | Measure-Object -Sum).Sum /
            ($Runs.PaneRows | Measure-Object -Sum).Sum, 2)
        $Result.FailedPresents = ($Runs.FailedPresents | Measure-Object -Sum).Sum
        if ($TraceStages) {
            $Stages = @($Runs | ForEach-Object Stages)
            $Result.Stages = foreach ($Name in $Stages[0].PSObject.Properties.Name) {
                $Values = @($Stages | ForEach-Object { $_.$Name } | Where-Object { $null -ne $_ })
                [pscustomobject]@{
                    Stage = $Name
                    Samples = $Values.Count
                    MedianMs = Get-Percentile $Values 0.5
                    P95Ms = Get-Percentile $Values 0.95
                    P99Ms = Get-Percentile $Values 0.99
                }
            }
        }
        if ($Runs[0].Scenario -in 'Scroll', 'SmallScroll') {
            $Result.ScrollLinesPerSecondMedian = Get-Percentile $Runs.ScrollLinesPerSecond 0.5
        }
    }
    [pscustomobject]$Result
})

$Report = [pscustomobject]@{
    Shell = $Shell
    ShellArguments = '-NoLogo -NoProfile'
    UpdatesPerRun = $Updates
    LogDirectory = $Work
    Summary = $Summary
    Samples = $Samples
}
$Json = $Report | ConvertTo-Json -Depth 5
if ($OutputFile) { Set-Content -LiteralPath $OutputFile -Value $Json -Encoding UTF8 }
$Json
