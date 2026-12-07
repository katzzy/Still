#Requires -Version 7.0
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
$ExpectedImages = @($Bash)
# Git for Windows' bin\bash.exe forwards to the real MSYS Bash in usr\bin.
$BashDirectory = Split-Path -Parent $Bash
if ((Split-Path -Leaf $BashDirectory) -eq 'bin') {
    $WrappedBash = Join-Path (Split-Path -Parent $BashDirectory) 'usr\bin\bash.exe'
    if (Test-Path -LiteralPath $WrappedBash -PathType Leaf) {
        $ExpectedImages += (Resolve-Path -LiteralPath $WrappedBash).Path
    }
}
$ProbeScript = Join-Path $Work 'probe.sh'
$Probe = @'
printf ready > "$STILL_BENCH_COMPARE_FILE"
image=$(readlink "/proc/$$/exe") || exit 1
cygpath -aw "$image" > "$STILL_BENCH_COMPARE_FILE.bash.tmp" || exit 1
mv -- "$STILL_BENCH_COMPARE_FILE.bash.tmp" "$STILL_BENCH_COMPARE_FILE.bash" || exit 1
read -r
'@
[IO.File]::WriteAllText($ProbeScript, $Probe.Replace("`r`n", "`n") + "`n")
$Samples = @()
$Frequency = [Diagnostics.Stopwatch]::Frequency
$PreviousMarker = $env:STILL_BENCH_COMPARE_FILE
$PreviousBash = $env:STILL_BENCH_COMPARE_BASH
$PreviousScript = $env:STILL_BENCH_COMPARE_SCRIPT
$PreviousDirectoryMode = $env:CHERE_INVOKING
$VerifiedImage = $null

for ($Index = 1; $Index -le $Count; $Index++) {
    $Apps = if ($Index % 2) { @('Still', 'Alacritty') } else { @('Alacritty', 'Still') }
    foreach ($App in $Apps) {
        $Marker = Join-Path $Work "$App-$Index.ready"
        $Info = [Diagnostics.ProcessStartInfo]::new($(if ($App -eq 'Still') { $Still } else { $Alacritty }))
        $Info.UseShellExecute = $true
        $Info.WorkingDirectory = $env:USERPROFILE
        if ($App -eq 'Alacritty') {
            foreach ($Argument in @('--config-file', $AlacrittyConfig, '-e', $Bash, '--login', '-i',
                $ProbeScript.Replace('\', '/'))) {
                $Info.ArgumentList.Add($Argument)
            }
        } else {
            $Info.ArgumentList.Add('--shell')
            $Info.ArgumentList.Add('bash')
        }
        try {
            $env:STILL_BENCH_COMPARE_FILE = $Marker.Replace('\', '/')
            $env:STILL_BENCH_COMPARE_BASH = $Bash
            $env:STILL_BENCH_COMPARE_SCRIPT = $ProbeScript.Replace('\', '/')
            $env:CHERE_INVOKING = '1'
            $Start = [Diagnostics.Stopwatch]::GetTimestamp()
            $Process = [Diagnostics.Process]::Start($Info)
        } finally {
            $env:STILL_BENCH_COMPARE_FILE = $PreviousMarker
            $env:STILL_BENCH_COMPARE_BASH = $PreviousBash
            $env:STILL_BENCH_COMPARE_SCRIPT = $PreviousScript
            $env:CHERE_INVOKING = $PreviousDirectoryMode
        }
        try {
            $Ready = 0L
            $Shown = 0L
            $ImageFile = "$Marker.bash"
            do {
                $Process.Refresh()
                $Now = [Diagnostics.Stopwatch]::GetTimestamp()
                if (!$Shown -and $Process.MainWindowHandle) { $Shown = $Now }
                if (!$Ready -and [IO.File]::Exists($Marker)) { $Ready = $Now }
                $HasImage = [IO.File]::Exists($ImageFile)
                if (!$Shown -or !$Ready -or !$HasImage) { Start-Sleep -Milliseconds 5 }
            } until (($Shown -and $Ready -and $HasImage) -or $Process.HasExited -or ($Now - $Start) / $Frequency -gt 12)
            if (!$Shown -or !$Ready) {
                throw "$App failed to produce both milestones (window=$([bool]$Shown), Bash=$([bool]$Ready))."
            }
            if (!$HasImage) { throw "$App did not report the running Bash executable." }
            $Image = (Resolve-Path -LiteralPath ([IO.File]::ReadAllText($ImageFile).Trim())).Path
            if ($Image -notin $ExpectedImages -or ($VerifiedImage -and $Image -ne $VerifiedImage)) {
                throw "$App ran an unexpected Bash executable: $Image"
            }
            $VerifiedImage = $Image
            $Samples += [pscustomobject]@{
                App = $App
                BashImage = $Image
                ObservedWindowHandleMs = [math]::Round(($Shown - $Start) * 1000 / $Frequency, 2)
                ObservedBashMarkerMs = [math]::Round(($Ready - $Start) * 1000 / $Frequency, 2)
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
