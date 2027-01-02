#Requires -Version 5.1
param(
    [Parameter(Mandatory)][string]$Directory,
    [switch]$RequireSigned,
    [switch]$InstallLifecycle,
    [switch]$ExpectIdentity,
    [string]$PreviousInstaller
)

$ErrorActionPreference = 'Stop'
$Directory = (Resolve-Path -LiteralPath $Directory).Path
$manifest = @(Get-ChildItem -LiteralPath $Directory -Filter 'SHA256SUMS-*.txt' -File)
if ($manifest.Count -ne 1) { throw 'Expected one package checksum manifest.' }
if ($manifest[0].Name -cnotmatch '^SHA256SUMS-(?<version>(?<numeric>(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*))(?:-[0-9A-Za-z]+(?:[.-][0-9A-Za-z]+)*)?)-win-(?<architecture>x64|arm64)\.txt$') {
    throw 'Invalid checksum manifest version.'
}
$version = $Matches['version']
$numericVersion = $Matches['numeric']
$architecture = $Matches['architecture']
$baseName = "Still-Terminal-$version-win-$architecture"
$expectedNames = @("$baseName.zip", "$baseName-setup.exe")
$packages = @{}
$portableHash = $null
foreach ($line in Get-Content -LiteralPath $manifest[0].FullName) {
    if ($line -notmatch '^([a-fA-F0-9]{64})  (.+)$') {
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

function Assert-PayloadArchitecture([string]$File) {
    $machine = if ($architecture -eq 'arm64') { 0xAA64 } else { 0x8664 }
    $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($File))
    try {
        $reader.BaseStream.Position = 0x3c
        $reader.BaseStream.Position = $reader.ReadUInt32()
        if ($reader.ReadUInt32() -ne 0x4550 -or $reader.ReadUInt16() -ne $machine) {
            throw "Expected a Windows $architecture binary: $File"
        }
    } finally { $reader.Dispose() }
}

function Assert-ProductVersion([string]$File) {
    $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($File)
    $actual = "$($info.ProductMajorPart).$($info.ProductMinorPart).$($info.ProductBuildPart).$($info.ProductPrivatePart)"
    if ($actual -cne "$numericVersion.0") { throw "PE version mismatch ($actual): $File" }
}

Assert-ProductVersion $packages['.exe']
$installerInfo = [Diagnostics.FileVersionInfo]::GetVersionInfo($packages['.exe'])
$portableDigest = [Convert]::ToBase64String([byte[]](
    [regex]::Matches($portableHash, '..') | ForEach-Object { [Convert]::ToByte($_.Value, 16) }
))
if ($installerInfo.ProductVersion.TrimEnd() -cne $portableDigest) {
    throw 'The installer was built for a different portable package.'
}

function Invoke-Checked([string]$File, [string[]]$Arguments, [string]$WorkingDirectory = $Directory,
                        [int[]]$ExpectedExitCodes = @(0), [string]$LocalAppData) {
    $start = New-Object System.Diagnostics.ProcessStartInfo
    $start.FileName = $File
    $start.Arguments = $Arguments -join ' '
    $start.WorkingDirectory = $WorkingDirectory
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
    if ($LocalAppData) { $start.EnvironmentVariables['LOCALAPPDATA'] = $LocalAppData }
    $process = [Diagnostics.Process]::Start($start)
    try {
        if (!$process.WaitForExit(60000)) {
            $process.Kill()
            throw "Timed out: $File"
        }
        if ($process.ExitCode -notin $ExpectedExitCodes) { throw "Exit $($process.ExitCode): $File $Arguments" }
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
    $payload = Get-Content -LiteralPath (Join-Path $PSScriptRoot '../installer/payload.txt') | ForEach-Object {
        ($_ -split '\|', 2)[0]
    }
    $files = Get-ChildItem -LiteralPath $portable -Recurse -File -Force | ForEach-Object {
        $_.FullName.Substring($portable.Length + 1).Replace('\', '/')
    }
    $unexpected = Compare-Object -ReferenceObject $payload -DifferenceObject @($files) -CaseSensitive
    if ($unexpected) { throw "Unexpected package contents: $($unexpected | Out-String)" }
    foreach ($binary in 'Still.exe', 'ghostty-vt.dll', 'conpty.dll', 'OpenConsole.exe') {
        Assert-PayloadArchitecture (Join-Path $portable $binary)
    }
    Assert-ProductVersion $app
    $appInfo = [Diagnostics.FileVersionInfo]::GetVersionInfo($app)
    if ($appInfo.ProductVersion -cne $version -or $appInfo.IsPreRelease -ne ($version -cne $numericVersion)) {
        throw "Application version text does not match $version."
    }
    Invoke-Checked $app @('--check-dependencies')

    # Setup extracts only Still.exe. Existing color settings must work without Ghostty.
    $probe = (New-Item -ItemType Directory -Path (Join-Path $work 'shell-probe')).FullName
    $probeApp = Join-Path $probe 'Still.exe'
    Copy-Item -LiteralPath $app -Destination $probeApp
    $probeConfig = (New-Item -ItemType Directory -Path (Join-Path $probe 'Still')).FullName
    $probeConfig = Join-Path $probeConfig 'config.toml'
    Set-Content -LiteralPath $probeConfig -Value @('version = 2', '[appearance]', 'foreground = "#e2e4e9"') -Encoding utf8NoBOM
    $legacy = New-Item -ItemType Directory -Path (Join-Path $probe 'Still Terminal')
    $oldFile = Join-Path $legacy.FullName 'config.ini'
    Set-Content -LiteralPath $oldFile -Value @('[terminal]', 'padding=23') -Encoding Unicode
    $oldHash = (Get-FileHash -LiteralPath $oldFile).Hash
    Invoke-Checked $probeApp @('--installer-detect-shells') -WorkingDirectory $probe -LocalAppData $probe `
        -ExpectedExitCodes @(0x106, 0x107, 0x10e, 0x10f)
    Invoke-Checked $probeApp @('--installer-preferences', 'cmd', '-', '-', '-') -WorkingDirectory $probe -LocalAppData $probe
    $probeSettings = Get-Content -LiteralPath $probeConfig
    if ('shell = "cmd"' -notin $probeSettings -or 'foreground = "#e2e4e9"' -notin $probeSettings -or
        (Get-FileHash -LiteralPath $oldFile).Hash -ne $oldHash -or !(Test-Path -LiteralPath "$probeConfig.bak")) {
        throw 'Setup could not update the default shell while preserving the existing color setting.'
    }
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
    $configFolder = Join-Path $env:LOCALAPPDATA 'Still'
    $config = Join-Path $configFolder 'config.toml'
    $legacyConfig = Join-Path $env:LOCALAPPDATA 'Still Terminal\config.ini'
    foreach ($existing in @($uninstallKey, $config, $legacyConfig) + $verbs) {
        if (Test-Path -LiteralPath $existing) { throw 'The installer test requires a disposable profile without Still Terminal.' }
    }
    function Assert-NoIdentity {
        & "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -Command 'if (Get-AppxPackage -Name Still.Terminal.Desktop -ErrorAction Stop) { exit 1 }'
        if ($LASTEXITCODE) { throw 'Expected a disposable profile without a Still package registration.' }
    }
    if ($ExpectIdentity) { Assert-NoIdentity }
    $install = Join-Path $work '安装 应用'
    $setupArgs = @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/TASKS=explorercontext', ('/DIR="{0}"' -f $install))
    $sentinel = 'padding=23'
    $uninstall = Join-Path $install 'unins000.exe'
    $uninstallStarted = $false
    try {
        New-Item -ItemType Directory -Path (Split-Path -Parent $legacyConfig) -Force | Out-Null
        Set-Content -LiteralPath $legacyConfig -Value @('[terminal]', 'padding=19') -Encoding Unicode
        $legacyHash = (Get-FileHash -LiteralPath $legacyConfig).Hash
        $firstInstall = if ($PreviousInstaller) { (Resolve-Path -LiteralPath $PreviousInstaller).Path } else { $packages['.exe'] }
        Invoke-Inno $firstInstall $setupArgs (Join-Path $work 'install.log')
        if ((Test-Path -LiteralPath $config) -and (Select-String -LiteralPath $config -Pattern 'padding\s*=\s*19')) {
            throw 'Setup imported the legacy INI without confirmation.'
        }
        $example = Join-Path $install 'config.ini.example'
        if (!$PreviousInstaller) {
            Set-Content -LiteralPath $example -Value '; locally edited example' -Encoding ascii
            $exampleHash = (Get-FileHash -LiteralPath $example).Hash
        }
        if ($ExpectIdentity -and !$PreviousInstaller) {
            Invoke-Checked (Join-Path $install 'StillIdentity.exe') @('check') $install
        }
        New-Item -ItemType Directory -Path $configFolder -Force | Out-Null
        Set-Content -LiteralPath $config -Value @('version = 2', '[window]', $sentinel) -Encoding utf8NoBOM
        Invoke-Inno $packages['.exe'] $setupArgs (Join-Path $work 'reinstall.log')
        if (!$PreviousInstaller -and (Get-FileHash -LiteralPath $example).Hash -ne $exampleHash) {
            throw 'Setup changed a locally edited INI example.'
        }
        $installedApp = Join-Path $install 'Still.exe'
        Invoke-Checked $installedApp @('--check-dependencies') $install
        $extras = @('StillIdentity.exe', 'StillExplorer.dll', 'Still.Identity.msix') | ForEach-Object { Join-Path $install $_ }
        if ($ExpectIdentity) {
            Assert-PayloadArchitecture $extras[0]
            Assert-PayloadArchitecture $extras[1]
            Invoke-Checked $extras[0] @('check') $install
        } elseif ($extras | Where-Object { Test-Path -LiteralPath $_ }) {
            throw 'Unexpected identity payload in a classic installation.'
        }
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
        if ((Get-Content -LiteralPath $config)[2] -ne $sentinel) { throw 'Install replaced user configuration.' }
        $uninstallStarted = $true
        Invoke-Uninstall $uninstall (Join-Path $work 'uninstall.log')
        if ($ExpectIdentity) { Assert-NoIdentity }
        foreach ($removed in @($installedApp, $uninstallKey) + $verbs + $extras) {
            if (Test-Path -LiteralPath $removed) { throw "Uninstall did not remove: $removed" }
        }
        if ((Get-Content -LiteralPath $config)[2] -ne $sentinel) { throw 'Uninstall removed user configuration.' }
        if ((Get-FileHash -LiteralPath $legacyConfig).Hash -ne $legacyHash) { throw 'Setup changed the legacy INI.' }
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
        if (Test-Path -LiteralPath $config) { Remove-Item -LiteralPath $config }
        if ($legacyHash -and (Test-Path -LiteralPath $legacyConfig) -and
            (Get-FileHash -LiteralPath $legacyConfig).Hash -eq $legacyHash) {
            Remove-Item -LiteralPath $legacyConfig
        }
    }
} finally {
    $resolvedWork = (Resolve-Path -LiteralPath $work).Path
    if (!$verified) {
        Write-Warning "Package verification files retained at $resolvedWork"
    } elseif ($resolvedWork.StartsWith($Directory.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) {
        Remove-Item -LiteralPath $resolvedWork -Recurse -Force
    }
}
