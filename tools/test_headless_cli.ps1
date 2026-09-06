# Purpose: Verify Diffractor's dd.ps1 wrapper and tools/diffractor.ps1 contract without building
# or starting the application: that dd.ps1 has valid syntax, handles every verb in tools/diffractor.ps1's
# ValidateSet (mapping 'release' -> 'publish' so 'dd release' stays a Release build), exits 0 on help
# and 2 on unknown commands, and forwards 'info' cleanly end to end.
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

$ddScript = Join-Path $repo 'dd.ps1'
$null = Get-ScriptAst $ddScript
$ddText = Get-Content -LiteralPath $ddScript -Raw
Assert-True (Test-Path -LiteralPath (Join-Path $repo 'dd')) 'POSIX ./dd wrapper must exist at repo root.'
Assert-True (Test-Path -LiteralPath (Join-Path $repo 'cmake/dependencies.cmake')) 'cmake/dependencies.cmake must exist.'

# Every command in tools/diffractor.ps1's ValidateSet must be wired in dd.ps1.
$driver = Get-ScriptAst (Join-Path $repo 'tools/diffractor.ps1')
$command = @($driver.ParamBlock.Parameters | Where-Object { $_.Name.VariablePath.UserPath -eq 'Command' })
$validateSet = @($command[0].Attributes | Where-Object { $_.TypeName.Name -eq 'ValidateSet' })
Assert-True ($validateSet.Count -eq 1) 'tools/diffractor.ps1 must list its commands in a ValidateSet.'
$verbs = @($validateSet[0].PositionalArguments | ForEach-Object { $_.Value } | Where-Object { $_ -and $_ -ne 'help' })

foreach ($verb in $verbs) {
    if ($verb -eq 'release') {
        Assert-True ($ddText -match "'publish'") "dd.ps1 must map tools/diffractor.ps1's 'release' verb to 'publish'."
    } else {
        Assert-True ($ddText -match "'$([regex]::Escape($verb))'") "dd.ps1 does not dispatch tools/diffractor.ps1's '$verb' verb."
    }
}

$pwsh = Join-Path $PSHOME $(if ($IsWindows) { 'pwsh.exe' } else { 'pwsh' })

& $pwsh -NoProfile -File $ddScript help | Out-Null
Assert-True ($LASTEXITCODE -eq 0) "dd.ps1 help must exit 0 (got $LASTEXITCODE)."

& $pwsh -NoProfile -File $ddScript __unknown_verb__ 2>$null | Out-Null
Assert-True ($LASTEXITCODE -eq 2) "dd.ps1 unknown command must exit 2 (got $LASTEXITCODE)."

$infoOut = & $pwsh -NoProfile -File $ddScript info 2>&1 | Out-String
Assert-True ($LASTEXITCODE -eq 0) "dd.ps1 info failed ($LASTEXITCODE): $infoOut"
Assert-True ($infoOut -match 'build dir') "dd.ps1 info output must report build dir."

Write-Host "Project commands: $checks checks, 0 failed"
