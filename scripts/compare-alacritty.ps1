param(
    [string]$Still = "$PSScriptRoot\..\build\Release\Still.exe",
    [string]$Alacritty = "$env:ProgramFiles\Alacritty\alacritty.exe",
    [string]$Bash = "$env:ProgramFiles\Git\bin\bash.exe",
    [ValidateRange(1, 30)][int]$Count = 8
)

$ErrorActionPreference = 'Stop'
$Project = Split-Path -Parent $PSScriptRoot
$Work = Join-Path $Project ('build\compare-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $Work | Out-Null
$AlacrittyConfig = Join-Path $Work 'alacritty.toml'
Set-Content -LiteralPath $AlacrittyConfig -Value '# Default Alacritty settings' -Encoding ascii
$Still = (Resolve-Path -LiteralPath $Still).Path
$Alacritty = (Resolve-Path -LiteralPath $Alacritty).Path
$Bash = (Resolve-Path -LiteralPath $Bash).Path
$Samples = @()
$Frequency = [Diagnostics.Stopwatch]::Frequency
$PreviousMarker = $env:STILL_BENCH_COMPARE_FILE
$PreviousDirectoryMode = $env:CHERE_INVOKING

for ($Index = 1; $Index -le $Count; $Index++) {
    $Apps = if ($Index % 2) { @('Still', 'Alacritty') } else { @('Alacritty', 'Still') }
    foreach ($App in $Apps) {
        $Marker = Join-Path $Work "$App-$Index.ready"
        $Info = [Diagnostics.ProcessStartInfo]::new($(if ($App -eq 'Still') { $Still } else { $Alacritty }))
        $Info.UseShellExecute = $true
        $Info.WorkingDirectory = $env:USERPROFILE
        if ($App -eq 'Alacritty') {
            $ProbeScript = Join-Path $Work "probe-$Index.sh"
            $BashMarker = $Marker.Replace('\', '/').Replace("'", "'\''")
            [IO.File]::WriteAllText($ProbeScript, "printf ready > '$BashMarker'" + [char]10 + 'read -r' + [char]10)
            foreach ($Argument in @('--config-file', $AlacrittyConfig, '-e', $Bash, '--login', '-i',
                $ProbeScript.Replace('\', '/'))) {
                $Info.ArgumentList.Add($Argument)
            }
        }
        try {
            $env:STILL_BENCH_COMPARE_FILE = $Marker.Replace('\', '/')
            $env:CHERE_INVOKING = '1'
            $Start = [Diagnostics.Stopwatch]::GetTimestamp()
            $Process = [Diagnostics.Process]::Start($Info)
        } finally {
            $env:STILL_BENCH_COMPARE_FILE = $PreviousMarker
            $env:CHERE_INVOKING = $PreviousDirectoryMode
        }
        try {
            $Ready = 0L
            $Shown = 0L
            do {
                $Process.Refresh()
                $Now = [Diagnostics.Stopwatch]::GetTimestamp()
                if (!$Shown -and $Process.MainWindowHandle) { $Shown = $Now }
                if (!$Ready -and [IO.File]::Exists($Marker)) { $Ready = $Now }
                if (!$Shown -or !$Ready) { Start-Sleep -Milliseconds 5 }
            } until (($Shown -and $Ready) -or $Process.HasExited -or ($Now - $Start) / $Frequency -gt 12)
            if (!$Shown -or !$Ready) {
                throw "$App failed to produce both milestones (window=$([bool]$Shown), Bash=$([bool]$Ready))."
            }
            $Samples += [pscustomobject]@{
                App = $App
                WindowHandleMs = [math]::Round(($Shown - $Start) * 1000 / $Frequency, 2)
                BashMarkerMs = [math]::Round(($Ready - $Start) * 1000 / $Frequency, 2)
            }
        } finally {
            if (!$Process.HasExited) {
                [void]$Process.CloseMainWindow()
                if (!$Process.WaitForExit(5000)) { $Process.Kill() }
            }
            $Process.Dispose()
        }
    }
}
$Samples | ConvertTo-Json -Depth 3
