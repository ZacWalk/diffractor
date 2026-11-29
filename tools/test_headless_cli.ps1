# Purpose: Verify Diffractor's dd project commands without building or starting the application: that
# dd.psd1 declares every command tools/diffractor.ps1 takes and nothing dd owns, that tools/dd-project.ps1
# passes each declared parameter on, and that it answers dd with one JSON response on stdout, the
# command's own output going to stderr.
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$checks = 0

function Assert-True([bool]$Condition, [string]$Message) {
    $script:checks++
    if (-not $Condition) { throw $Message }
}

function Get-ScriptAst([string]$Path) {
    $tokens = $null
    $errors = $null
    $ast = [Management.Automation.Language.Parser]::ParseFile($Path, [ref]$tokens, [ref]$errors)
    if ($errors.Count) { throw "$Path has syntax errors: $errors" }
    return $ast
}

# The commands tools/diffractor.ps1 takes, from its own parameter's ValidateSet.
$driver = Get-ScriptAst (Join-Path $repo 'tools/diffractor.ps1')
$command = @($driver.ParamBlock.Parameters | Where-Object { $_.Name.VariablePath.UserPath -eq 'Command' })
$validateSet = @($command[0].Attributes | Where-Object { $_.TypeName.Name -eq 'ValidateSet' })
Assert-True ($validateSet.Count -eq 1) 'tools/diffractor.ps1 must list its commands in a ValidateSet.'
$verbs = @($validateSet[0].PositionalArguments | ForEach-Object { $_.Value } | Where-Object { $_ -and $_ -ne 'help' })

$manifest = Import-PowerShellDataFile -LiteralPath (Join-Path $repo 'dd.psd1')
$declared = @($manifest.commands.Keys)
foreach ($verb in $verbs) { Assert-True ($verb -in $declared) "dd.psd1 does not declare tools/diffractor.ps1's $verb." }
foreach ($name in $declared) {
    Assert-True ($name -in $verbs) "dd.psd1 declares $name, which tools/diffractor.ps1 does not take."
    Assert-True ($manifest.commands[$name].script -eq 'tools/dd-project.ps1') "$name must run through tools/dd-project.ps1."
}
foreach ($owned in 'build', 'test', 'run', 'clean', 'configure', 'help', 'targets', 'commands', 'doctor', 'dep', 'fmt', 'ide', 'env') {
    Assert-True ($owned -notin $declared) "$owned is dd's, not a project command."
}

# Each declared parameter reaches tools/diffractor.ps1: a value other than its default changes the command line.
$adapter = Get-ScriptAst (Join-Path $repo 'tools/dd-project.ps1')
$definition = @($adapter.FindAll({
    param($node)
    $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'ConvertTo-DiffractorArguments'
}, $false))
Assert-True ($definition.Count -eq 1) 'Expected one ConvertTo-DiffractorArguments in tools/dd-project.ps1.'
. ([ScriptBlock]::Create($definition[0].Extent.Text))

function New-Request([string]$Name, [hashtable]$Changed = @{}, [bool]$DryRun = $false) {
    $parameters = @{}
    $specs = $manifest.commands[$Name].parameters
    if ($specs) {
        foreach ($key in $specs.Keys) { if ($specs[$key].ContainsKey('default')) { $parameters[$key] = $specs[$key].default } }
    }
    foreach ($key in $Changed.Keys) { $parameters[$key] = $Changed[$key] }
    return @{ schema = 1; command = $Name; projectRoot = $repo; parameters = $parameters; dryRun = $DryRun }
}

foreach ($name in $declared) {
    $plain = @(ConvertTo-DiffractorArguments (New-Request $name))
    Assert-True ($plain[0] -eq $name) "$name must be the first argument tools/diffractor.ps1 gets."
    $specs = $manifest.commands[$name].parameters
    if (-not $specs) { continue }
    foreach ($key in $specs.Keys) {
        $spec = $specs[$key]
        $value = switch ($spec.type) {
            'boolean' { -not [bool]$spec.default }
            default { if ($spec.choices) { @($spec.choices | Where-Object { $_ -cne $spec.default })[0] } else { 'C:\Photos' } }
        }
        $changed = @(ConvertTo-DiffractorArguments (New-Request $name @{ $key = $value }))
        Assert-True (($changed -join "`n") -cne ($plain -join "`n")) "$name ignores its --$key parameter."
    }
}

foreach ($case in @(
    @{ request = New-Request 'desktop' @{ 'no-bump' = $true }; expected = 'desktop -NoBump' },
    @{ request = New-Request 'store'; expected = 'store' },
    @{ request = New-Request 'vs'; expected = 'vs --config Debug' },
    @{ request = New-Request 'vs' @{ config = 'Release'; 'no-build' = $true; open = 'C:\My Photos' } $true
        expected = 'vs --config Release --no-build --dry-run C:\My Photos' },
    @{ request = New-Request 'linux' @{ config = 'Debug' }; expected = 'linux --config Debug' },
    @{ request = New-Request 'info' @{ arch = 'x86' }; expected = 'info --config Debug --arch x86' },
    @{ request = New-Request 'setup' @{ check = $true }; expected = 'setup --check' },
    @{ request = New-Request 'bump-build'; expected = 'bump-build' }
)) {
    $actual = @(ConvertTo-DiffractorArguments $case.request) -join ' '
    Assert-True ($actual -ceq $case.expected) "Expected '$($case.expected)', got '$actual'."
}

foreach ($name in @($declared | Where-Object { -not $manifest.commands[$_]['supports-dry-run'] })) {
    $refused = $false
    try { $null = ConvertTo-DiffractorArguments (New-Request $name @{} $true) }
    catch { $refused = $true }
    Assert-True $refused "$name declares no dry run, so a dry-run request must fail before it runs."
}

# dd's protocol, end to end: one request line in, one JSON response out.
function Invoke-Adapter([string]$Request) {
    $start = [Diagnostics.ProcessStartInfo]::new((Join-Path $PSHOME $(if ($IsWindows) { 'pwsh.exe' } else { 'pwsh' })))
    foreach ($argument in '-NoProfile', '-NonInteractive', '-File', (Join-Path $repo 'tools/dd-project.ps1')) { $start.ArgumentList.Add($argument) }
    $start.WorkingDirectory = $repo
    $start.UseShellExecute = $false
    $start.RedirectStandardInput = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $process = [Diagnostics.Process]::Start($start)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $process.StandardInput.WriteLine($Request)
        $process.StandardInput.Close()
        if (-not $process.WaitForExit(120000)) { $process.Kill($true); throw 'tools/dd-project.ps1 did not answer within two minutes.' }
        return @{ exitCode = $process.ExitCode; stdout = $stdout.GetAwaiter().GetResult(); stderr = $stderr.GetAwaiter().GetResult() }
    }
    finally { $process.Dispose() }
}

$undeclared = New-Request 'info'
$undeclared.command = 'build'
foreach ($bad in @('{"schema":2}', ($undeclared | ConvertTo-Json -Compress))) {
    $refusal = Invoke-Adapter $bad
    Assert-True ($refusal.exitCode -ne 0) "An invalid request must fail: $bad"
    Assert-True (-not $refusal.stdout.Trim()) "An invalid request must print nothing on stdout: $bad"
}

$answer = Invoke-Adapter (New-Request 'info' | ConvertTo-Json -Compress)
Assert-True ($answer.exitCode -eq 0) "info failed ($($answer.exitCode)): $($answer.stderr)"
$lines = @($answer.stdout -split '\r?\n' | Where-Object { $_.Trim() })
Assert-True ($lines.Count -eq 1) "stdout must hold one JSON line, not $($lines.Count):`n$($answer.stdout)"
$response = $lines[0] | ConvertFrom-Json -AsHashtable
Assert-True ($response.schema -eq 1 -and $response.data.command -eq 'info' -and $response.files -is [array]) 'The response is not dd''s schema 1.'
Assert-True ($answer.stderr -match 'build dir') 'The command''s own output must reach stderr.'

Write-Host "Project commands: $checks checks, 0 failed"
