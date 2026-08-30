function Invoke-DDStreamingProcess($Process, [string]$Directory, [int]$Timeout, [string]$Phase) {
    $logDir = Get-DDLogDirectory
    $path = Join-Path $logDir ([guid]::NewGuid().ToString('N') + '.log')
    $writer = [IO.StreamWriter]::new($path, $false, [Text.UTF8Encoding]::new($false))
    $writer.AutoFlush = $true
    if ($null -ne $script:DDLogs) { $script:DDLogs.Add($path) }
    $output = [Text.StringBuilder]::new()
    $errors = [Text.StringBuilder]::new()
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $nextHeartbeat = 5
    $timedOut = $false
    try {
        $Process.StandardInput.Close()
        $streams = @(
            @{ reader = $Process.StandardOutput; task = $Process.StandardOutput.ReadLineAsync(); buffer = $output; done = $false },
            @{ reader = $Process.StandardError; task = $Process.StandardError.ReadLineAsync(); buffer = $errors; done = $false }
        )
        while (-not $Process.HasExited -or @($streams | Where-Object { -not $_.done }).Count) {
            foreach ($stream in $streams) {
                while (-not $stream.done -and $stream.task.IsCompleted) {
                    $line = $stream.task.GetAwaiter().GetResult()
                    if ($null -eq $line) { $stream.done = $true; break }
                    $null = $stream.buffer.AppendLine($line)
                    $writer.WriteLine($line)
                    # Unprefixed so VS Code $msCompile/$gcc problem matchers still anchor at column 1.
                    if ($Phase) { [Console]::Error.WriteLine($line) }
                    $stream.task = $stream.reader.ReadLineAsync()
                }
            }
            if ($Timeout -gt 0 -and $timer.Elapsed.TotalSeconds -ge $Timeout) {
                $timedOut = $true
                if (-not $Process.HasExited) { $Process.Kill($true); $null = $Process.WaitForExit(5000) }
                break
            }
            if ($Phase -and $timer.Elapsed.TotalSeconds -ge $nextHeartbeat) {
                Write-DDProgress "$Phase still running ($([int]$timer.Elapsed.TotalSeconds)s); log: $path"
                $nextHeartbeat += 5
            }
            if (-not $Process.HasExited) { $null = $Process.WaitForExit(100) }
            elseif (@($streams | Where-Object { -not $_.done }).Count) { $pending = @($streams | Where-Object { -not $_.done } | ForEach-Object task); $null = [Threading.Tasks.Task]::WaitAny([Threading.Tasks.Task[]]$pending, 100) }
        }
        if ($timedOut) { Stop-DD "Execution timed out after $Timeout seconds. Log: $path" 1 }
        return @{ exitCode = $Process.ExitCode; stdout = $output.ToString(); stderr = $errors.ToString(); log = $path; timedOut = $false }
    }
    finally { $writer.Dispose() }
}

function Invoke-DDTests([string]$Root, $Manifest, [string]$Config, $Options, $Applications) {
    $mapping = Get-DDPresetMapping $Manifest $Config
    $filters = @()
    if ($Options.label) { $filters += @('-L', $Options.label) }
    if ($Options.name) { $filters += @('-R', $Options.name) }
    if ($Applications.Count) {
        $labels = @($Applications | ForEach-Object { $_['test-label'] })
        if ($labels.Count -ne $Applications.Count -or @($labels | Where-Object { -not $_ }).Count) { Stop-DD 'Selected apps must declare test-label to scope CTest.' }
        $labelRegex = '^(' + (($labels | ForEach-Object { [regex]::Escape($_) }) -join '|') + ')$'
        $filters += @('-L', $labelRegex)
    }
    $base = @('--preset', $mapping.test) + $filters
    $listing = Invoke-DDProcess ctest ($base + @('--show-only=json-v1')) $Root
    try { $selected = $listing.stdout | ConvertFrom-Json -AsHashtable } catch { Stop-DD 'CTest did not return test discovery JSON.' 1 }
    if (-not $selected.tests.Count) { Stop-DD "No tests selected for $Config. Refusing an empty test run." 2 }
    $junit = Join-Path ([IO.Path]::GetTempPath()) ('dd-ctest-' + [guid]::NewGuid().ToString('N') + '.xml')
    $test = Invoke-DDProcess ctest ($base + @('--output-on-failure','--no-tests=error','--timeout', '120', '--output-junit', $junit)) $Root -Log -AllowFailure -Progress "$Config test"
    $failures = @()
    if (Test-Path -LiteralPath $junit) {
        $settings = [Xml.XmlReaderSettings]::new(); $settings.DtdProcessing = 'Prohibit'; $settings.XmlResolver = $null
        $reader = [Xml.XmlReader]::Create($junit, $settings)
        try { $document = [Xml.XmlDocument]::new(); $document.XmlResolver = $null; $document.Load($reader) } finally { $reader.Dispose() }
        foreach ($case in $document.SelectNodes('//testcase[failure or error]')) {
            $failures += @{ name = $case.GetAttribute('name'); duration = $case.GetAttribute('time'); detail = $case.InnerText.Substring(0, [Math]::Min(2000, $case.InnerText.Length)) }
        }
    }
    if ($test.exitCode) {
        $detail = if ($failures.Count) { $failures | ConvertTo-Json -Depth 5 -Compress } else { (($test.stdout + $test.stderr) -split '\r?\n' | Select-Object -Last 25) -join "`n" }
        $exception = [InvalidOperationException]::new("CTest failed ($Config, exit $($test.exitCode)). $detail Log: $($test.log)")
        $exception.Data['exitCode'] = 1; $exception.Data['testFailures'] = $failures
        throw $exception
    }
    return @{ configuration = $Config; status = 'tested'; tests = @($selected.tests.name); log = $test.log; report = $junit }
}