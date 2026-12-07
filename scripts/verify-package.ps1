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
if ($manifest[0].Name -cnotmatch '^SHA256SUMS-((?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*))\.txt$') {
    throw 'Invalid checksum manifest version.'
}
$version = $Matches[1]
$baseName = "Still-Terminal-$version-win-x64"
$expectedNames = @("$baseName.zip", "$baseName-setup.exe")
$packages = @{}
$portableHash = $null
foreach ($line in Get-Content -LiteralPath $manifest[0].FullName) {
    if ($line -notmatch '^([a-fA-F0-9]{64})  (Still-Terminal-[0-9.]+-win-x64(?:\.zip|-setup\.exe))$') {
        throw "Invalid checksum entry: $line"
    }
    $hash = $Matches[1]
    $name = $Matches[2]
    if ($name -cnotin $expectedNames) { throw "Package version mismatch: $name" }
    $file = Join-Path $Directory $name
    if ((Get-FileHash -LiteralPath $file).Hash -ne $hash) { throw "Checksum mismatch: $file" }
    if ($name -ceq "$baseName.zip") { $portableHash = $hash }
    $extension = [IO.Path]::GetExtension($file)
    if ($packages.ContainsKey($extension)) { throw "Duplicate package type: $extension" }
    $packages[$extension] = $file
}
if ($packages.Count -ne 2) { throw 'Both the ZIP and the installer are required.' }

function Assert-ProductVersion([string]$File) {
    $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($File)
    $actual = "$($info.ProductMajorPart).$($info.ProductMinorPart).$($info.ProductBuildPart).$($info.ProductPrivatePart)"
    if ($actual -cne "$version.0") { throw "PE version mismatch ($actual): $File" }
}

Assert-ProductVersion $packages['.exe']
$installerInfo = [Diagnostics.FileVersionInfo]::GetVersionInfo($packages['.exe'])
$portableDigest = [Convert]::ToBase64String([byte[]](
    [regex]::Matches($portableHash, '..') | ForEach-Object { [Convert]::ToByte($_.Value, 16) }
))
if ($installerInfo.ProductVersion.TrimEnd() -cne $portableDigest) {
    throw 'The installer was built for a different portable package.'
}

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

function Invoke-Inno([string]$File, [string[]]$Arguments, [string]$Log) {
    try {
        Invoke-Checked $File ($Arguments + ('/LOG="{0}"' -f $Log))
    } catch {
        if (Test-Path -LiteralPath $Log -PathType Leaf) {
            Write-Warning "Inno Setup log ($Log)"
            Get-Content -LiteralPath $Log -Tail 40 | ForEach-Object { Write-Warning $_ }
        }
        throw
    }
}

function Invoke-Uninstall([string]$File, [string]$Log) {
    Invoke-Inno $File @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART') $Log
    # Inno's temporary clone removes the original EXE after returning its exit code.
    $wait = [Diagnostics.Stopwatch]::StartNew()
    while (Test-Path -LiteralPath $File) {
        if ($wait.Elapsed.TotalSeconds -ge 10) {
            throw "The uninstaller returned success but its executable still exists. See $Log"
        }
        Start-Sleep -Milliseconds 50
    }
}

$work = Join-Path $Directory ('verify-' + [guid]::NewGuid().ToString('N'))
$portable = Join-Path $work '便携 应用'
New-Item -ItemType Directory -Path $work | Out-Null
$verified = $false
try {
    Expand-Archive -LiteralPath $packages['.zip'] -DestinationPath $portable
    $app = Join-Path $portable 'Still.exe'
    $payload = @('Still.exe', 'ghostty-vt.dll', 'conpty.dll', 'OpenConsole.exe', 'LICENSE',
                 'THIRD-PARTY-LICENSES.txt', 'config.ini.example', 'README.md', 'README.zh-CN.md',
                 'still-integration.bash', 'still-integration.ps1',
                 'docs/user-guide.md', 'docs/user-guide.zh-CN.md', 'docs/still-terminal.jpg',
                 'docs/pane-search.jpg', 'docs/paste-review.jpg', 'docs/installer-preferences.jpg')
    $files = Get-ChildItem -LiteralPath $portable -Recurse -File -Force | ForEach-Object {
        [IO.Path]::GetRelativePath($portable, $_.FullName).Replace('\', '/')
    }
    $unexpected = Compare-Object -ReferenceObject $payload -DifferenceObject @($files) -CaseSensitive
    if ($unexpected) { throw "Unexpected package contents: $($unexpected | Out-String)" }
    Assert-ProductVersion $app
    Invoke-Checked $app @('--check-dependencies')
    foreach ($file in @($app, $packages['.exe'])) {
        $signature = Get-AuthenticodeSignature -LiteralPath $file
        Write-Output "$(Split-Path -Leaf $file): $($signature.Status)"
        if ($RequireSigned -and $signature.Status -ne 'Valid') { throw "Signature check failed: $file" }
    }
    if (!$InstallLifecycle) {
        $verified = $true
        return
    }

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
    $uninstallStarted = $false
    try {
        $firstInstall = if ($PreviousInstaller) { (Resolve-Path -LiteralPath $PreviousInstaller).Path } else { $packages['.exe'] }
        Invoke-Inno $firstInstall $setupArgs (Join-Path $work 'install.log')
        New-Item -ItemType Directory -Path $configFolder -Force | Out-Null
        $fixture = [IO.File]::Open($config, [IO.FileMode]::CreateNew)
        $configCreated = $true
        $fixture.Dispose()
        Set-Content -LiteralPath $config -Value @('[terminal]', $sentinel) -Encoding Unicode
        Invoke-Inno $packages['.exe'] $setupArgs (Join-Path $work 'reinstall.log')
        $installedApp = Join-Path $install 'Still.exe'
        Invoke-Checked $installedApp @('--check-dependencies') $install
        foreach ($file in $payload) {
            $installedFile = Join-Path $install $file
            if (!(Test-Path -LiteralPath $installedFile -PathType Leaf)) { throw "Missing installed payload: $file" }
            if ((Get-FileHash -LiteralPath $installedFile).Hash -ne (Get-FileHash -LiteralPath (Join-Path $portable $file)).Hash) {
                throw "Installed payload differs from the portable package: $file"
            }
        }
        if (Test-Path -LiteralPath (Join-Path $install 'show-image.ps1')) {
            throw 'The installer left the retired image display script in place.'
        }
        if (!(Test-Path -LiteralPath $uninstallKey)) { throw 'Per-user uninstall entry is missing.' }
        foreach ($verb in $verbs) {
            $command = (Get-Item -LiteralPath "$verb\command").GetValue('')
            if (!$command.StartsWith(('"{0}" --working-directory "' -f $installedApp)) -or !$command.EndsWith('\."')) {
                throw "Unexpected Explorer command: $command"
            }
        }
        if ((Get-Content -LiteralPath $config)[1] -ne $sentinel) { throw 'Install replaced user configuration.' }
        $uninstallStarted = $true
        Invoke-Uninstall $uninstall (Join-Path $work 'uninstall.log')
        foreach ($removed in @($installedApp, $uninstallKey) + $verbs) {
            if (Test-Path -LiteralPath $removed) { throw "Uninstall did not remove: $removed" }
        }
        if ((Get-Content -LiteralPath $config)[1] -ne $sentinel) { throw 'Uninstall removed user configuration.' }
        Write-Output 'Install, reinstall or upgrade, uninstall, and configuration preservation passed.'
        $verified = $true
    } finally {
        if (!$uninstallStarted -and (Test-Path -LiteralPath $uninstall)) {
            try {
                Invoke-Uninstall $uninstall (Join-Path $work 'cleanup-uninstall.log')
            } catch {
                Write-Warning "Cleanup uninstall failed: $($_.Exception.Message)"
            }
        }
        if ($configCreated -and (Test-Path -LiteralPath $config)) { Remove-Item -LiteralPath $config }
    }
} finally {
    $resolvedWork = (Resolve-Path -LiteralPath $work).Path
    if (!$verified) {
        Write-Warning "Package verification files retained at $resolvedWork"
    } elseif ($resolvedWork.StartsWith($Directory.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) {
        Remove-Item -LiteralPath $resolvedWork -Recurse -Force
    }
}
