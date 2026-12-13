# Purpose: Check SDK SymStore discovery and symbol-publishing failures without touching a real store.

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$tokens = $null
$errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile(
    (Join-Path $repo 'tools/diffractor.ps1'), [ref]$tokens, [ref]$errors)
if ($errors.Count) { throw "tools/diffractor.ps1 has syntax errors: $errors" }
foreach ($name in 'Get-SymStore', 'Add-ToSymbolStore') {
    $definition = @($ast.FindAll({
        param($node)
        $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq $name
    }, $false))
    if ($definition.Count -ne 1) { throw "Expected one definition of $name." }
    . ([ScriptBlock]::Create($definition[0].Extent.Text))
}

function Assert-Failure([scriptblock]$Action, [string]$Message) {
    try { & $Action }
    catch {
        if ($_.Exception.Message -notlike "*$Message*") { throw }
        return
    }
    throw "Expected failure containing '$Message'."
}

$fixture = Join-Path (Join-Path $repo 'tmp') ('release-tools-' + [guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($fixture) | Out-Null
$previousLocalAppData = $env:LOCALAPPDATA
try {
    $env:LOCALAPPDATA = Join-Path $fixture 'local'
    $SdkRoot = Join-Path $fixture 'Windows Kits\10\bin'
    $ToolsDir = Join-Path $fixture 'tools'
    [IO.Directory]::CreateDirectory($ToolsDir) | Out-Null
    [IO.File]::WriteAllText((Join-Path $ToolsDir 'symstore.exe'), 'Not an SDK tool.')
    Assert-Failure { Get-SymStore } 'Install the Windows SDK'

    $expected = Join-Path $fixture 'Windows Kits\10\Debuggers\x64\symstore.exe'
    [IO.Directory]::CreateDirectory((Split-Path -Parent $expected)) | Out-Null
    [IO.File]::WriteAllText($expected, 'SDK lookup fixture; never executed.')
    if ((Get-SymStore) -cne $expected) { throw 'SymStore was not taken from the SDK.' }

    $images = Join-Path $env:LOCALAPPDATA 'Microsoft\WindowsSDK\Debuggers'
    foreach ($version in '10.0.26100.7705', '10.0.26100.900') {
        $userTool = Join-Path $images "$version\Windows Kits\10\Debuggers\x64\symstore.exe"
        [IO.Directory]::CreateDirectory((Split-Path -Parent $userTool)) | Out-Null
        [IO.File]::WriteAllText($userTool, 'Per-user SDK fixture; never executed.')
    }
    if ((Get-SymStore) -cne $expected) { throw 'The installed machine SDK must take precedence.' }
    Remove-Item -LiteralPath $expected
    $newest = Join-Path $images '10.0.26100.7705\Windows Kits\10\Debuggers\x64\symstore.exe'
    if ((Get-SymStore) -cne $newest) { throw 'Select the newest SDK image by numeric version, not by text order.' }

    function Get-SymStore { 'Invoke-FakeSymStore' }
    function Invoke-FakeSymStore {
        $script:Forwarded = @($args)
        $global:LASTEXITCODE = $script:FakeExitCode
    }
    $script:Forwarded = @()
    $script:FakeExitCode = 0
    Assert-Failure { Add-ToSymbolStore -File (Join-Path $fixture 'absent.pdb') } 'Symbol input not found'
    if ($script:Forwarded.Count) { throw 'A missing input reached SymStore.' }

    $inputFile = Join-Path $fixture 'file with spaces.pdb'
    [IO.File]::WriteAllText($inputFile, 'Symbol argument fixture.')
    Add-ToSymbolStore -File $inputFile
    if (($script:Forwarded -join '|') -cne "add|/r|/f|$inputFile|/s|c:\code\symbols|/t|Diffractor|/compress") {
        throw 'Symbol-store arguments changed or a path was split.'
    }
    $script:FakeExitCode = 7
    Assert-Failure { Add-ToSymbolStore -File $inputFile } 'SymStore exit code 7'

    foreach ($name in 'Build-Desktop', 'Build-Store') {
        $definition = $ast.Find({
            param($node)
            $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq $name
        }, $false)
        $first = $definition.Body.EndBlock.Statements[0].Extent.Text
        if ($first -ne '$null = Get-SymStore') { throw "$name must check SymStore before changing release state." }
    }

    # Each build's installer is the one installer/diff.nsi makes for its ARCH, carrying that build's program, and
    # desktop, release and deploy publish the installers and zips under the names the app's updater and
    # diffractor.com ask for.
    foreach ($name in 'Get-DesktopPackages', 'Get-DesktopArtifacts') {
        $definition = @($ast.FindAll({
            param($node)
            $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq $name
        }, $false))
        if ($definition.Count -ne 1) { throw "Expected one definition of $name." }
        . ([ScriptBlock]::Create($definition[0].Extent.Text))
    }
    $nsi = [IO.File]::ReadAllText((Join-Path $repo 'installer/diff.nsi'))
    $programs = @{}
    foreach ($match in [regex]::Matches($nsi, '(?m)^!define (PRODUCT(?:32|64)_EXE) "([^"]+)"')) {
        $programs[$match.Groups[1].Value] = $match.Groups[2].Value
    }
    $packages = @(Get-DesktopPackages)
    if (@($packages.Arch | Sort-Object) -join ',' -cne 'x64,x86') { throw 'Expected one package for each build.' }
    foreach ($package in $packages) {
        $block = [regex]::Match($nsi, '(?ms)^!(?:else )?if "\$\{ARCH\}" == "' + $package.Arch + '"\r?\n(.*?)^!(?:else|endif)')
        if (-not $block.Success) { throw "installer/diff.nsi makes no $($package.Arch) installer." }
        $setup = [regex]::Match($block.Groups[1].Value, '!define SETUP_FILE "([^"]+)"').Groups[1].Value
        $program = [regex]::Match($block.Groups[1].Value, '!define ARCH_EXE "\$\{(\w+)\}"').Groups[1].Value
        if ($setup -cne $package.Setup) { throw "The $($package.Arch) installer is $setup, not $($package.Setup)." }
        if ($programs[$program] -cne $package.Exe) { throw "The $($package.Arch) installer carries $($programs[$program])." }
    }
    $artifacts = @(Get-DesktopArtifacts)
    if ($artifacts.Count -ne 4 -or @($artifacts | Sort-Object -Unique).Count -ne 4) {
        throw 'Expected an installer and a zip, each named apart, for each build.'
    }
}
finally {
    $env:LOCALAPPDATA = $previousLocalAppData
    Remove-Item -LiteralPath $fixture -Recurse -Force
}
Write-Host 'PASS: machine/per-user SDK SymStore, version order, missing SDK/input, quoted paths, failed publish and packaging preflights, and each build''s installer and zip.'
exit 0
