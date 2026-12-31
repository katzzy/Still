# Dot-source this from an interactive PowerShell profile to enable Still integration manually.
if ($env:TERM_PROGRAM -ne 'Still' -or $Host.Name -ne 'ConsoleHost' -or
    $ExecutionContext.SessionState.LanguageMode -ne 'FullLanguage' -or
    (Get-Variable -Name StillIntegration -Scope Global -ErrorAction Ignore)) { return }

$global:StillIntegration = @{
    Prompt = $function:prompt
    ReadLine = $null
    Running = $false
    Directory = ''
    Cursor = $env:STILL_SHELL_INTEGRATION_CURSOR -ne 'off'
}
$env:STILL_SHELL_INTEGRATION_CURSOR = $null

function global:prompt {
    $succeeded = $?
    $state = $global:StillIntegration
    if (-not $state.ReadLine) {
        $reader = Get-Item Function:PSConsoleHostReadLine -ErrorAction Ignore
        if ($reader) {
            if ($PSVersionTable.PSVersion.Major -ge 7 -and (Get-Module PSReadLine)) {
                PSReadLine\Set-PSReadLineOption -HistorySearchCursorMovesToEnd -ErrorAction Ignore
            }
            $state.ReadLine = $reader.ScriptBlock
            function global:PSConsoleHostReadLine {
                $state = $global:StillIntegration
                $line = $state.ReadLine.Invoke() -join ''
                if (-not [string]::IsNullOrWhiteSpace($line)) {
                    $state.Running = $true
                    $esc = [char]27
                    $cursor = if ($state.Cursor) { "$esc[0 q" } else { '' }
                    [Console]::Write("$esc]133;C`a$cursor")
                }
                $line
            }
        }
    }
    $esc = [char]27
    $prefix = ''
    if ($state.Running) {
        $prefix += "$esc]133;D;$([int](-not $succeeded))`a"
        $state.Running = $false
    }
    if ($pwd.Provider.Name -eq 'FileSystem' -and $state.Directory -ne $pwd.ProviderPath) {
        $state.Directory = $pwd.ProviderPath
        $path = $state.Directory.Replace('\', '/')
        if ($path -match '^[a-zA-Z]:/') {
            $encoded = ($path.Substring(2).Split('/') | ForEach-Object { [Uri]::EscapeDataString($_) }) -join '/'
            $prefix += "$esc]7;file:///$($path.Substring(0, 2))$encoded`a"
        }
    }
    [Console]::Write("$prefix$esc]133;P;k=i`a")
    if (-not $succeeded) { Write-Error 'Previous command failed' -ErrorAction Ignore }
    $label = $state.Prompt.Invoke() -join ''
    $cursor = if ($state.Cursor -and $state.ReadLine) { "$esc[5 q" } else { '' }
    "$label$esc]133;B`a$cursor"
}
