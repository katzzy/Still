param(
    [Parameter(Mandatory)][string]$Build,
    [Parameter(Mandatory)][string]$Output,
    [Parameter(Mandatory)][string]$MakeAppx
)

$ErrorActionPreference = 'Stop'
$assets = (New-Item -ItemType Directory -Path (Join-Path $Output 'assets')).FullName
Copy-Item -LiteralPath (Join-Path $Build 'identity\AppxManifest.xml') -Destination $assets
Add-Type -AssemblyName System.Drawing
$icon = [Drawing.Icon]::new((Join-Path $PSScriptRoot '..\src\still.ico'))
$image = $icon.ToBitmap()
try {
    foreach ($entry in @{ Logo = 50; Small = 44; Large = 150 }.GetEnumerator()) {
        $bitmap = [Drawing.Bitmap]::new($image, $entry.Value, $entry.Value)
        try {
            $bitmap.Save((Join-Path $assets ($entry.Key + '.png')), [Drawing.Imaging.ImageFormat]::Png)
        } finally {
            $bitmap.Dispose()
        }
    }
} finally {
    $image.Dispose()
    $icon.Dispose()
}
# The executable and surrogate DLL live in the external Inno installation directory.
& $MakeAppx pack /d $assets /nv /p (Join-Path $Output 'Still.Identity.msix')
if ($LASTEXITCODE) { throw "Identity packaging failed ($LASTEXITCODE)." }
foreach ($file in 'StillExplorer.dll', 'StillIdentity.exe') {
    Copy-Item -LiteralPath (Join-Path $Build "Release\$file") -Destination $Output
}
