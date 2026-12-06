param(
    [switch]$Package,
    [switch]$SkipTests,
    [string]$InnoCompiler,
    [string]$BuildDirectory,
    [string]$OutputDirectory,
    [string]$SignTool,
    [ValidatePattern('^[0-9a-fA-F]{40}$')][string]$SigningThumbprint,
    [string]$TimestampUrl,
    [switch]$RequireSigned
)

$ErrorActionPreference = 'Stop'
$Project = Split-Path -Parent $PSScriptRoot
$GhosttyVersion = '1.0.2'
$Asset = "ghostty-vt-$GhosttyVersion-x86_64-windows-gnu"
$AssetHash = 'F16EC4C167631E7FEB24B9793D1F4B8E9B922E959C900DEE984B111BB94A8FA8'
$Deps = Join-Path $Project '.builddeps'
$Archive = Join-Path $Deps 'ghostty.zip'
$Library = Join-Path $Deps $Asset
$Build = if ($BuildDirectory) { [IO.Path]::GetFullPath($BuildDirectory) } else { Join-Path $Project 'build' }

$CMake = Get-Command cmake.exe -ErrorAction SilentlyContinue
if ($CMake) {
    $CMake = $CMake.Source
} else {
    $VsWhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $VsWhere) {
        $VisualStudio = & $VsWhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($VisualStudio) {
            $CMake = Join-Path $VisualStudio 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
        }
    }
}
if (!$CMake -or !(Test-Path -LiteralPath $CMake)) {
    throw 'Install Visual Studio 2022 Build Tools with the C++ desktop workload and CMake.'
}

New-Item -ItemType Directory -Force -Path $Deps | Out-Null
if (!(Test-Path -LiteralPath $Archive)) {
    $Download = "$Archive.download"
    $Url = "https://release.files.ghostty.org/libghostty-vt/$GhosttyVersion/$Asset.zip"
    & curl.exe --fail --location --silent --show-error --retry 2 $Url -o $Download
    if ($LASTEXITCODE -ne 0) { throw "Ghostty download failed ($LASTEXITCODE)." }
    if ((Get-FileHash -LiteralPath $Download -Algorithm SHA256).Hash -ne $AssetHash) {
        throw 'Ghostty release SHA-256 mismatch.'
    }
    Move-Item -LiteralPath $Download -Destination $Archive
}
if ((Get-FileHash -LiteralPath $Archive -Algorithm SHA256).Hash -ne $AssetHash) {
    throw 'Cached Ghostty release SHA-256 mismatch.'
}
Expand-Archive -LiteralPath $Archive -DestinationPath $Deps -Force

function Invoke-CMake([string[]]$Arguments) {
    & $CMake @Arguments
    if ($LASTEXITCODE -ne 0) { throw "CMake failed ($LASTEXITCODE)." }
}

Invoke-CMake @('-S', $Project, '-B', $Build, '-G', 'Visual Studio 17 2022', '-A', 'x64',
    "-DGHOSTTY_ROOT=$Library", '-DBUILD_TESTING=ON')
Invoke-CMake @('--build', $Build, '--config', 'Release')
if (!$SkipTests) {
    if ($env:STILL_TEST_BASH) {
        & $env:STILL_TEST_BASH --version
        if ($LASTEXITCODE -ne 0) { throw 'The specified Git Bash fixture did not start.' }
        & (Join-Path (Split-Path -Parent $env:STILL_TEST_BASH) 'git.exe') --version
    } else {
        & git.exe --version
    }
    if ($LASTEXITCODE -ne 0) { throw 'Git for Windows is required by the integration tests.' }
    $CTest = Join-Path (Split-Path -Parent $CMake) 'ctest.exe'
    & $CTest --test-dir $Build --build-config Release --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "Tests failed ($LASTEXITCODE)." }
}
if (!$Package) { return }

if (!$InnoCompiler) {
    $InnoCompiler = @(
        (Join-Path $Deps 'InnoSetup\ISCC.exe')
        (Get-Command ISCC.exe -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source)
        (Join-Path ${env:ProgramFiles(x86)} 'Inno Setup 6\ISCC.exe')
        (Join-Path $env:ProgramFiles 'Inno Setup 6\ISCC.exe')
        (Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe')
    ) | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Leaf) } | Select-Object -First 1
}
if (!$InnoCompiler -or !(Test-Path -LiteralPath $InnoCompiler -PathType Leaf)) {
    throw 'Install Inno Setup 6.3 or newer, or supply -InnoCompiler with the path to ISCC.exe.'
}
$InnoCompiler = (Resolve-Path -LiteralPath $InnoCompiler).Path
if ($RequireSigned -and !$SigningThumbprint) { throw 'A signing certificate thumbprint is required.' }
if ($SigningThumbprint -and (!$SignTool -or !$TimestampUrl)) {
    throw 'Signing requires -SignTool and -TimestampUrl.'
}
function Sign-Binary([string]$Path) {
    if (!$SigningThumbprint) { return }
    & $SignTool sign /sha1 $SigningThumbprint /fd SHA256 /tr $TimestampUrl /td SHA256 $Path
    if ($LASTEXITCODE -ne 0) { throw "Signing failed ($LASTEXITCODE) for $Path." }
    & $SignTool verify /pa $Path
    if ($LASTEXITCODE -ne 0) { throw "Signature verification failed ($LASTEXITCODE) for $Path." }
}

$AppVersion = (Get-Content -LiteralPath (Join-Path $Build 'still-version.txt') -Raw).Trim()
$BaseName = "Still-Terminal-$AppVersion-win-x64"
$Dist = if ($OutputDirectory) { [IO.Path]::GetFullPath($OutputDirectory) } else { Join-Path $Project 'dist' }
$Bundle = Join-Path $Dist "$BaseName.zip"
$Installer = Join-Path $Dist "$BaseName-setup.exe"
$Checksums = Join-Path $Dist "SHA256SUMS-$AppVersion.txt"
New-Item -ItemType Directory -Force -Path $Dist | Out-Null
$Staging = Join-Path $Build ('package-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $Staging | Out-Null
try {
    Invoke-CMake @('--install', $Build, '--config', 'Release', '--prefix', $Staging)
    Sign-Binary (Join-Path $Staging 'Still.exe')
    $InstallerScript = Join-Path $Project 'installer\still.iss'
    & $InnoCompiler /Qp "/DStillVersion=$AppVersion" "/DPayloadDir=$Staging" "/O$Dist" "/F$BaseName-setup" $InstallerScript
    if ($LASTEXITCODE -ne 0) { throw "Inno Setup compilation failed ($LASTEXITCODE)." }
    Sign-Binary $Installer
    Compress-Archive -Path (Join-Path $Staging '*') -DestinationPath $Bundle -Force
    @($Bundle, $Installer) | ForEach-Object {
        $Hash = (Get-FileHash -LiteralPath $_ -Algorithm SHA256).Hash.ToLowerInvariant()
        "$Hash  $(Split-Path -Leaf $_)"
    } | Set-Content -LiteralPath $Checksums -Encoding ascii
} finally {
    $ResolvedStage = (Resolve-Path -LiteralPath $Staging).Path
    $ResolvedBuild = (Resolve-Path -LiteralPath $Build).Path.TrimEnd('\') + '\'
    if ($ResolvedStage.StartsWith($ResolvedBuild, [StringComparison]::OrdinalIgnoreCase)) {
        Remove-Item -LiteralPath $ResolvedStage -Recurse -Force
    }
}
$Bundle, $Installer, $Checksums
