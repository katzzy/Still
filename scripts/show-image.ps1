param(
    [Parameter(Mandatory, Position = 0)]
    [string]$Path,

    [ValidateRange(0, 1000)]
    [int]$Columns = 0
)

$ErrorActionPreference = 'Stop'
$File = Get-Item -LiteralPath $Path
if ($File -isnot [IO.FileInfo] -or $File.Length -lt 33 -or $File.Length -gt 64MB) {
    throw 'Specify a PNG file up to 64 MiB.'
}
$Bytes = [IO.File]::ReadAllBytes($File.FullName)
if ([BitConverter]::ToString($Bytes, 0, 16) -ne '89-50-4E-47-0D-0A-1A-0A-00-00-00-0D-49-48-44-52') {
    throw 'The file does not have a valid PNG header.'
}
$Width = [Net.IPAddress]::NetworkToHostOrder([BitConverter]::ToInt32($Bytes, 16))
$Height = [Net.IPAddress]::NetworkToHostOrder([BitConverter]::ToInt32($Bytes, 20))
if ($Width -le 0 -or $Height -le 0 -or [long]$Width * $Height -gt 64MB) {
    throw 'Specify a PNG with valid dimensions and at most 67108864 pixels.'
}

$MaxColumns = 80
$MaxRows = 24
if (![Console]::IsOutputRedirected) {
    $MaxColumns = [Math]::Max(1, [Console]::WindowWidth)
    $MaxRows = [Math]::Max(1, [Console]::WindowHeight)
}
if ($Columns) { $MaxColumns = [Math]::Min($MaxColumns, $Columns) }
$MaxRows = [Math]::Max(1, $MaxRows - 2)

# Fit the placement while retaining the PNG aspect ratio. Estimate the row footprint
# conservatively because the console reports cell counts without the renderer's pixel metrics.
$RowRatio = 0.6 * $Height / $Width
$FitColumns = [Math]::Floor($MaxRows / $RowRatio)
if ($FitColumns -ge 1) {
    $MaxColumns = [int][Math]::Min($MaxColumns, $FitColumns)
    $Rows = [int][Math]::Ceiling($MaxColumns * $RowRatio)
    $Placement = "c=$MaxColumns"
} else {
    $Rows = $MaxRows
    $Placement = "r=$Rows"
}

# The terminal budgets decoded RGBA bytes. Resize before sending, using the
# placement to bound the upload and leaving room for other images in scrollback.
$PreviewWidth = [Math]::Min(2048, $MaxColumns * 16)
$PreviewHeight = [Math]::Min(2048, $Rows * 32)
$Scale = [Math]::Min(1.0, [Math]::Min([double]$PreviewWidth / $Width, [double]$PreviewHeight / $Height))
if ($Scale -lt 1) {
    Add-Type -AssemblyName System.Drawing
    $InputStream = [IO.MemoryStream]::new($Bytes, $false)
    try {
        $Original = [Drawing.Image]::FromStream($InputStream)
        try {
            $Scaled = [Drawing.Bitmap]::new($Original,
                [int][Math]::Max(1, [Math]::Floor($Width * $Scale)),
                [int][Math]::Max(1, [Math]::Floor($Height * $Scale)))
            try {
                $OutputStream = [IO.MemoryStream]::new()
                try {
                    $Scaled.Save($OutputStream, [Drawing.Imaging.ImageFormat]::Png)
                    $Bytes = $OutputStream.ToArray()
                } finally { $OutputStream.Dispose() }
            } finally { $Scaled.Dispose() }
        } finally { $Original.Dispose() }
    } finally { $InputStream.Dispose() }
}

$Image = [Convert]::ToBase64String($Bytes)
$Escape = [char]27
# Reserve the image rows before placing pixels so ConPTY and Still keep the same cursor position.
[Console]::Write(("`r`n" * $Rows) + "$Escape[${Rows}A")
for ($Offset = 0; $Offset -lt $Image.Length; $Offset += 4096) {
    $Length = [Math]::Min(4096, $Image.Length - $Offset)
    $More = [int]($Offset + $Length -lt $Image.Length)
    $Control = if ($Offset -eq 0) { "a=T,f=100,t=d,q=2,C=1,$Placement,m=$More" } else { "m=$More" }
    [Console]::Write("$($Escape)_G$Control;$($Image.Substring($Offset, $Length))$Escape\")
}
[Console]::Write("$Escape[${Rows}B")
