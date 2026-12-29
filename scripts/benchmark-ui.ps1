[CmdletBinding()]
param(
    [string]$BuildDirectory = (Join-Path $PSScriptRoot '..\build')
)

$ErrorActionPreference = 'Stop'
$build = (Resolve-Path -LiteralPath $BuildDirectory).Path
$test = Join-Path $build 'window-tests\Release\still-window-tests.exe'
$previous = $env:STILL_TEST_UI_METRICS
try {
    $env:STILL_TEST_UI_METRICS = Join-Path $build 'ui-metrics.csv'
    $run = Start-Process -FilePath $test -WorkingDirectory $build -WindowStyle Hidden -Wait -PassThru
    if ($run.ExitCode) { throw "UI regression tests failed ($($run.ExitCode))." }
    $metrics = @{}
    foreach ($row in Import-Csv -LiteralPath $env:STILL_TEST_UI_METRICS) {
        $metrics[$row.metric] = [long]$row.value
    }
    if ($metrics.Count -ne 6) { throw 'Incomplete UI results. Rebuild the Release tests and retry.' }
    [pscustomobject]@{
        SameTargetRedraws = $metrics.same_target_redraws
        HoverSnapshots = $metrics.hover_snapshots
        OneChangedPaneSnapshots = $metrics.one_changed_pane_snapshots
        LayoutsFor40Moves = $metrics.layouts_for_40_moves
        AllFourSnapshotCycles = $metrics.all_four_snapshot_cycles
        SelectiveSnapshotCycles = $metrics.selective_snapshot_cycles
        SnapshotCycleReductionPercent = [math]::Round(
            100 * (1 - $metrics.selective_snapshot_cycles / $metrics.all_four_snapshot_cycles), 1)
    }
} finally {
    $env:STILL_TEST_UI_METRICS = $previous
}
