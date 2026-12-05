param([switch]$Package, [switch]$SkipTests)

$ErrorActionPreference = 'Stop'
$Project = Split-Path -Parent $PSScriptRoot
$Version = '1.0.2'
$Asset = "ghostty-vt-$Version-x86_64-windows-gnu"
$AssetHash = 'F16EC4C167631E7FEB24B9793D1F4B8E9B922E959C900DEE984B111BB94A8FA8'
$Deps = Join-Path $Project '.builddeps'
$Archive = Join-Path $Deps 'ghostty.zip'
$Library = Join-Path $Deps $Asset
$Build = Join-Path $Project 'build'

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
    $Url = "https://release.files.ghostty.org/libghostty-vt/$Version/$Asset.zip"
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
    $CTest = Join-Path (Split-Path -Parent $CMake) 'ctest.exe'
    & $CTest --test-dir $Build --build-config Release --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "Tests failed ($LASTEXITCODE)." }
}
if (!$Package) { return }

$Dist = Join-Path $Project 'dist'
$Release = Join-Path $Dist 'Still-Terminal-0.1.2-win-x64'
New-Item -ItemType Directory -Force -Path $Release | Out-Null
Invoke-CMake @('--install', $Build, '--config', 'Release', '--prefix', $Release)
if (Test-Path -LiteralPath (Join-Path $Project 'PERFORMANCE.md')) {
    Copy-Item -LiteralPath (Join-Path $Project 'PERFORMANCE.md') -Destination $Release
}
$Bundle = "$Release.zip"
Compress-Archive -Path (Join-Path $Release '*') -DestinationPath $Bundle -Force
Write-Output $Bundle
