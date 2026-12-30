#Requires -Version 7.0
[CmdletBinding(DefaultParameterSetName = 'Plan')]
param(
    [Parameter(Mandatory, ParameterSetName = 'Plan')]
    [ValidatePattern('\A[0-9a-f]{40}\z')][string]$Before,
    [Parameter(Mandatory)]
    [ValidatePattern('\A[0-9a-f]{40}\z')][string]$Commit,
    [Parameter(Mandatory, ParameterSetName = 'Publish')][string]$ReleaseVersion,
    [Parameter(Mandatory, ParameterSetName = 'Publish')][string]$Directory,
    [Parameter(Mandatory, ParameterSetName = 'Publish')]
    [ValidatePattern('\A[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+\z')][string]$Repository
)

$ErrorActionPreference = 'Stop'
$Project = Split-Path -Parent $PSScriptRoot
$Number = '(?:0|[1-9][0-9]*)'
$VersionPattern = "\A(?<number>$Number\.$Number\.$Number)(?:-(?<channel>alpha|beta|rc)\.(?<sequence>[1-9][0-9]*))?\z"
$ChannelOrder = @{ alpha = 0; beta = 1; rc = 2; stable = 3 }

function ConvertTo-ReleaseVersion([string]$Text) {
    if ($Text -cnotmatch $VersionPattern) { return }
    $ChannelName = if ($Matches.channel) { $Matches.channel } else { 'stable' }
    [pscustomobject]@{
        Text = $Text
        Tag = "v$Text"
        Prerelease = $ChannelName -ne 'stable'
        Number = [version]$Matches.number
        Channel = $ChannelOrder[$ChannelName]
        Sequence = [bigint]($Matches.sequence ?? '0')
    }
}

function Compare-ReleaseVersion($Left, $Right) {
    $NumericOrder = $Left.Number.CompareTo($Right.Number)
    if ($NumericOrder) { return $NumericOrder }
    $StageOrder = $Left.Channel.CompareTo($Right.Channel)
    if ($StageOrder) { return $StageOrder }
    return $Left.Sequence.CompareTo($Right.Sequence)
}

function Read-ReleaseVersion([string]$Revision) {
    $Source = & git -C $Project show "${Revision}:CMakeLists.txt"
    if ($LASTEXITCODE -ne 0) { throw "Could not read the version at $Revision." }
    $Source = $Source -join "`n"
    $ProjectVersion = [regex]::Matches($Source, '(?m)^\s*project\(StillTerminal[ \t]+VERSION[ \t]+([^\s)]+)')
    $Suffix = [regex]::Matches($Source, '(?m)^\s*set\(STILL_VERSION_SUFFIX[ \t]+"([^"]*)"[ \t]*\)')
    if ($ProjectVersion.Count -ne 1 -or $Suffix.Count -ne 1) {
        throw "Expected one project version and one STILL_VERSION_SUFFIX at $Revision."
    }
    $Text = $ProjectVersion[0].Groups[1].Value + $Suffix[0].Groups[1].Value
    $Parsed = ConvertTo-ReleaseVersion $Text
    if (!$Parsed) { throw "Unsupported Still release version '$Text' at $Revision." }
    return $Parsed
}

function Get-RemoteTags {
    $Refs = & git -C $Project ls-remote --refs --tags origin
    if ($LASTEXITCODE -ne 0) { throw 'Could not read release tags from origin.' }
    return $Refs
}

function Get-ReleaseTagVersions([string[]]$Refs) {
    foreach ($Ref in $Refs) {
        if ($Ref -cmatch '\trefs/tags/v(.+)\z') {
            ConvertTo-ReleaseVersion $Matches[1]
        }
    }
}

$Current = Read-ReleaseVersion $Commit
if ($PSCmdlet.ParameterSetName -eq 'Plan') {
    if ($Before -eq ('0' * 40)) {
        Write-Host 'A branch creation does not request a release.'
        return
    }
    & git -C $Project merge-base --is-ancestor $Before $Commit
    if ($LASTEXITCODE -ne 0) { throw 'Release detection requires a fast-forward push with both commits available.' }
    $Previous = Read-ReleaseVersion $Before
    $Order = Compare-ReleaseVersion $Current $Previous
    $RemoteTags = @(Get-RemoteTags)
    if ($Order -lt 0 -and $RemoteTags.Count) {
        throw "Version decreased from $($Previous.Text) to $($Current.Text) while origin still has tags."
    }
    $RemoteVersions = @(Get-ReleaseTagVersions $RemoteTags)
    if ($Current.Tag -cin $RemoteVersions.Tag) {
        Write-Host "$($Current.Tag) already exists on origin."
        return
    }
    $Newer = $RemoteVersions | Where-Object { (Compare-ReleaseVersion $_ $Current) -gt 0 } | Select-Object -First 1
    if ($Newer) { throw "A newer tag ($($Newer.Tag)) already exists. $($Current.Tag) will not be published out of order." }
    $Prerelease = $Current.Prerelease.ToString().ToLowerInvariant()
    if ($env:GITHUB_OUTPUT) {
        "version=$($Current.Text)", "prerelease=$Prerelease" >> $env:GITHUB_OUTPUT
    }
    Write-Host "Release requested for $($Current.Tag) at $Commit."
    return
}

if ($ReleaseVersion -cne $Current.Text) { throw 'The planned version differs from the version at the release commit.' }
$Tag = $Current.Tag
$Title = "Still Terminal $ReleaseVersion"
$Api = "repos/$Repository"

function Invoke-Gh([string[]]$Arguments) {
    $Result = & gh @Arguments
    if ($LASTEXITCODE -ne 0) { throw "GitHub CLI failed ($LASTEXITCODE) running '$($Arguments[0]) $($Arguments[1])'." }
    return $Result
}

function Get-TagCommit {
    $Ref = "refs/tags/$Tag"
    $PeeledRef = "$Ref^{}"
    $Refs = & git -C $Project ls-remote origin $Ref $PeeledRef
    if ($LASTEXITCODE -ne 0) { throw "Could not read the remote tag $Tag." }
    $Targets = @{}
    foreach ($Line in $Refs) {
        $Sha, $Name = $Line -split "`t", 2
        $Targets[$Name] = $Sha
    }
    return $Targets[$PeeledRef] ?? $Targets[$Ref]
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

function Get-VerifiedReleaseAssets($ReleaseId, [switch]$PublishedFromAnotherCommit) {
    $Assets = @(Invoke-Gh @('api', '--paginate', "$Api/releases/$ReleaseId/assets?per_page=100", '--jq', '.[]') |
        ForEach-Object { $_ | ConvertFrom-Json })
    foreach ($Asset in $Assets) {
        if (!$Hashes.ContainsKey($Asset.name) -or $Asset.state -cne 'uploaded' -or
            $Asset.digest -cnotmatch '\Asha256:[0-9a-f]{64}\z' -or
            (!$PublishedFromAnotherCommit -and $Asset.digest -cne "sha256:$($Hashes[$Asset.name])")) {
            throw "Release asset '$($Asset.name)' has unexpected metadata or a mismatched digest."
        }
        $Asset.name
    }
}

$TagCommit = Get-TagCommit
$Releases = @(Invoke-Gh @('api', '--paginate', "$Api/releases?per_page=100", '--jq', '.[] | {id, tag_name, draft, prerelease}') |
    ForEach-Object { $_ | ConvertFrom-Json })
$MatchingReleases = @($Releases | Where-Object { $_.tag_name -ceq $Tag })
if ($MatchingReleases.Count -gt 1) { throw "Multiple releases already exist for $Tag." }
$Release = $MatchingReleases | Select-Object -First 1
$SameCommit = $TagCommit -ceq $Commit
if ($TagCommit -and !$SameCommit -and (!$Release -or $Release.draft)) {
    throw "$Tag already points to $TagCommit. Recover its unfinished release from the original run."
}
$Uploaded = @()
if ($Release) {
    if (!$TagCommit -or $Release.prerelease -ne $Current.Prerelease) { throw "Existing release metadata conflicts with $Tag." }
    $Uploaded = @(Get-VerifiedReleaseAssets $Release.id -PublishedFromAnotherCommit:(!$SameCommit))
    if (!$Release.draft) {
        if ($Uploaded.Count -ne $Names.Count) { throw "Published release $Tag is missing assets." }
        Write-Host "$Tag is already published from $TagCommit."
        return
    }
}

$RemoteVersions = @(Get-ReleaseTagVersions @(Get-RemoteTags))
$Newer = $RemoteVersions | Where-Object { (Compare-ReleaseVersion $_ $Current) -gt 0 } | Select-Object -First 1
if ($Newer) { throw "A newer tag ($($Newer.Tag)) already exists. $Tag will not be published out of order." }

if (!$TagCommit) {
    $TagObject = Invoke-Gh @('api', "$Api/git/tags", '-f', "tag=$Tag", '-f', "message=$Title",
        '-f', "object=$Commit", '-f', 'type=commit', '-f', 'tagger[name]=github-actions[bot]',
        '-f', 'tagger[email]=41898282+github-actions[bot]@users.noreply.github.com', '--jq', '.sha')
    Invoke-Gh @('api', "$Api/git/refs", '-f', "ref=refs/tags/$Tag", '-f', "sha=$TagObject", '--jq', '.ref') | Out-Host
}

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
if (@(Get-VerifiedReleaseAssets $ReleaseId).Count -ne $Names.Count -or (Get-TagCommit) -cne $Commit) {
    throw "Draft $Tag is missing verified assets or its tag changed."
}
$Latest = if ($Current.Prerelease) { 'false' } else { 'true' }
Invoke-Gh @('api', '--method', 'PATCH', "$Api/releases/$ReleaseId", '-F', 'draft=false',
    '-f', "make_latest=$Latest", '-f', "target_commitish=$Commit", '--jq', '.html_url') | Out-Host
