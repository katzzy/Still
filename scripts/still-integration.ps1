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
    HistoryHost = $env:STILL_HISTORY_HOST
    AutoCd = $PSVersionTable.PSVersion.Major -ge 7 -and $env:STILL_PWSH_AUTO_CD -ne 'off'
    Zoxide = $null
}
if ($PSVersionTable.PSVersion.Major -ge 7 -and $env:STILL_PWSH_ZOXIDE -eq 'on' -and
    !(Get-Command z -ErrorAction Ignore)) {
    $global:StillIntegration.Zoxide = Get-Command zoxide.exe -CommandType Application -ErrorAction Ignore |
        Select-Object -First 1 -ExpandProperty Source
    if ($global:StillIntegration.Zoxide) {
        function global:z {
            if (!$args.Count) { Set-Location ~; return }
            $encoding = [Console]::OutputEncoding
            try {
                [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
                $path = & $global:StillIntegration.Zoxide query -- @args
            } finally { [Console]::OutputEncoding = $encoding }
            if (!$LASTEXITCODE -and $path) { Set-Location -LiteralPath $path }
        }
    }
}
$env:STILL_PWSH_ZOXIDE = $env:STILL_PWSH_AUTO_CD = $null
$env:STILL_HISTORY_HOST = $null
$env:STILL_SHELL_INTEGRATION_CURSOR = $null

function global:Initialize-StillEditing {
    $options = Get-PSReadLineOption
    if ($options.EditMode -eq 'Vi') { return }
    $bindings = @{}
    Get-PSReadLineKeyHandler -Bound | ForEach-Object { $bindings[$_.Key] = $_.Function }
    if (!$bindings['Ctrl+RightArrow'] -or $bindings['Ctrl+RightArrow'] -eq 'NextWord') {
        Set-PSReadLineKeyHandler -Chord Ctrl+RightArrow -ScriptBlock {
            $line = $null
            $pos = 0
            [Microsoft.PowerShell.PSConsoleReadLine]::GetBufferState([ref]$line, [ref]$pos)
            if ($pos -eq $line.Length) {
                [Microsoft.PowerShell.PSConsoleReadLine]::AcceptNextSuggestionWord()
            } else {
                [Microsoft.PowerShell.PSConsoleReadLine]::NextWord()
            }
        }
    }
    if (!$bindings['Escape'] -or $bindings['Escape'] -eq 'RevertLine') {
        Set-PSReadLineKeyHandler -Chord Escape -ScriptBlock {
            $line = $null
            $pos = 0
            [Microsoft.PowerShell.PSConsoleReadLine]::GetBufferState([ref]$line, [ref]$pos)
            [Microsoft.PowerShell.PSConsoleReadLine]::Replace(0, $line.Length, '')
        }
    }

    $pairs = @{'('=')'; '['=']'; '{'='}'; '"'='"'; "'"="'"}
    $global:StillIntegration.Pairs = $pairs
    foreach ($ch in (@($pairs.Keys) + @($pairs.Values) + @('Backspace') | Select-Object -Unique)) {
        if ($bindings[$ch] -and $bindings[$ch] -notin 'SelfInsert','BackwardDeleteChar') { continue }
        Set-PSReadLineKeyHandler -Chord $ch -ScriptBlock {
            param($key, $arg)
            $psrl = [Microsoft.PowerShell.PSConsoleReadLine]
            $line = $null
            $pos = $start = $count = 0
            $psrl::GetBufferState([ref]$line, [ref]$pos)
            $psrl::GetSelectionState([ref]$start, [ref]$count)
            $pairs = $global:StillIntegration.Pairs
            $before = if ($pos) { [string]$line[$pos-1] } else { '' }
            $after = if ($pos -lt $line.Length) { [string]$line[$pos] } else { '' }
            $ch = [string]$key.KeyChar
            if ($key.Key -eq 'Backspace') {
                if ($start -lt 0 -and $pairs[$before] -eq $after) {
                    $psrl::Replace($pos-1, 2, '')
                } else { $psrl::BackwardDeleteChar($key, $arg) }
            } elseif ($start -ge 0 -and $pairs[$ch]) {
                $psrl::Replace($start, $count, $ch + $line.Substring($start, $count) + $pairs[$ch])
            } elseif ($before -eq [string][char]96 -or $start -ge 0) {
                $psrl::SelfInsert($key, $arg)
            } elseif ($after -eq $ch -and $pairs.ContainsValue($ch)) {
                $psrl::SetCursorPosition($pos+1)
            } elseif ($pairs[$ch] -and $after -match '^($|\s|[)\]}])' -and
                      !($ch -in "'",'"' -and $before -match '[\w]')) {
                $psrl::Insert($ch + $pairs[$ch])
                $psrl::SetCursorPosition($pos+1)
            } else { $psrl::SelfInsert($key, $arg) }
        }
    }

    if (!$bindings['F7'] -and [Microsoft.PowerShell.PSConsoleReadLine]::GetHistoryItems) {
        Set-PSReadLineKeyHandler -Chord F7 -ScriptBlock {
            $psrl = [Microsoft.PowerShell.PSConsoleReadLine]
            $line = $null
            $pos = 0
            $psrl::GetBufferState([ref]$line, [ref]$pos)
            $seen = [Collections.Generic.HashSet[string]]::new()
            $items = $psrl::GetHistoryItems()
            $history = @(for ($i = $items.Length-1; $i -ge 0; $i--) {
                $text = $items[$i].CommandLine
                if ($text -and $seen.Add($text)) { $text }
            })
            if (!$history.Count) { return }
            # Only pass display strings down a private pipe. The picker returns an
            # index into this session's history, never executable input.
            if ($global:StillIntegration.HistoryHost) {
                $picker = [Diagnostics.Process]::new()
                try {
                    $info = $picker.StartInfo
                    $info.FileName = $global:StillIntegration.HistoryHost
                    $info.Arguments = '--history-picker'
                    $info.UseShellExecute = $false
                    $info.RedirectStandardInput = $true
                    $info.StandardInputEncoding = [Text.UTF8Encoding]::new($false)
                    if ($picker.Start()) {
                        $writer = $picker.StandardInput
                        $writer.AutoFlush = $false
                        $writer.WriteLine(($line -replace '\p{Cc}', ' '))
                        foreach ($entry in $history) { $writer.WriteLine(($entry -replace '\p{Cc}', ' ')) }
                        $writer.Close()
                        $picker.WaitForExit()
                        if ($picker.ExitCode -eq 0) { return }
                        $chosen = $picker.ExitCode - 100
                        if ($chosen -ge 0 -and $chosen -lt $history.Count) {
                            $psrl::Replace(0, $line.Length, $history[$chosen])
                            return
                        }
                    }
                } catch { } finally { $picker.Dispose() }
            }
            $selected = $null
            $query = $line
            $index = 0
            $esc = [char]27
            try {
                [Console]::Write("$esc[?1049h")
                while ($true) {
                    $matchesList = @($history.Where({ $_.IndexOf($query, [StringComparison]::OrdinalIgnoreCase) -ge 0 }))
                    $rows = [Math]::Max(1, [Console]::WindowHeight-3)
                    $width = [Math]::Max(1, [Console]::WindowWidth-4)
                    $top = [Math]::Max(0, $index-$rows+1)
                    $display = "$esc[H$esc[2JHistory  " + ($query -replace '\p{Cc}', ' ')
                    for ($i = $top; $i -lt [Math]::Min($matchesList.Count, $top+$rows); $i++) {
                        $text = $matchesList[$i] -replace '\p{Cc}', ' '
                        $marker = if ($i -eq $index) { '> ' } else { '  ' }
                        $display += [Environment]::NewLine + $marker + $text.Substring(0, [Math]::Min($width, $text.Length))
                    }
                    [Console]::Write($display)
                    $key = [Console]::ReadKey($true)
                    switch ($key.Key) {
                        Escape { return }
                        Enter {
                            if ($matchesList.Count) { $selected = $matchesList[$index] }
                            break
                        }
                        UpArrow { if ($index) { $index-- } }
                        DownArrow { if ($index+1 -lt $matchesList.Count) { $index++ } }
                        Backspace { if ($query.Length) { $query = $query.Substring(0, $query.Length-1); $index = 0 } }
                        default { if (![char]::IsControl($key.KeyChar)) { $query += $key.KeyChar; $index = 0 } }
                    }
                    if ($key.Key -eq 'Enter') { break }
                }
            } finally { [Console]::Write("$esc[?1049l") }
            if ($selected) { $psrl::Replace(0, $line.Length, $selected) }
        }
    }
}

function global:prompt {
    $succeeded = $?
    $state = $global:StillIntegration
    if (-not $state.ReadLine) {
        $reader = Get-Item Function:PSConsoleHostReadLine -ErrorAction Ignore
        if ($reader) {
            if ($PSVersionTable.PSVersion.Major -ge 7 -and (Get-Module PSReadLine)) {
                PSReadLine\Set-PSReadLineOption -HistorySearchCursorMovesToEnd -ErrorAction Ignore
                if ((Get-Module PSReadLine).Version -ge [version]'2.2') {
                    Initialize-StillEditing
                }
            }
            $state.ReadLine = $reader.ScriptBlock
            function global:PSConsoleHostReadLine {
                $state = $global:StillIntegration
                $line = $state.ReadLine.Invoke() -join ''
                if ($state.AutoCd -and $pwd.Provider.Name -eq 'FileSystem' -and
                    $line -match '^(\.{2,8}|[\p{L}_-][\w.-]*)\z') {
                    $folder = if ($line -match '^\.{2,8}$') { '../' * ($line.Length-1) } else { $line }
                    if ([IO.Directory]::Exists([IO.Path]::Combine($pwd.ProviderPath, $folder)) -and
                        !(Get-Command $line -ErrorAction Ignore)) {
                        $line = "Set-Location -LiteralPath '$folder'"
                    }
                }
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
        if ($state.Zoxide) {
            $savedExitCode = $global:LASTEXITCODE
            try { & $state.Zoxide add -- $state.Directory 2>$null }
            catch { $state.Zoxide = $null }
            finally { $global:LASTEXITCODE = $savedExitCode }
        }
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
