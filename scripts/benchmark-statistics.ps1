function Convert-Ms([long]$Ticks) { [math]::Round($Ticks * 1000.0 / [Diagnostics.Stopwatch]::Frequency, 3) }

function Get-Percentile($Values, [double]$P) {
    $Sorted = @($Values | Sort-Object)
    if (!$Sorted.Count) { return $null }
    if ($P -eq 0.5 -and $Sorted.Count % 2 -eq 0) {
        return [math]::Round(($Sorted[$Sorted.Count / 2 - 1] + $Sorted[$Sorted.Count / 2]) / 2, 3)
    }
    return $Sorted[[int][math]::Ceiling($P * $Sorted.Count) - 1]
}
