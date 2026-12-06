#Requires -Version 7.0
param(
    [Parameter(Mandatory)][string]$Directory,
    [switch]$RequireSigned,
    [switch]$InstallLifecycle,
    [string]$PreviousInstaller
)

$ErrorActionPreference = 'Stop'
$Directory = (Resolve-Path -LiteralPath $Directory).Path
$manifest = @(Get-ChildItem -LiteralPath $Directory -Filter 'SHA256SUMS-*.txt' -File)
if ($manifest.Count -ne 1) { throw 'Expected one package checksum manifest.' }
$packages = @{}
foreach ($line in Get-Content -LiteralPath $manifest[0].FullName) {
    if ($line -notmatch '^([a-fA-F0-9]{64})  (Still-Terminal-[0-9.]+-win-x64(?:\.zip|-setup\.exe))$') {
        throw "Invalid checksum entry: $line"
    }
    $file = Join-Path $Directory $Matches[2]
    if ((Get-FileHash -LiteralPath $file).Hash -ne $Matches[1]) { throw "Checksum mismatch: $file" }
    $extension = [IO.Path]::GetExtension($file)
    if ($packages.ContainsKey($extension)) { throw "Duplicate package type: $extension" }
    $packages[$extension] = $file
}
if ($packages.Count -ne 2) { throw 'Both the ZIP and the installer are required.' }

function Invoke-Checked([string]$File, [string[]]$Arguments, [string]$WorkingDirectory = $Directory) {
    $process = Start-Process -FilePath $File -ArgumentList $Arguments -WorkingDirectory $WorkingDirectory -WindowStyle Hidden -PassThru
    try {
        if (!$process.WaitForExit(60000)) {
            $process.Kill()
            throw "Timed out: $File"
        }
        if ($process.ExitCode -ne 0) { throw "Exit $($process.ExitCode): $File" }
    } finally { $process.Dispose() }
}

$work = Join-Path $Directory ('verify-' + [guid]::NewGuid().ToString('N'))
$portable = Join-Path $work '便携 应用'
New-Item -ItemType Directory -Path $work | Out-Null
try {
    Expand-Archive -LiteralPath $packages['.zip'] -DestinationPath $portable
    $app = Join-Path $portable 'Still.exe'
    foreach ($file in @('Still.exe', 'ghostty-vt.dll', 'LICENSE', 'THIRD-PARTY-LICENSES.txt', 'config.ini.example')) {
        if (!(Test-Path -LiteralPath (Join-Path $portable $file) -PathType Leaf)) { throw "Missing payload: $file" }
    }
    Invoke-Checked $app @('--check-dependencies')
    foreach ($file in @($app, $packages['.exe'])) {
        $signature = Get-AuthenticodeSignature -LiteralPath $file
        Write-Output "$(Split-Path -Leaf $file): $($signature.Status)"
        if ($RequireSigned -and $signature.Status -ne 'Valid') { throw "Signature check failed: $file" }
    }
    if (!$InstallLifecycle) { return }

    $uninstallKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\{F964EE3B-623A-49E3-B96C-89358BDA17A3}_is1'
    $verbs = @('HKCU:\Software\Classes\Directory\shell\StillTerminal.OpenHere',
               'HKCU:\Software\Classes\Directory\Background\shell\StillTerminal.OpenHere')
    $configFolder = Join-Path $env:LOCALAPPDATA 'Still Terminal'
    $config = Join-Path $configFolder 'config.ini'
    foreach ($existing in @($uninstallKey, $config) + $verbs) {
        if (Test-Path -LiteralPath $existing) { throw 'The installer test requires a disposable profile without Still Terminal.' }
    }
    $install = Join-Path $work '安装 应用'
    $setupArgs = @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/TASKS=explorercontext', ('/DIR="{0}"' -f $install))
    $sentinel = 'padding=23'
    $uninstall = Join-Path $install 'unins000.exe'
    $configCreated = $false
    try {
        $firstInstall = if ($PreviousInstaller) { (Resolve-Path -LiteralPath $PreviousInstaller).Path } else { $packages['.exe'] }
        Invoke-Checked $firstInstall $setupArgs
        New-Item -ItemType Directory -Path $configFolder -Force | Out-Null
        $fixture = [IO.File]::Open($config, [IO.FileMode]::CreateNew)
        $configCreated = $true
        $fixture.Dispose()
        Set-Content -LiteralPath $config -Value @('[terminal]', $sentinel) -Encoding Unicode
        Invoke-Checked $packages['.exe'] $setupArgs
        $installedApp = Join-Path $install 'Still.exe'
        Invoke-Checked $installedApp @('--check-dependencies') $install
        if (!(Test-Path -LiteralPath $uninstallKey)) { throw 'Per-user uninstall entry is missing.' }
        foreach ($verb in $verbs) {
            $command = (Get-Item -LiteralPath "$verb\command").GetValue('')
            if (!$command.StartsWith(('"{0}" --working-directory "' -f $installedApp)) -or !$command.EndsWith('\."')) {
                throw "Unexpected Explorer command: $command"
            }
        }
        if ((Get-Content -LiteralPath $config)[1] -ne $sentinel) { throw 'Install replaced user configuration.' }
        Invoke-Checked $uninstall @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART')
        foreach ($removed in @($installedApp, $uninstallKey) + $verbs) {
            if (Test-Path -LiteralPath $removed) { throw "Uninstall did not remove: $removed" }
        }
        if ((Get-Content -LiteralPath $config)[1] -ne $sentinel) { throw 'Uninstall removed user configuration.' }
    } finally {
        if (Test-Path -LiteralPath $uninstall) { Invoke-Checked $uninstall @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART') }
        if ($configCreated -and (Test-Path -LiteralPath $config)) { Remove-Item -LiteralPath $config }
    }
} finally {
    $resolvedWork = (Resolve-Path -LiteralPath $work).Path
    if ($resolvedWork.StartsWith($Directory.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) {
        Remove-Item -LiteralPath $resolvedWork -Recurse -Force
    }
}
