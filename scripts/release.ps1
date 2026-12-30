#Requires -Version 7.0
[CmdletBinding(DefaultParameterSetName = 'Plan')]
param(
    [Parameter(Mandatory)][string]$Tag,
    [Parameter(Mandatory, ParameterSetName = 'Publish')][string]$ExpectedObject,
    [Parameter(Mandatory)]
    [ValidatePattern('\A[0-9a-f]{40}\z')][string]$Commit,
    [Parameter(Mandatory, ParameterSetName = 'Publish')][string]$ReleaseVersion,
    [Parameter(Mandatory, ParameterSetName = 'Publish')][string]$Directory,
    [Parameter(Mandatory, ParameterSetName = 'Publish')]
    [ValidatePattern('\A[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+\z')][string]$Repository
)

$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/release-common.ps1"

$Current = Read-ReleaseVersion $Commit
if ($Tag -cne $Current.Tag) { throw "Expected $($Current.Tag) at $Commit." }
git -C $Project merge-base --is-ancestor $Commit refs/remotes/origin/main
if ($LASTEXITCODE -ne 0) { throw 'Release commit must be in the history of origin/main.' }
$TagObject = Get-VerifiedTagObject $Tag $Commit

function Assert-RemoteTag {
    $Refs = @(Get-RemoteTags)
    if (!($Refs -ccontains "$TagObject`trefs/tags/$Tag")) {
        throw "Remote tag $Tag is missing or changed."
    }
    Assert-ReleaseOrder $Current $Refs
}

Assert-RemoteTag
if ($PSCmdlet.ParameterSetName -eq 'Plan') {
    $Prerelease = $Current.Prerelease.ToString().ToLowerInvariant()
    if ($env:GITHUB_OUTPUT) {
        "version=$($Current.Text)", "prerelease=$Prerelease", "object=$TagObject" >> $env:GITHUB_OUTPUT
    }
    Write-Host "Verified $Tag at $Commit."
    return
}

if ($ExpectedObject -cne $TagObject) { throw 'The tag changed after verification.' }
if ($ReleaseVersion -cne $Current.Text) { throw 'The planned version differs from the version at the release commit.' }
$Title = "Still Terminal $Tag"
$Api = "repos/$Repository"

function Invoke-Gh([string[]]$Arguments) {
    $Result = & gh @Arguments
    if ($LASTEXITCODE -ne 0) { throw "GitHub CLI failed ($LASTEXITCODE) running '$($Arguments[0]) $($Arguments[1])'." }
    return $Result
}

$Directory = (Resolve-Path -LiteralPath $Directory).Path
$Hashes = [System.Collections.Generic.Dictionary[string, string]]::new([StringComparer]::Ordinal)
foreach ($Architecture in 'x64', 'arm64') {
    $Suffix = "$ReleaseVersion-win-$Architecture"
    $Bundle = "Still-Terminal-$Suffix.zip"
    $Installer = "Still-Terminal-$Suffix-setup.exe"
    $Checksums = "SHA256SUMS-$Suffix.txt"
    $Metadata = "PROVENANCE-$Suffix.json"
    foreach ($Name in $Bundle, $Installer, $Checksums, $Metadata) {
        $Hashes.Add($Name, (Get-FileHash -LiteralPath (Join-Path $Directory $Name) -Algorithm SHA256).Hash.ToLowerInvariant())
    }
    $Lines = @(Get-Content -LiteralPath (Join-Path $Directory $Checksums))
    if ($Lines.Count -ne 2 -or "$($Hashes[$Bundle])  $Bundle" -cnotin $Lines -or
        "$($Hashes[$Installer])  $Installer" -cnotin $Lines) {
        throw "The $Architecture ZIP and installer do not match the checksum manifest."
    }
    $Provenance = Get-Content -LiteralPath (Join-Path $Directory $Metadata) -Raw | ConvertFrom-Json
    if ($Provenance.architecture -cne $Architecture -or $Provenance.version -cne $ReleaseVersion -or
        $Provenance.sourceCommit -cne $Commit -or $Provenance.sourceDirty -isnot [bool] -or
        $Provenance.sourceDirty -or $Provenance.ctest -cne 'passed') {
        throw "The $Architecture package provenance does not identify the clean, tested release commit."
    }
}
$Names = @($Hashes.Keys)

function Get-VerifiedReleaseAssets($ReleaseId) {
    $Assets = @(Invoke-Gh @('api', '--paginate', "$Api/releases/$ReleaseId/assets?per_page=100", '--jq', '.[]') |
        ForEach-Object { $_ | ConvertFrom-Json })
    foreach ($Asset in $Assets) {
        if (!$Hashes.ContainsKey($Asset.name) -or $Asset.state -cne 'uploaded' -or
            $Asset.digest -cnotmatch '\Asha256:[0-9a-f]{64}\z' -or
            $Asset.digest -cne "sha256:$($Hashes[$Asset.name])") {
            throw "Release asset '$($Asset.name)' has unexpected metadata or a mismatched digest."
        }
        $Asset.name
    }
}

$Releases = @(Invoke-Gh @('api', '--paginate', "$Api/releases?per_page=100", '--jq', '.[] | {id, tag_name, draft, prerelease}') |
    ForEach-Object { $_ | ConvertFrom-Json })
$MatchingReleases = @($Releases | Where-Object { $_.tag_name -ceq $Tag })
if ($MatchingReleases.Count -gt 1) { throw "Multiple releases already exist for $Tag." }
$Release = $MatchingReleases | Select-Object -First 1
$Uploaded = @()
if ($Release) {
    if ($Release.prerelease -ne $Current.Prerelease) { throw "Existing release metadata conflicts with $Tag." }
    $Uploaded = @(Get-VerifiedReleaseAssets $Release.id)
    if (!$Release.draft) {
        if ($Uploaded.Count -ne $Names.Count) { throw "Published release $Tag is missing assets." }
        Write-Host "$Tag is already published from $Commit."
        return
    }
}

$RemoteVersions = @(Get-ReleaseTagVersions @(Get-RemoteTags))

if (!$Release) {
    $PublishedTags = @($Releases | Where-Object { !$_.draft } | ForEach-Object { $_.tag_name })
    $NotesBase = $RemoteVersions | Where-Object {
        $_.Tag -cin $PublishedTags -and ($Current.Prerelease -or !$_.Prerelease) -and
        (Compare-ReleaseVersion $_ $Current) -lt 0
    } | Sort-Object Number, Channel, Sequence -Descending | Select-Object -First 1
    $Create = @('release', 'create', $Tag, '--repo', $Repository, '--verify-tag', '--draft', '--latest=false',
        '--title', $Title, '--generate-notes')
    if ($Current.Prerelease) { $Create += '--prerelease' }
    if ($NotesBase) { $Create += @('--notes-start-tag', $NotesBase.Tag) }
    Invoke-Gh $Create | Out-Host
    $Release = Invoke-Gh @('release', 'view', $Tag, '--repo', $Repository, '--json', 'databaseId,isDraft') | ConvertFrom-Json
    if (!$Release.isDraft) { throw "Expected a draft release for $Tag." }
    $ReleaseId = $Release.databaseId
} else {
    $ReleaseId = $Release.id
}

$Missing = @($Names | Where-Object { $_ -cnotin $Uploaded } | ForEach-Object { Join-Path $Directory $_ })
if ($Missing.Count) {
    Invoke-Gh (@('release', 'upload', $Tag, '--repo', $Repository) + $Missing) | Out-Host
}
if (@(Get-VerifiedReleaseAssets $ReleaseId).Count -ne $Names.Count) {
    throw "Draft $Tag is missing verified assets."
}
Assert-RemoteTag
$Latest = if ($Current.Prerelease) { 'false' } else { 'true' }
Invoke-Gh @('api', '--method', 'PATCH', "$Api/releases/$ReleaseId", '-F', 'draft=false',
    '-f', "make_latest=$Latest", '-f', "target_commitish=$Commit", '--jq', '.html_url') | Out-Host
