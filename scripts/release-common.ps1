#Requires -Version 7.0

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

function Assert-ReleaseOrder($Current, [string[]]$Refs) {
    foreach ($Other in Get-ReleaseTagVersions $Refs) {
        if ((Compare-ReleaseVersion $Other $Current) -gt 0) {
            throw "A newer tag ($($Other.Tag)) already exists."
        }
    }
}

function Get-VerifiedTagObject([string]$Tag, [string]$Commit) {
    $Ref = "refs/tags/$Tag"
    $Object = git -C $Project rev-parse --verify --quiet "$Ref^{tag}" 2>$null
    if ($LASTEXITCODE -ne 0) { throw "Expected an annotated tag for $Tag." }
    $Headers = git -C $Project cat-file tag $Object
    if ($LASTEXITCODE -ne 0 -or $Headers[0] -cne "object $Commit" -or
        $Headers[1] -cne 'type commit' -or $Headers[2] -cne "tag $Tag") {
        throw "Signed tag name or target differs from $Tag at $Commit."
    }
    $Fingerprint = 'BACB02003AFB9B292AF32266381E1A923F51A4C1'
    $Status = git -C $Project verify-tag --raw $Object 2>&1
    if ($LASTEXITCODE -ne 0 -or !($Status -cmatch "^\[GNUPG:\] VALIDSIG $Fingerprint ")) {
        throw "Missing or untrusted release signature on $Tag."
    }
    return $Object
}
