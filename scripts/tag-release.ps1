#Requires -Version 7.0
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Version)

$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/release-common.ps1"

if (!(ConvertTo-ReleaseVersion $Version)) { throw "Unsupported release version '$Version'." }
git -C $Project fetch --no-tags origin refs/heads/main:refs/remotes/origin/main
if ($LASTEXITCODE -ne 0) { throw 'Could not refresh origin/main.' }
$Commit = git -C $Project rev-parse --verify refs/remotes/origin/main
if ($LASTEXITCODE -ne 0) { throw 'Missing origin/main.' }
$Current = Read-ReleaseVersion $Commit
if ($Current.Text -cne $Version) { throw "origin/main is at version $($Current.Text), expected $Version." }
$Tag = $Current.Tag
$Ref = "refs/tags/$Tag"
$Refs = @(Get-RemoteTags)
if ($Refs -cmatch "\t$([regex]::Escape($Ref))\z") { throw "$Tag already exists on origin." }
Assert-ReleaseOrder $Current $Refs

# A failed push may have left a valid signed tag locally.
git -C $Project show-ref --verify --quiet $Ref
if ($LASTEXITCODE -eq 1) {
    git -C $Project tag -s -m "Release $Tag" $Tag $Commit
    if ($LASTEXITCODE -ne 0) { throw "Failed to sign $Tag." }
} elseif ($LASTEXITCODE -ne 0) {
    throw "Could not check local tag $Tag."
}
$Object = Get-VerifiedTagObject $Tag $Commit
git -C $Project push --no-follow-tags origin "${Object}:$Ref"
if ($LASTEXITCODE -ne 0) { throw "Failed to push $Tag." }
