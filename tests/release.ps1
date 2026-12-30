#Requires -Version 7.0
$ErrorActionPreference = 'Stop'

function Assert-Rejected([scriptblock]$Action, [string]$Reason) {
    try { & $Action } catch {
        if ($_.Exception.Message -like "*$Reason*") { return }
        throw
    }
    throw "Expected rejection for $Reason."
}

function Invoke-TestGit {
    git @args
    if ($LASTEXITCODE) { throw "Test git command failed: $args" }
}

$Root = Split-Path -Parent $PSScriptRoot
$Sandbox = Join-Path $Root "build/release-test-$([IO.Path]::GetRandomFileName())"
$SavedHome = $env:GNUPGHOME
$SavedOutput = $env:GITHUB_OUTPUT
$SavedConfig = $env:GIT_CONFIG_GLOBAL
$Gpg = (Get-Command gpg -ErrorAction SilentlyContinue).Source
if (!$Gpg -and $IsWindows) { $Gpg = "$env:ProgramFiles/Git/usr/bin/gpg.exe" }

New-Item -ItemType Directory -Path "$Sandbox/scripts" | Out-Null
Push-Location $Sandbox
try {
    $env:GNUPGHOME = ("$Sandbox/keys").Replace('\', '/')
    $Cygpath = Join-Path (Split-Path $Gpg) "cygpath.exe"
    if ($IsWindows -and (Test-Path $Cygpath)) { $env:GNUPGHOME = & $Cygpath -u $env:GNUPGHOME }
    $env:GITHUB_OUTPUT = "$Sandbox/output"
    $env:GIT_CONFIG_GLOBAL = "$Sandbox/global"
    New-Item -ItemType Directory -Path keys | Out-Null
    if (!$IsWindows) { chmod 700 keys }
    & $Gpg --batch --pinentry-mode loopback --passphrase '' --quick-gen-key 'Test <test@example.org>' ed25519 sign 1d
    if ($LASTEXITCODE) { throw 'Test key generation failed.' }
    $Key = ((& $Gpg --with-colons --list-keys | Select-String '^fpr:' | Select-Object -First 1) -split ':')[9]
    if (!$Key) { throw 'Missing test fingerprint.' }

    Copy-Item "$Root/scripts/release*.ps1", "$Root/scripts/tag-release.ps1" scripts
    Invoke-TestGit init --bare remote.git
    Invoke-TestGit init -b main
    Invoke-TestGit config user.name Test
    Invoke-TestGit config user.email test@example.org
    Invoke-TestGit config gpg.program $Gpg.Replace('\', '/')
    Invoke-TestGit config user.signingkey $Key
    Invoke-TestGit remote add origin "$Sandbox/remote.git"
    'project(StillTerminal VERSION 1.2.3 LANGUAGES C)', 'set(STILL_VERSION_SUFFIX "-alpha.1")' | Set-Content CMakeLists.txt
    Invoke-TestGit add CMakeLists.txt
    Invoke-TestGit commit -m 'test(release): prepare fixture'
    Invoke-TestGit push origin main
    $Commit = Invoke-TestGit rev-parse HEAD
    $Version = '1.2.3-alpha.1'
    $Tag = "v$Version"
    Assert-Rejected { ./scripts/tag-release.ps1 -Version '1.2.3-alpha.01' } 'Unsupported'
    Assert-Rejected { ./scripts/tag-release.ps1 -Version '1.2.3' } 'expected 1.2.3'
    Invoke-TestGit tag $Tag
    Assert-Rejected { ./scripts/tag-release.ps1 -Version $Version } 'annotated tag'
    Invoke-TestGit tag -f -a $Tag -m 'Unsigned'
    Assert-Rejected { ./scripts/tag-release.ps1 -Version $Version } 'untrusted'
    Invoke-TestGit tag -d $Tag
    Assert-Rejected { ./scripts/tag-release.ps1 -Version $Version } 'untrusted'
    if (Invoke-TestGit ls-remote --tags origin) { throw 'Untrusted tag was pushed.' }

    # Trust the ephemeral signer only in this isolated copy.
    $Common = 'scripts/release-common.ps1'
    (Get-Content $Common -Raw) -replace '[0-9A-F]{40}', $Key | Set-Content $Common
    Invoke-TestGit tag -d $Tag
    ./scripts/tag-release.ps1 -Version $Version
    ./scripts/release.ps1 -Tag $Tag -Commit $Commit
    if ('prerelease=true' -cnotin (Get-Content output)) { throw 'Missing prerelease flag.' }
    Assert-Rejected { ./scripts/tag-release.ps1 -Version $Version } 'already exists'
    Assert-Rejected { ./scripts/release.ps1 -Tag v1.2.3 -Commit $Commit } 'Expected v1.2.3-alpha.1'
    Assert-Rejected {
        ./scripts/release.ps1 -Tag $Tag -Commit $Commit -ExpectedObject ('0' * 40) -ReleaseVersion $Version -Directory . -Repository test/test
    } 'tag changed'
    Invoke-TestGit commit --allow-empty -m 'test(release): create unmerged commit'
    $Unmerged = Invoke-TestGit rev-parse HEAD
    Assert-Rejected { ./scripts/release.ps1 -Tag $Tag -Commit $Unmerged } 'history'
    'project(StillTerminal VERSION 1.2.3 LANGUAGES C)', 'set(STILL_VERSION_SUFFIX "")' | Set-Content CMakeLists.txt
    Invoke-TestGit commit -am 'test(release): prepare stable version'
    Invoke-TestGit push origin main
    ./scripts/tag-release.ps1 -Version 1.2.3
    ./scripts/release.ps1 -Tag v1.2.3 -Commit (Invoke-TestGit rev-parse HEAD)
    if ('prerelease=false' -cnotin (Get-Content output)) { throw 'Missing stable flag.' }
    Assert-Rejected { ./scripts/release.ps1 -Tag $Tag -Commit $Commit } 'newer tag'
    Write-Host 'Release checks passed.'
} finally {
    Pop-Location
    $env:GNUPGHOME = $SavedHome
    $env:GITHUB_OUTPUT = $SavedOutput
    $env:GIT_CONFIG_GLOBAL = $SavedConfig
}
