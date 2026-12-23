$ErrorActionPreference = 'Stop'
$Mode = $env:STILL_BENCH_SCENARIO
$Esc = [char]27
if ($env:STILL_BENCH_READY) {
    $InitialGrid = "$([Console]::WindowWidth)x$([Console]::WindowHeight)"
    [IO.File]::WriteAllText($env:STILL_BENCH_READY, "$([Diagnostics.Stopwatch]::GetTimestamp()) $($PSVersionTable.PSVersion) $InitialGrid $PSHOME")
}
[Console]::WriteLine('STILL:[READY]')
if ($Mode -eq 'Startup') { return }
if ($Mode -in 'Stream', 'Input') {
    while (![IO.File]::Exists($env:STILL_BENCH_GRID_PROBE)) { Start-Sleep -Milliseconds 15 }
    [IO.File]::WriteAllText($env:STILL_BENCH_GRID_REPORT, "$([Console]::WindowWidth) $([Console]::WindowHeight)")
}

while (![IO.File]::Exists($env:STILL_BENCH_GATE)) { Start-Sleep -Milliseconds 15 }

$Columns = [Console]::WindowWidth
$Rows = [Console]::WindowHeight
if ($Columns -lt 32 -or $Rows -lt 3) { throw "Benchmark grid is too small: ${Columns}x${Rows}." }
$Updates = [int]$env:STILL_BENCH_UPDATES

if ($Mode -eq 'Input' -or ($Mode -eq 'Stream' -and $env:STILL_BENCH_MARKER -eq 'Row')) {
    # Cover the client center despite differences in tab bar height.
    $Middle = [int][math]::Ceiling($Rows / 2.0)
    $Line = ' ' * ($Columns - 1)
    $Band = ''
    for ($Row = [math]::Max(1, $Middle - 2); $Row -le [math]::Min($Rows, $Middle + 2); $Row++) {
        $Band += "$Esc[${Row};1H$Line"
    }
}

if ($Mode -eq 'Input') {
    $Frames = "$Esc[48;2;17;243;89m$Band$Esc[0m", "$Esc[48;2;243;17;89m$Band$Esc[0m"
    [Console]::Write("$Esc[?25l$Esc[2J" + $Frames[1])
    $Next = 0
    while ($true) {
        if ([Console]::ReadKey($true).Key -ne [ConsoleKey]::F8) { continue }
        [Console]::Write($Frames[$Next])
        $Next = 1 - $Next
    }
}

function New-ScrollBatch([int]$Width, [int]$Variant, [int]$Count = 120, [int]$FirstLine = 1) {
    $Batch = [Text.StringBuilder]::new()
    for ($Line = $FirstLine; $Line -lt $FirstLine + $Count; $Line++) {
        $Red = 48 + (($Line * 5 + $Variant * 43) % 144)
        $Green = 48 + (($Line * 7 + $Variant * 23) % 144)
        $Blue = 48 + (($Line * 11 + $Variant * 59) % 144)
        $Tile = if ($Variant -eq 0) { '0123456789 abcdefghijklmnopqrstuvwxyz ' } else { '9876543210 zyxwvutsrqponmlkjihgfedcba ' }
        $Text = ('{0:D3} {1}' -f $Line, ($Tile * 3)).Substring(0, $Width)
        [void]$Batch.Append("$Esc[38;2;$Red;$Green;${Blue}m$Text`r`n")
    }
    $Batch.ToString()
}

if ($Mode -eq 'Stream') {
    $ScrollRows = [int]$env:STILL_BENCH_SCROLL_ROWS
    $BatchDelay = [int]$env:STILL_BENCH_BATCH_DELAY_MS
    if ($Columns -le 96 -or $Rows -lt $ScrollRows) { throw 'The viewport is too small for the shared streaming workload.' }
    $Batches = (New-ScrollBatch 96 0), (New-ScrollBatch 96 1)
    $ScrollRegion = if ($ScrollRows) { "$Esc[1;${ScrollRows}r$Esc[${ScrollRows};1H" }
        else { "$Esc[${Rows};1H" }
    [Console]::Write("$Esc[?25l$Esc[2J$ScrollRegion")
    $Start = [Diagnostics.Stopwatch]::GetTimestamp()
    for ($Index = 0; $Index -lt $Updates; $Index++) {
        [Console]::Write($Batches[$Index % 2])
        if ($BatchDelay) { Start-Sleep -Milliseconds $BatchDelay }
    }
    $FinalMarker = "$Esc[0m$Esc[r$Esc]11;#11f359$([char]7)$Esc[48;2;17;243;89m$Esc[2J$Esc[1;1H"
    if ($env:STILL_BENCH_MARKER -eq 'Row') {
        $FinalMarker = "$Esc[0m$Esc[r$Esc[48;2;17;243;89m$Band$Esc[0m"
    }
    if ([Console]::WindowWidth -ne $Columns -or [Console]::WindowHeight -ne $Rows) {
        throw 'The comparison grid changed during the stream.'
    }
    $FinalWrite = [Diagnostics.Stopwatch]::GetTimestamp()
    [Console]::Write($FinalMarker)
    [IO.File]::WriteAllText($env:STILL_BENCH_REQUESTS, "$Columns $Rows $Start $FinalWrite")
    do { $Key = [Console]::ReadKey($true) } until ($Key.KeyChar -eq 'q')
    return
}

$Grids = if ($Mode -notin 'Scroll', 'SmallScroll') { foreach ($Variant in 0, 1) {
    $Grid = [Text.StringBuilder]::new()
    for ($Row = 2; $Row -le $Rows; $Row++) {
        $Tile = if ($Variant -eq 0) { ' 0123456789 ABCDEFG ' } else { ' zyxwvutsrq 9876543 ' }
        $Text = ($Tile * [int][math]::Ceiling($Columns / $Tile.Length)).Substring(0, $Columns - 1)
        [void]$Grid.Append("$Esc[${Row};1H")
        for ($Column = 0; $Column -lt $Text.Length; $Column += 8) {
            $Red = 24 + (($Row * 13 + $Column * 3 + $Variant * 61) % 128)
            $Green = 24 + (($Row * 7 + $Column * 5 + $Variant * 31) % 128)
            $Blue = 24 + (($Row * 3 + $Column * 7 + $Variant * 47) % 128)
            $Run = $Text.Substring($Column, [math]::Min(8, $Text.Length - $Column))
            [void]$Grid.Append("$Esc[48;2;$Red;$Green;${Blue}m$Run")
        }
    }
    $Grid.ToString()
} }
$ScrollBatches = if ($Mode -eq 'Scroll') { foreach ($Variant in 0, 1) {
    "$Esc[${Rows};1H$(New-ScrollBatch ([math]::Min(96, $Columns - 1)) $Variant)"
} }
$SmallBatches = if ($Mode -eq 'SmallScroll') {
    $Width = [math]::Min(96, $Columns - 1)
    "$Esc[2;${Rows}r$Esc[2;1H$(New-ScrollBatch $Width 0 ($Rows - 2))"
    for ($Update = 1; $Update -le $Updates; $Update++) {
        "$Esc[${Rows};1H$(New-ScrollBatch $Width ($Update % 2) 3 ($Rows - 1 + ($Update - 1) * 3))"
    }
}

$Requests = [Collections.Generic.List[string]]::new()
[Console]::Write("$Esc[?25l$Esc[2J")
[Console]::WriteLine('STILL:[STRESS-BEGIN]')
for ($Index = 0; $Index -le $Updates; $Index++) {
    $Variant = $Index % 2
    $Marker = 'STILL-FRAME-{0:D4}' -f $Index
    $FirstRow = $Marker + (' ' * ($Columns - $Marker.Length - 1))
    $Body = if ($Mode -eq 'Scroll') { $ScrollBatches[$Variant] }
        elseif ($Mode -eq 'SmallScroll') { $SmallBatches[$Index] }
        elseif ($Index -eq 0 -or $Mode -eq 'Full') { $Grids[$Variant] } else { '' }
    $Update = "$Body$Esc[1;1H$Esc[0m$FirstRow"
    $Requests.Add([Diagnostics.Stopwatch]::GetTimestamp().ToString())
    [Console]::Write($Update)
    do { $Key = [Console]::ReadKey($true) } until ($Key.KeyChar -eq 'a')
}
$Requests.Insert(0, "$Columns $Rows")
[IO.File]::WriteAllLines($env:STILL_BENCH_REQUESTS, $Requests)
[Console]::WriteLine('STILL:[STRESS-END]')
