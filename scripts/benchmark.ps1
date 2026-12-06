param(
    [string]$Executable = '',
    [ValidateRange(1, 50)][int]$Count = 10,
    [switch]$CleanBash,
    [switch]$Warp,
    [switch]$Stress,
    [string]$Label = 'warm',
    [string]$OutputFile = ''
)

$ErrorActionPreference = 'Stop'
$Project = Split-Path -Parent $PSScriptRoot
if (!$Executable) { $Executable = Join-Path $Project 'build\Release\Still.exe' }
$Executable = (Resolve-Path -LiteralPath $Executable).Path
$Frequency = [Diagnostics.Stopwatch]::Frequency
$Work = Join-Path $Project ('build\benchmark-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $Work | Out-Null
$Samples = @()

function Get-Events([string]$Path) {
    if (!(Test-Path -LiteralPath $Path)) { return }
    foreach ($Line in (Get-Content -LiteralPath $Path -ErrorAction SilentlyContinue)) {
        if ($Line -match '^([a-z-]+) (\d+)$') {
            [pscustomobject]@{ Name = $Matches[1]; Tick = [long]$Matches[2] }
        }
    }
}

function Convert-Ms([long]$Ticks) { [math]::Round($Ticks * 1000.0 / $Frequency, 2) }
function Get-Percentile($Values, [double]$P) {
    $Sorted = @($Values | Sort-Object)
    if (!$Sorted.Count) { return $null }
    if ($P -eq 0.5 -and $Sorted.Count % 2 -eq 0) {
        return [math]::Round(($Sorted[$Sorted.Count / 2 - 1] + $Sorted[$Sorted.Count / 2]) / 2, 2)
    }
    return $Sorted[[int][math]::Ceiling($P * $Sorted.Count) - 1]
}

for ($Index = 1; $Index -le $Count; $Index++) {
    $Log = Join-Path $Work "$Index.log"
    $Launch = [Diagnostics.ProcessStartInfo]::new($Executable)
    $Launch.UseShellExecute = $false
    $Launch.WorkingDirectory = Split-Path -Parent $Executable
    $Launch.EnvironmentVariables['STILL_BENCH_LOG'] = $Log
    if ($CleanBash) { $Launch.EnvironmentVariables['STILL_BENCH_CLEAN'] = '1' }
    if ($Warp) { $Launch.EnvironmentVariables['STILL_FORCE_WARP'] = '1' }
    if ($Stress) { $Launch.EnvironmentVariables['STILL_BENCH_STRESS'] = '1' }
    $Started = [Diagnostics.Stopwatch]::GetTimestamp()
    $Process = [Diagnostics.Process]::Start($Launch)
    try {
        $Deadline = [Diagnostics.Stopwatch]::StartNew()
        do {
            Start-Sleep -Milliseconds 35
            $Events = @(Get-Events $Log)
            $Frame = $Events | Where-Object Name -like 'frame-*' | Select-Object -First 1
            $Ready = $Events | Where-Object Name -eq 'bash-ready' | Select-Object -First 1
            $StressBegin = $Events | Where-Object Name -eq 'stress-begin' | Select-Object -First 1
            $StressEnd = $Events | Where-Object Name -eq 'stress-end' | Select-Object -First 1
        } until (($Frame -and $Ready -and (!$Stress -or $StressEnd)) -or $Process.HasExited -or $Deadline.Elapsed.TotalSeconds -ge 12)
        if (!$Frame -or !$Ready -or ($Stress -and !$StressEnd)) {
            throw "Launch $Index did not reach its expected milestones. Log: $Log"
        }
        if ($Events | Where-Object Name -eq 'dropped') {
            throw "Launch $Index overflowed the benchmark event buffer. Log: $Log"
        }
        $Process.Refresh()
        $CpuStart = $Process.TotalProcessorTime.TotalMilliseconds
        Start-Sleep -Milliseconds 750
        $Process.Refresh()
        $Frames = $null
        $StressMs = $null
        $StressFailedPresents = $null
        $StressMaxPresentGapMs = $null
        $StressKeyMs = @()
        if ($StressBegin -and $StressEnd) {
            $StressEvents = @($Events | Where-Object {
                $_.Tick -ge $StressBegin.Tick -and $_.Tick -le $StressEnd.Tick })
            $Presents = @($StressEvents | Where-Object Name -eq 'present')
            $Frames = $Presents.Count
            $StressFailedPresents = @($StressEvents | Where-Object Name -eq 'present-failed').Count
            if ($Frames -gt 1) {
                $MaxGap = 0L
                for ($FrameIndex = 1; $FrameIndex -lt $Frames; $FrameIndex++) {
                    $Gap = $Presents[$FrameIndex].Tick - $Presents[$FrameIndex - 1].Tick
                    $MaxGap = [math]::Max($MaxGap, $Gap)
                }
                $StressMaxPresentGapMs = Convert-Ms $MaxGap
            }
            $StressMs = Convert-Ms ($StressEnd.Tick - $StressBegin.Tick)
            $KeyTick = $null
            foreach ($Event in $Events) {
                if ($Event.Name -eq 'stress-key') { $KeyTick = $Event.Tick }
                if ($Event.Name -eq 'stress-key-present' -and $null -ne $KeyTick) {
                    $StressKeyMs += Convert-Ms ($Event.Tick - $KeyTick)
                    $KeyTick = $null
                }
            }
            if (!$StressKeyMs.Count) { throw "Launch $Index did not present any input echoes. Log: $Log" }
        }
        $Samples += [pscustomobject]@{
            FirstFrameMs = Convert-Ms ($Frame.Tick - $Started)
            BashMs = Convert-Ms ($Ready.Tick - $Started)
            Backend = $Frame.Name.Substring(6)
            WorkingSetMiB = [math]::Round($Process.WorkingSet64 / 1MB, 1)
            IdleCpuMsPer750ms = [math]::Round($Process.TotalProcessorTime.TotalMilliseconds - $CpuStart, 2)
            StressMs = $StressMs
            StressPresents = $Frames
            StressFailedPresents = $StressFailedPresents
            StressMaxPresentGapMs = $StressMaxPresentGapMs
            StressInputSamplesMs = $StressKeyMs
            StressInputP95Ms = Get-Percentile $StressKeyMs 0.95
        }
    } finally {
        if (!$Process.HasExited) {
            [void]$Process.CloseMainWindow()
            if (!$Process.WaitForExit(5000)) {
                $Process.Kill()
                throw "Launch $Index did not exit cleanly."
            }
        }
        $Process.Dispose()
    }
}

$Report = [pscustomobject]@{
    Label = $Label
    Shell = if ($CleanBash) { 'no profiles' } else { 'login interactive' }
    Count = $Count
    FrameMedianMs = Get-Percentile $Samples.FirstFrameMs 0.5
    FrameP95Ms = Get-Percentile $Samples.FirstFrameMs 0.95
    BashMedianMs = Get-Percentile $Samples.BashMs 0.5
    BashP95Ms = Get-Percentile $Samples.BashMs 0.95
    WorkingSetMedianMiB = Get-Percentile $Samples.WorkingSetMiB 0.5
    IdleCpuMedianMsPer750ms = Get-Percentile $Samples.IdleCpuMsPer750ms 0.5
    StressInputP95Ms = Get-Percentile (@($Samples | ForEach-Object { $_.StressInputSamplesMs })) 0.95
    Samples = $Samples
}
$Json = $Report | ConvertTo-Json -Depth 4
if ($OutputFile) { Set-Content -LiteralPath $OutputFile -Value $Json -Encoding UTF8 }
$Json
