#requires -Version 7.4
# This file is part of the Diffractor photo and video organizer
# Copyright 2026  Zac Walker
#
# Purpose: The script behind every project command dd.psd1 declares. dd writes one JSON request line to
# its stdin; this runs the command through tools/diffractor.ps1 in a child pwsh, passes everything the
# child prints on to stderr, and answers on stdout with dd's one JSON response - what ran, the end of its
# output and the project files it changed - or exits with the command's own nonzero code. The protocol is
# dd's docs/extensions.md.

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false

# tools/diffractor.ps1's command line for a request: the command, then each parameter dd.psd1 declares for
# it, spelled as that script takes it.
function ConvertTo-DiffractorArguments($Request) {
    $parameters = $Request.parameters
    $arguments = [Collections.Generic.List[string]]::new()
    $arguments.Add($Request.command)

    if ($Request.dryRun -and $Request.command -ne 'vs') { throw "$($Request.command) has no dry run." }

    switch ($Request.command) {
        { $_ -in 'desktop', 'store' } {
            if ($parameters['no-bump']) { $arguments.Add('-NoBump') }
        }
        { $_ -in 'vs', 'linux' } {
            if ($parameters.config) { $arguments.AddRange([string[]]@('--config', $parameters.config)) }
            if ($parameters['no-build']) { $arguments.Add('--no-build') }
            if ($Request.dryRun) { $arguments.Add('--dry-run') }
            if ($parameters.open) { $arguments.Add($parameters.open) }
        }
        'info' {
            if ($parameters.config) { $arguments.AddRange([string[]]@('--config', $parameters.config)) }
            if ($parameters.arch) { $arguments.AddRange([string[]]@('--arch', $parameters.arch)) }
        }
        'setup' {
            if ($parameters.check) { $arguments.Add('--check') }
        }
    }

    return $arguments.ToArray()
}

# The project files a command can change, as paths or wildcards from the root. The response lists those
# whose time or size the run changed, and those it made.
function Get-WatchedFiles([string]$Command) {
    $version = @('src/app.cpp', 'src/platform_win_res.rc', 'src/platform_win.manifest', 'installer/diff.nsi',
        'exe/AppxManifest.xml')

    switch ($Command) {
        { $_ -in 'bump-build', 'bump-ver' } { return $version }
        'desktop' {
            return $version + @('diffractor-setup.exe', 'diffractor.zip', 'exe/diffractor32.*', 'exe/diffractor64.*',
                'exe/LICENSE*.txt', 'exe/COPYING*.txt', 'exe/PATENTS*.txt')
        }
        'store' { return $version + @('Diffractor_*_x64.*', 'exe/diffractor.*') }
        'run32' { return @('exe/diffractor32.*') }
        { $_ -in 'cpu', 'bean' } { return @('exe/diffractor64.*') }
        'vs' { return @('exe/diffractor64.*', 'exe/diffractor64-d.*') }
        'loc' { return @('exe/location-*.txt') }
        'deb' { return @('diffractor_*.deb', 'diffractor_*.debug') }
    }

    return @()
}

function Get-FileStamps([string]$Root, [string[]]$Patterns) {
    $stamps = @{}

    foreach ($pattern in $Patterns) {
        $directory = Join-Path $Root (Split-Path $pattern -Parent)
        $leaf = Split-Path $pattern -Leaf
        if (-not (Test-Path -LiteralPath $directory -PathType Container)) { continue }

        foreach ($file in Get-ChildItem -LiteralPath $directory -Filter $leaf -File -ErrorAction SilentlyContinue) {
            if ($file.Name -notlike $leaf) { continue }
            $relative = [IO.Path]::GetRelativePath($Root, $file.FullName).Replace('\', '/')
            $stamps[$relative] = "$($file.LastWriteTimeUtc.Ticks):$($file.Length)"
        }
    }

    return $stamps
}

# A program a command leaves running - Visual Studio, VS Code, Explorer, Diffractor itself - must not
# inherit dd's pipes, which dd reads to their end: it would wait for that program to exit. Process.Start
# gives a child every inheritable handle this process holds, so these stop being inheritable first.
function Close-InheritedPipes {
    if (-not $IsWindows) { return }

    try {
        Add-Type -Namespace DiffractorDd -Name StandardHandles -MemberDefinition @'
[DllImport("kernel32.dll")] public static extern IntPtr GetStdHandle(int which);
[DllImport("kernel32.dll")] public static extern bool SetHandleInformation(IntPtr handle, int mask, int flags);
'@
        foreach ($which in -10, -11, -12) {
            $null = [DiffractorDd.StandardHandles]::SetHandleInformation([DiffractorDd.StandardHandles]::GetStdHandle($which), 1, 0)
        }
    }
    catch {
        [Console]::Error.WriteLine("dd-project: dd's pipes stay inheritable: $($_.Exception.Message)")
    }
}

# Runs tools/diffractor.ps1, every line it prints going to stderr, and answers its exit code and the end of
# its output.
function Invoke-Diffractor([string]$Root, [string[]]$Arguments) {
    $start = [Diagnostics.ProcessStartInfo]::new((Join-Path $PSHOME $(if ($IsWindows) { 'pwsh.exe' } else { 'pwsh' })))
    $start.WorkingDirectory = $Root
    $start.UseShellExecute = $false
    $start.RedirectStandardInput = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.StandardOutputEncoding = [Text.UTF8Encoding]::new($false)
    $start.StandardErrorEncoding = [Text.UTF8Encoding]::new($false)
    foreach ($argument in @('-NoProfile', '-NonInteractive', '-File', (Join-Path $PSScriptRoot 'diffractor.ps1')) + $Arguments) {
        $start.ArgumentList.Add($argument)
    }

    $ansi = [regex]'\x1b\[[0-9;?]*[ -/]*[@-~]'
    $tail = [Collections.Generic.Queue[string]]::new()
    $process = [Diagnostics.Process]::Start($start)

    try {
        $process.StandardInput.Close()
        $streams = @(
            @{ reader = $process.StandardOutput; task = $process.StandardOutput.ReadLineAsync(); done = $false },
            @{ reader = $process.StandardError; task = $process.StandardError.ReadLineAsync(); done = $false })
        $exited = $null

        while ($true) {
            foreach ($stream in $streams) {
                while (-not $stream.done -and $stream.task.IsCompleted) {
                    $line = $stream.task.GetAwaiter().GetResult()
                    if ($null -eq $line) { $stream.done = $true; break }

                    [Console]::Error.WriteLine($line)
                    $plain = $ansi.Replace($line, '')
                    $tail.Enqueue($plain.Substring(0, [Math]::Min(1000, $plain.Length)))
                    if ($tail.Count -gt 40) { $null = $tail.Dequeue() }
                    $stream.task = $stream.reader.ReadLineAsync()
                }
            }

            $open = @($streams | Where-Object { -not $_.done })

            if (-not $process.HasExited) {
                $null = $process.WaitForExit(100)
            }
            elseif ($open.Count) {
                # A program the command started holds the child's pipes open for as long as it runs.
                if ($null -eq $exited) { $exited = [Diagnostics.Stopwatch]::StartNew() }
                elseif ($exited.Elapsed.TotalSeconds -ge 5) { break }
                $null = [Threading.Tasks.Task]::WaitAny([Threading.Tasks.Task[]]@($open | ForEach-Object { $_.task }), 100)
            }
            else {
                break
            }
        }

        return @{ exitCode = $process.ExitCode; output = $tail.ToArray() }
    }
    finally {
        $process.Dispose()
    }
}

try {
    $line = [Console]::In.ReadLine()
    if ([string]::IsNullOrWhiteSpace($line)) { throw 'Expected one JSON request line on stdin.' }

    $request = $line | ConvertFrom-Json -AsHashtable
    if ($request -isnot [Collections.IDictionary] -or $request.schema -ne 1 -or $request.command -isnot [string] -or
        $request.projectRoot -isnot [string] -or $request.parameters -isnot [Collections.IDictionary] -or
        $request.dryRun -isnot [bool]) {
        throw 'Expected a dd project-command request with schema 1.'
    }

    $root = Split-Path -Parent $PSScriptRoot
    if ([IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetFullPath($request.projectRoot)) -ne $root) {
        throw "The request is for $($request.projectRoot), not $root."
    }

    $manifest = Import-PowerShellDataFile -LiteralPath (Join-Path $root 'dd.psd1')
    $definition = if ($manifest.commands) { $manifest.commands[$request.command] }
    if (-not $definition -or $definition.script -ne 'tools/dd-project.ps1') {
        throw "dd.psd1 declares no command $($request.command) for tools/dd-project.ps1."
    }

    $arguments = ConvertTo-DiffractorArguments $request
    $watched = Get-WatchedFiles $request.command
    $before = Get-FileStamps $root $watched
    $timer = [Diagnostics.Stopwatch]::StartNew()

    Close-InheritedPipes
    $run = Invoke-Diffractor $root $arguments

    if ($run.exitCode -ne 0) {
        [Console]::Error.WriteLine("tools/diffractor.ps1 $($arguments -join ' ') exited with code $($run.exitCode).")
        exit $run.exitCode
    }

    $after = Get-FileStamps $root $watched
    $files = @($after.Keys | Where-Object { $before[$_] -ne $after[$_] } | Sort-Object)
    $data = [ordered]@{
        command = $request.command
        arguments = @($arguments | Select-Object -Skip 1)
        dryRun = $request.dryRun
        seconds = [Math]::Round($timer.Elapsed.TotalSeconds, 1)
        output = @($run.output)
    }

    [Console]::Out.WriteLine((@{ schema = 1; data = $data; files = $files } | ConvertTo-Json -Depth 8 -Compress))
    exit 0
}
catch {
    [Console]::Error.WriteLine("dd-project: $($_.Exception.Message)")
    exit 1
}
