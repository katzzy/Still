param(
    [ValidateSet('x64', 'arm64')][string]$Architecture = 'x64',
    [switch]$Package,
    [switch]$PackageIdentity,
    [switch]$InstallLifecycle,
    [switch]$SkipTests,
    [switch]$WarningsAsErrors,
    [string]$InnoCompiler,
    [string]$BuildDirectory,
    [string]$OutputDirectory,
    [string]$DependencyDirectory,
    [string]$GhosttyManifest,
    [string]$ConptyManifest,
    [string]$SignTool,
    [ValidatePattern('^[0-9a-fA-F]{40}$')][string]$SigningThumbprint,
    [string]$TimestampUrl,
    [switch]$RequireSigned,
    [switch]$Analyze,
    [switch]$FuzzAddressSanitizer,
    [ValidateRange(1, 65536)][int]$CompilerJobs = 1
)

$ErrorActionPreference = 'Stop'
if ($InstallLifecycle -and !$Package) { throw '-InstallLifecycle requires -Package.' }
$Publisher = ''
if ($PackageIdentity) {
    if (!$Package -or !$SigningThumbprint -or !$SignTool -or !$TimestampUrl) {
        throw '-PackageIdentity requires -Package, -SigningThumbprint, -SignTool and -TimestampUrl.'
    }
    $cert = Get-Item -LiteralPath "Cert:\CurrentUser\My\$SigningThumbprint"
    $Publisher = $cert.Subject
    $MakeAppx = Join-Path (Split-Path (Get-Command $SignTool).Source) 'makeappx.exe'
    if (!(Test-Path -LiteralPath $MakeAppx -PathType Leaf)) { throw 'MakeAppx must be beside SignTool.' }
}
$Project = Split-Path -Parent $PSScriptRoot

function Read-DependencyPin([string]$Manifest, [switch]$OpenConsole) {
    $Pin = Get-Content -LiteralPath $Manifest -Raw | ConvertFrom-Json
    if ($Pin.version -isnot [string] -or $Pin.version -cnotmatch '\A[0-9]+\.[0-9]+\.[0-9]+\z') {
        throw "Invalid dependency version in $Manifest"
    }
    $Digests = @('archiveSha256', 'dllSha256')
    if ($OpenConsole) { $Digests += 'hostSha256' }
    foreach ($Name in $Digests) {
        if ($Pin.$Name -isnot [string] -or $Pin.$Name -cnotmatch '\A[a-f0-9]{64}\z') {
            throw "Invalid $Name in $Manifest"
        }
    }
    return $Pin
}

function Get-VerifiedArchive([string]$Url, [string]$Path, [string]$Sha256) {
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) {
        $Download = "$Path.$([Guid]::NewGuid().ToString('N')).download"
        try {
            & curl.exe --fail --location --silent --show-error --retry 2 $Url -o $Download
            if ($LASTEXITCODE -ne 0) { throw "Download failed ($LASTEXITCODE) for $Url." }
            if ((Get-FileHash -LiteralPath $Download -Algorithm SHA256).Hash -ne $Sha256) {
                throw "Downloaded archive SHA-256 mismatch for $Url."
            }
            try {
                [IO.File]::Move($Download, $Path)
                return
            } catch [IO.IOException] {
                if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { throw }
            }
        } finally {
            if (Test-Path -LiteralPath $Download) { Remove-Item -LiteralPath $Download -Force }
        }
    }
    if ((Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -ne $Sha256) {
        throw "Cached archive SHA-256 mismatch for $Path."
    }
}

$Architecture = $Architecture.ToLowerInvariant()
$PinSuffix = ''
$GhosttyArch = 'x86_64'
$Platform = 'x64'
$Tools = 'x86.x64'
if ($Architecture -eq 'arm64') {
    $PinSuffix = '-arm64'
    $GhosttyArch = 'aarch64'
    $Platform = 'ARM64'
    $Tools = 'ARM64'
    if (!$BuildDirectory) { $BuildDirectory = Join-Path $Project 'build\arm64' }
}
if (!$GhosttyManifest) { $GhosttyManifest = Join-Path $Project "ghostty-dependency$PinSuffix.json" }
if (!$ConptyManifest) { $ConptyManifest = Join-Path $Project "conpty-dependency$PinSuffix.json" }
$GhosttyManifest = (Resolve-Path -LiteralPath $GhosttyManifest).Path
$ConptyManifest = (Resolve-Path -LiteralPath $ConptyManifest).Path
$Ghostty = Read-DependencyPin $GhosttyManifest
$Conpty = Read-DependencyPin $ConptyManifest -OpenConsole
$GhosttyVersion = $Ghostty.version
$Asset = "ghostty-vt-$GhosttyVersion-$GhosttyArch-windows-gnu"
$AssetHash = $Ghostty.archiveSha256
$Deps = if ($DependencyDirectory) { [IO.Path]::GetFullPath($DependencyDirectory) } else { Join-Path $Project '.builddeps' }
$Archive = Join-Path $Deps "$Asset.zip"
$Build = if ($BuildDirectory) { [IO.Path]::GetFullPath($BuildDirectory) } else { Join-Path $Project 'build' }

function Get-PackageSource([string]$PublishStage) {
    # Hash the paths and contents that can be edited without changing HEAD.
    $Commit = & git.exe -C $Project rev-parse --verify HEAD
    if ($LASTEXITCODE -ne 0) { throw 'Packaging requires a Git checkout with a source commit.' }
    $Status = @(& git.exe -C $Project -c core.quotepath=false status --porcelain --untracked-files=no)
    if ($LASTEXITCODE -ne 0) { throw 'Could not read the source status.' }
    $Changes = @(& git.exe -C $Project diff --no-ext-diff --no-textconv --binary HEAD --)
    if ($LASTEXITCODE -ne 0) { throw 'Could not read the source changes.' }
    $SourcePaths = @('.')
    $ProjectPrefix = $Project.TrimEnd('\', '/') + '\'
    if ($PublishStage.StartsWith($ProjectPrefix, [StringComparison]::OrdinalIgnoreCase)) {
        # The temporary publish directory can sit beside dist at the checkout root.
        $StageRelative = $PublishStage.Substring($ProjectPrefix.Length).Replace('\', '/')
        $SourcePaths += ":(top,exclude,literal,icase)$StageRelative"
    }
    $Untracked = @(& git.exe -C $Project -c core.quotepath=false ls-files --others --exclude-standard -- @SourcePaths)
    if ($LASTEXITCODE -ne 0) { throw 'Could not list untracked source files.' }
    $Contents = @($Untracked | ForEach-Object {
        "$_ $((Get-FileHash -LiteralPath (Join-Path $Project $_) -Algorithm SHA256).Hash)"
    })
    [pscustomobject]@{ Commit = $Commit; Dirty = [bool]($Status.Count -or $Untracked.Count); Status = $Status
                      Changes = $Changes; Untracked = $Contents }
}

function Assert-PackageDestination([string]$Dist) {
    if ($Dist -match '^[a-zA-Z]:$' -or (Test-Path -LiteralPath $Dist)) {
        throw "Package output already exists or is invalid. Use a fresh -OutputDirectory: $Dist"
    }
    $Parent = [IO.Directory]::GetParent($Dist)
    if (!$Parent) { throw "Package output must have a parent directory: $Dist" }
}

if ($Package) {
    $RunId = [Guid]::NewGuid().ToString('N')
    if ($OutputDirectory) {
        $Dist = [IO.Path]::GetFullPath($OutputDirectory).TrimEnd('\', '/')
        Assert-PackageDestination $Dist
        $Parent = [IO.Directory]::GetParent($Dist)
    } else {
        $Root = Join-Path $Project 'dist'
        if ($Architecture -eq 'arm64') { $Root = Join-Path $Root $Architecture }
        $Parent = [IO.DirectoryInfo]$Root
    }
    $PublishStage = Join-Path $Parent.FullName ".still-package-$RunId"
    $Source = Get-PackageSource $PublishStage
}
[void][IO.Directory]::CreateDirectory($Build)
$BuildLock = [IO.File]::Open((Join-Path $Build '.still-build.lock'), 'OpenOrCreate', 'ReadWrite', 'None')
try {

$VsWhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (!(Test-Path -LiteralPath $VsWhere -PathType Leaf)) {
    throw 'Install Visual Studio or Visual Studio Build Tools with the Desktop development with C++ workload.'
}
$VsJson = & $VsWhere -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.$Tools -format json
if ($LASTEXITCODE -ne 0) { throw "Visual Studio discovery failed ($LASTEXITCODE)." }
$Installations = @($VsJson | Out-String | ConvertFrom-Json |
    Where-Object { ([version]$_.installationVersion).Major -ge 17 } |
    Sort-Object { [version]$_.installationVersion } -Descending)
if (!$Installations.Count) { throw "No Visual Studio 2022 or newer installation with MSVC $Architecture tools was found." }

$Cache = Join-Path $Build 'CMakeCache.txt'
$CachedGenerator = $CachedInstance = ''
if (Test-Path -LiteralPath $Cache -PathType Leaf) {
    foreach ($Line in Get-Content -LiteralPath $Cache) {
        if ($Line -match '^CMAKE_GENERATOR:INTERNAL=(.+)$') { $CachedGenerator = $Matches[1] }
        if ($Line -match '^CMAKE_GENERATOR_INSTANCE:INTERNAL=(.+)$') { $CachedInstance = $Matches[1] }
    }
}

$PathCMake = (Get-Command cmake.exe -ErrorAction SilentlyContinue).Source
$CMake = $Generator = $Instance = ''
foreach ($Installation in $Installations) {
    $Major = ([version]$Installation.installationVersion).Major
    $CandidateInstance = $Installation.installationPath.Replace('\', '/').TrimEnd('/')
    if ($CachedInstance -and $CachedInstance.Replace('\', '/').TrimEnd('/') -ne $CandidateInstance) { continue }
    $BundledCMake = Join-Path $Installation.installationPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
    foreach ($Candidate in @($PathCMake, $BundledCMake)) {
        if (!$Candidate -or !(Test-Path -LiteralPath $Candidate -PathType Leaf)) { continue }
        $Capabilities = & $Candidate -E capabilities
        if ($LASTEXITCODE -ne 0) { continue }
        $Supported = ($Capabilities | Out-String | ConvertFrom-Json).generators |
            Where-Object { $_.name -match "^Visual Studio ${Major}( |$)" } | Select-Object -First 1
        if (!$Supported -or ($CachedGenerator -and $CachedGenerator -ne $Supported.name)) { continue }
        $CMake = $Candidate
        $Generator = $Supported.name
        $Instance = $CandidateInstance
        break
    }
    if ($CMake) { break }
}
if (!$CMake) {
    if ($CachedGenerator) { throw "The cached generator '$CachedGenerator' or its Visual Studio instance is unavailable. Use -BuildDirectory with a fresh directory." }
    throw 'No CMake installation supports the installed Visual Studio. Visual Studio 2026 requires CMake 4.2 or later.'
}
Write-Output "CMake generator: $Generator ($Instance)"

New-Item -ItemType Directory -Force -Path $Deps | Out-Null
$GhosttyUrl = "https://release.files.ghostty.org/libghostty-vt/$GhosttyVersion/$Asset.zip"
Get-VerifiedArchive $GhosttyUrl $Archive $AssetHash

$ConptyVersion = $Conpty.version
$ConptyName = 'microsoft.windows.console.conpty'
$ConptyRoot = Join-Path $Deps "$ConptyName-$ConptyVersion"
$ConptyArchive = "$ConptyRoot.nupkg"
$ConptyUrl = "https://api.nuget.org/v3-flatcontainer/$ConptyName/$ConptyVersion/$ConptyName.$ConptyVersion.nupkg"
Get-VerifiedArchive $ConptyUrl $ConptyArchive $Conpty.archiveSha256
$ConptyFiles = [ordered]@{
    "runtimes/win-$Architecture/native/conpty.dll" = $Conpty.dllSha256
    "build/native/runtimes/$Architecture/OpenConsole.exe" = $Conpty.hostSha256
}
$ConptyLock = [IO.File]::Open("$ConptyRoot.lock", 'OpenOrCreate', 'ReadWrite', 'None')
try {
    $Extract = $false
    foreach ($Name in $ConptyFiles.Keys) {
        $File = Join-Path $ConptyRoot $Name
        if (!(Test-Path -LiteralPath $File -PathType Leaf) -or (Get-FileHash -LiteralPath $File).Hash -ne $ConptyFiles[$Name]) {
            $Extract = $true
        }
    }
    if ($Extract) {
        New-Item -ItemType Directory -Force -Path $ConptyRoot | Out-Null
        & tar.exe -xf $ConptyArchive -C $ConptyRoot @($ConptyFiles.Keys)
        if ($LASTEXITCODE -ne 0) { throw "Microsoft ConPTY extraction failed ($LASTEXITCODE)." }
    }
} finally {
    $ConptyLock.Dispose()
}

function Invoke-CMake([string[]]$Arguments) {
    & $CMake @Arguments
    if ($LASTEXITCODE -ne 0) { throw "CMake failed ($LASTEXITCODE)." }
}

$WarningMode = if ($WarningsAsErrors) { 'ON' } else { 'OFF' }
$AnalysisMode = if ($Analyze) { 'ON' } else { 'OFF' }
$FuzzAsanMode = if ($FuzzAddressSanitizer) { 'ON' } else { 'OFF' }
$Phase = [Diagnostics.Stopwatch]::StartNew()
Invoke-CMake @('-S', $Project, '-B', $Build, '-G', $Generator, '-A', $Platform,
    "-DCMAKE_GENERATOR_INSTANCE=$Instance",
    "-DGHOSTTY_METADATA=$GhosttyManifest", "-DCONPTY_METADATA=$ConptyManifest",
    "-DGHOSTTY_ARCHIVE=$Archive", "-DCONPTY_ROOT=$ConptyRoot", '-DBUILD_TESTING=ON',
    "-DCMAKE_COMPILE_WARNING_AS_ERROR=$WarningMode",
    "-DSTILL_ENABLE_ANALYSIS=$AnalysisMode", "-DSTILL_FUZZ_ASAN=$FuzzAsanMode",
    "-DSTILL_PUBLISHER=$Publisher",
    "-DSTILL_MSVC_COMPILE_JOBS=$CompilerJobs")
Write-Host ('Configure took {0:F1}s' -f $Phase.Elapsed.TotalSeconds)
if ($Package) {
    $AppVersion = (Get-Content -LiteralPath (Join-Path $Build 'still-version.txt') -Raw).Trim()
    if (!$OutputDirectory) { $Dist = Join-Path $Parent.FullName $AppVersion }
    Assert-PackageDestination $Dist
}
$Phase.Restart()
Invoke-CMake @('--build', $Build, '--config', 'Release')
Write-Host ('Build took {0:F1}s with up to {1} MSVC compile jobs per target' -f $Phase.Elapsed.TotalSeconds, $CompilerJobs)
$CTestStatus = 'skipped'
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
    $Phase.Restart()
    & $CTest --test-dir $Build --build-config Release --output-on-failure --no-tests=error
    $TestExit = $LASTEXITCODE
    Write-Host ('CTest took {0:F1}s' -f $Phase.Elapsed.TotalSeconds)
    if ($TestExit -ne 0) {
        $TestLog = Join-Path $Build 'Testing\Temporary\LastTest.log'
        if (Test-Path -LiteralPath $TestLog -PathType Leaf) { Get-Content -LiteralPath $TestLog -Tail 180 }
        throw "Tests failed ($TestExit)."
    }
    $CTestStatus = 'passed'
}
if (!$Package) { return }

$Phase.Restart()
if (!$InnoCompiler) {
    $InnoCompiler = @(
        (Join-Path $Deps 'InnoSetup\ISCC.exe')
        (Get-Command ISCC.exe -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source)
        foreach ($MajorVersion in 7, 6) {
            $CompilerPath = "Inno Setup $MajorVersion\ISCC.exe"
            Join-Path ${env:ProgramFiles(x86)} $CompilerPath
            Join-Path $env:ProgramFiles $CompilerPath
            Join-Path $env:LOCALAPPDATA "Programs\$CompilerPath"
        }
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

$NumericVersion = ($AppVersion -split '-', 2)[0]
$BaseName = "Still-Terminal-$AppVersion-win-$Architecture"
[void][IO.Directory]::CreateDirectory($Parent.FullName)
$Staging = Join-Path $Build "package-$RunId"
$Bundle = Join-Path $PublishStage "$BaseName.zip"
$Installer = Join-Path $PublishStage "$BaseName-setup.exe"
$Checksums = Join-Path $PublishStage "SHA256SUMS-$AppVersion-win-$Architecture.txt"
$ProvenancePath = Join-Path $PublishStage "PROVENANCE-$AppVersion-win-$Architecture.json"
try {
    New-Item -ItemType Directory -Path $Staging, $PublishStage | Out-Null
    Invoke-CMake @('--install', $Build, '--config', 'Release', '--prefix', $Staging)
    Sign-Binary (Join-Path $Staging 'Still.exe')
    Compress-Archive -Path (Join-Path $Staging '*') -DestinationPath $Bundle -Force
    $PortableHash = (Get-FileHash -LiteralPath $Bundle).Hash
    $PortableDigest = [Convert]::ToBase64String([byte[]](
        [regex]::Matches($PortableHash, '..') | ForEach-Object { [Convert]::ToByte($_.Value, 16) }
    ))
    $InstallerScript = Join-Path $Project 'installer\still.iss'
    $PayloadFiles = Join-Path $Build 'installer-files.iss'
    $identityArgs = @()
    $identityFiles = @()
    if ($PackageIdentity) {
        $identity = Join-Path $Staging 'identity'
        & (Join-Path $PSScriptRoot 'pack-identity.ps1') -Build $Build -Output $identity -MakeAppx $MakeAppx
        $identityArgs = @("/DIdentityDir=$identity")
        foreach ($name in 'StillExplorer.dll', 'StillIdentity.exe', 'Still.Identity.msix') {
            $path = Join-Path $identity $name
            Sign-Binary $path
            $identityFiles += $path
        }
    }
    & $InnoCompiler @identityArgs /Qp "/DStillVersion=$AppVersion" "/DStillNumericVersion=$NumericVersion" `
        "/DStillArch=$Architecture" "/DPayloadDir=$Staging" "/DPayloadFiles=$PayloadFiles" `
        "/DPortableSha256=$PortableDigest" "/O$PublishStage" "/F$BaseName-setup" $InstallerScript
    if ($LASTEXITCODE -ne 0) { throw "Inno Setup compilation failed ($LASTEXITCODE)." }
    Sign-Binary $Installer
    $provenance = [ordered]@{
        architecture = $Architecture
        packageIdentity = [bool]$PackageIdentity
        version = $AppVersion
        sourceCommit = $Source.Commit
        sourceDirty = $Source.Dirty
        ctest = $CTestStatus
        compiler = (Get-Content -LiteralPath (Join-Path $Build 'still-compiler.txt') -Raw).Trim()
        inno = [ordered]@{
            banner = [string](& $InnoCompiler '/?' 2>$null | Select-Object -First 1)
            fileVersion = (Get-Item -LiteralPath $InnoCompiler).VersionInfo.FileVersion
            sha256 = (Get-FileHash -LiteralPath $InnoCompiler).Hash.ToLowerInvariant()
        }
        ghostty = $Ghostty
        conpty = $Conpty
        payloadSha256 = [ordered]@{}
        signatures = [ordered]@{}
    }
    foreach ($file in (Get-ChildItem -LiteralPath $Staging -Recurse -File | Sort-Object FullName)) {
        $relative = $file.FullName.Substring($Staging.Length + 1).Replace('\', '/')
        if ($relative.StartsWith('identity/')) { continue }
        $provenance.payloadSha256[$relative] = (Get-FileHash -LiteralPath $file.FullName).Hash.ToLowerInvariant()
    }
    foreach ($file in @((Join-Path $Staging 'Still.exe'), $Installer) + $identityFiles) {
        $signature = Get-AuthenticodeSignature -LiteralPath $file
        $provenance.signatures[(Split-Path -Leaf $file)] = @{
            status = [string]$signature.Status
            thumbprint = $signature.SignerCertificate.Thumbprint
        }
    }
    $provenance | ConvertTo-Json -Depth 5 |
        Set-Content -LiteralPath $ProvenancePath -Encoding utf8
    @($Bundle, $Installer) | ForEach-Object {
        $Hash = (Get-FileHash -LiteralPath $_ -Algorithm SHA256).Hash.ToLowerInvariant()
        "$Hash  $(Split-Path -Leaf $_)"
    } | Set-Content -LiteralPath $Checksums -Encoding ascii
    & (Join-Path $PSScriptRoot 'verify-package.ps1') -Directory $PublishStage `
        -RequireSigned:$RequireSigned -InstallLifecycle:$InstallLifecycle -ExpectIdentity:$PackageIdentity
    $SourceAfter = Get-PackageSource $PublishStage
    if (($Source | ConvertTo-Json -Depth 3 -Compress) -cne ($SourceAfter | ConvertTo-Json -Depth 3 -Compress)) {
        throw 'Source changed during the build or packaging. Rebuild from a stable checkout.'
    }
    # The same-volume directory rename publishes the whole set in one move.
    # An existing destination, including one published concurrently, wins.
    [IO.Directory]::Move($PublishStage, $Dist)
} finally {
    foreach ($Entry in @(@{ Path = $Staging; Root = $Build }, @{ Path = $PublishStage; Root = $Parent.FullName })) {
        if (!(Test-Path -LiteralPath $Entry.Path -PathType Container)) { continue }
        $Resolved = (Resolve-Path -LiteralPath $Entry.Path).Path
        $Root = (Resolve-Path -LiteralPath $Entry.Root).Path.TrimEnd('\') + '\'
        if ($Resolved.StartsWith($Root, [StringComparison]::OrdinalIgnoreCase)) {
            Remove-Item -LiteralPath $Resolved -Recurse -Force
        }
    }
}
Write-Host ('Packaging and verification took {0:F1}s' -f $Phase.Elapsed.TotalSeconds)
foreach ($File in $Bundle, $Installer, $Checksums, $ProvenancePath) {
    Join-Path $Dist (Split-Path -Leaf $File)
}
} finally {
    $BuildLock.Dispose()
}
