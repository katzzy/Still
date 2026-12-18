function Resolve-BenchmarkShell([string]$Path) {
    if (!$Path) {
        $Installed = @(
            (Join-Path $env:ProgramFiles 'PowerShell\7\pwsh.exe')
            (Join-Path $env:LOCALAPPDATA 'Microsoft\WindowsApps\Microsoft.PowerShell_8wekyb3d8bbwe\pwsh.exe')
        )
        $Path = $Installed | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
        if (!$Path) { throw 'Install PowerShell 7 or pass its executable path using -Shell.' }
    }
    (Resolve-Path -LiteralPath $Path).Path
}

function Read-BenchmarkReady([string]$Path) {
    if (![IO.File]::Exists($Path)) { return }
    $Line = Get-Content -LiteralPath $Path -Raw -ErrorAction SilentlyContinue
    if ($Line -match '^(\d+) (7\.\d+\.\d+(?:-[\w.-]+)?) (\d+)x(\d+) (.+)$') {
        [pscustomobject]@{
            Tick = [long]$Matches[1]
            Version = $Matches[2]
            Grid = "$($Matches[3])x$($Matches[4])"
            Home = $Matches[5]
        }
    }
}
