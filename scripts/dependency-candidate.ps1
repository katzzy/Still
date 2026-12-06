param(
    [Parameter(Mandatory)][ValidateSet('ghostty', 'conpty')][string]$Dependency,
    [Parameter(Mandatory)][ValidatePattern('^[0-9]+\.[0-9]+\.[0-9]+$')][string]$Version,
    [Parameter(Mandatory)][ValidatePattern('^[0-9a-fA-F]{64}$')][string]$ArchiveSha256,
    [Parameter(Mandatory)][ValidatePattern('^[0-9a-fA-F]{64}$')][string]$DllSha256,
    [ValidatePattern('^(?:[0-9a-fA-F]{64})?$')][string]$HostSha256,
    [Parameter(Mandatory)][string]$OutputFile
)

$ErrorActionPreference = 'Stop'
if (($Dependency -eq 'conpty') -ne [bool]$HostSha256) {
    throw 'Supply a host SHA-256 for ConPTY candidates only.'
}
$Candidate = [ordered]@{
    version = $Version
    archiveSha256 = $ArchiveSha256.ToLowerInvariant()
    dllSha256 = $DllSha256.ToLowerInvariant()
}
if ($HostSha256) { $Candidate.hostSha256 = $HostSha256.ToLowerInvariant() }
$Path = [IO.Path]::GetFullPath($OutputFile)
# CreateNew protects release manifests and existing candidate evidence.
$File = [IO.File]::Open($Path, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write)
try {
    $Bytes = [Text.Encoding]::UTF8.GetBytes(($Candidate | ConvertTo-Json) + "`n")
    $File.Write($Bytes, 0, $Bytes.Length)
} finally {
    $File.Dispose()
}
Write-Output $Path
