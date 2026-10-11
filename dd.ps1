$ErrorActionPreference = 'Stop'

$cmd  = if ($args.Count -gt 0) { [string]$args[0] } else { '' }
$rest = if ($args.Count -gt 1) { @($args[1..($args.Count - 1)]) } else { @() }

function Show-Usage([switch]$Stderr) {
    $text = @'
Usage: .\dd.ps1 <command> [args...]   (or: dd <command> [args...])

Commands:
  build         Configure and build Debug and Release
  debug         Configure and build Debug
  release       Configure and build Release
  asan          Configure, build and run sanitizer CTest (including unit suite)
  asan-read     Sanitizer run over a real collection, read only (tools/asan_run.py read)
  asan-write    Sanitizer run of everything that writes, on generated files (tools/asan_run.py write)
  test          Build and run CTest for Debug and Release
  test-debug    Build and run CTest for Debug
  test-release  Build and run CTest for Release
  run           Build Release and launch exe/diffractor64.exe
  desktop       Package desktop release (tools/diffractor.ps1 desktop)
  store         Package Store MSIX (tools/diffractor.ps1 store)
  deploy        Upload installers to GCS (tools/diffractor.ps1 deploy)
  publish       Tag HEAD and publish GitHub release (tools/diffractor.ps1 release)
  run32         Build and run 32-bit diffractor32.exe
  cpu           Build and run x64 with software renderer
  bean          Run release gate with temp files on bean NAS
  code          Open VS Code in an MSVC developer environment
  vs            Open this folder in Visual Studio
  vs-debug      Build and open in the Visual Studio debugger
  loc           Regenerate GeoNames location files in exe/
  bump-build    Increment build number in version files
  bump-ver      Increment patch version and build number
  clear-cache   Clear Windows icon and thumbnail caches
  setup         Check or install prerequisites (tools/diffractor.ps1 setup)
  info          Show host, build paths and toolchain info
  linux         Build and run Linux binary in WSL
  deb           Build Linux Release and package .deb in WSL
  clean         Remove Windows build directories
  fmt           Run clang-format on repo sources
  env           Import the MSVC compiler environment into this shell
  help          Show this help
'@
    if ($Stderr) { [Console]::Error.WriteLine($text) } else { Write-Host $text }
}

if (-not $cmd -or $cmd -in @('help', '-h', '--help', '/?')) {
    Show-Usage
    exit 0
}

function Enter-Msvc {
    if ($env:VSCMD_VER -and (Get-Command cl.exe -ErrorAction SilentlyContinue)) { return }
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path -LiteralPath $vswhere)) { throw 'Visual Studio installer (vswhere.exe) not found.' }
    $arch = if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') { 'arm64' } else { 'x64' }
    $reqs = if ($arch -eq 'arm64') { @('Microsoft.VisualStudio.Component.VC.Tools.ARM64') } else { @('Microsoft.VisualStudio.Component.VC.Tools.x86.x64') }
    $vsArgs = @('-latest', '-products', '*')
    foreach ($r in $reqs) { $vsArgs += @('-requires', $r) }
    $vsArgs += @('-property', 'installationPath')
    $vs   = @(& $vswhere @vsArgs) | Select-Object -First 1
    if (-not $vs) { throw 'Visual Studio with required C++ build tools not found.' }
    $env:VSCMD_VER = $null
    $env:VSCMD_ARG_TGT_ARCH = $null
    $env:VSCMD_ARG_HOST_ARCH = $null
    $vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvarsall.bat'
    & $env:ComSpec /d /s /c "`"$vcvars`" $arch >nul && set" | ForEach-Object {
        if ($_ -match '^([^=]+)=(.*)$') {
            [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process')
        }
    }
    foreach ($tool in @('cl.exe', 'link.exe', 'rc.exe')) {
        if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
            throw "MSVC environment incomplete: $tool not found after vcvarsall.bat."
        }
    }
}

if ($cmd -eq 'env') {
    Enter-Msvc
    return
}

function Invoke-Checked([string]$Exe, [string[]]$Arguments) {
    if ($Arguments -like '-tool:*') { & $Exe @Arguments | Write-Output }
    else { & $Exe @Arguments }
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

function Build-Config([string]$Preset, [string[]]$Extra) {
    Enter-Msvc
    Invoke-Checked cmake @('--preset', $Preset)
    Invoke-Checked cmake (@('--build', '--preset', $Preset) + $Extra)
}

function Test-Config([string]$BuildPreset, [string]$TestPreset, [string[]]$Extra) {
    Build-Config $BuildPreset @()
    Invoke-Checked ctest (@('--preset', $TestPreset) + $Extra)
}

Push-Location $PSScriptRoot
try {
    switch ($cmd) {
        'build'        { Build-Config 'debug' $rest; Build-Config 'release' $rest }
        'debug'        { Build-Config 'debug' $rest }
        'release'      { Build-Config 'release' $rest }
        'asan'         { Test-Config 'asan' 'asan' $rest }
        'asan-read'    { Build-Config 'asan' @(); Invoke-Checked python (@('-B', (Join-Path $PSScriptRoot 'tools\asan_run.py'), 'read') + $rest) }
        'asan-write'   { Build-Config 'asan' @(); Invoke-Checked python (@('-B', (Join-Path $PSScriptRoot 'tools\asan_run.py'), 'write') + $rest) }
        'test'         { Test-Config 'debug' 'debug-checks' $rest; Test-Config 'release' 'release' $rest }
        'test-debug'   { Test-Config 'debug' 'debug-checks' $rest }
        'test-release' { Test-Config 'release' 'release' $rest }
        'run'          { Build-Config 'release' @('--target', 'diffractor'); Invoke-Checked (Join-Path $PSScriptRoot 'exe\diffractor64.exe') $rest }
        'publish'      { Invoke-Checked pwsh (@('-NoProfile', '-File', (Join-Path $PSScriptRoot 'tools\diffractor.ps1'), 'release') + $rest) }
        'vs'           {
            if ($rest.Count -gt 0) { throw 'vs does not accept arguments.' }
            $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
            if (-not (Test-Path -LiteralPath $vswhere)) { throw 'Visual Studio installer (vswhere.exe) not found.' }
            $devenv = & $vswhere -latest -find 'Common7\IDE\devenv.exe'
            if ($LASTEXITCODE -ne 0) { throw "vswhere failed with exit code $LASTEXITCODE." }
            if (-not $devenv) { throw 'Visual Studio IDE not found. Build Tools alone cannot open a folder.' }
            Start-Process -FilePath $devenv -ArgumentList ('"{0}"' -f $PSScriptRoot) -WorkingDirectory $PSScriptRoot
        }
        'vs-debug'     { Invoke-Checked pwsh (@('-NoProfile', '-File', (Join-Path $PSScriptRoot 'tools\diffractor.ps1'), 'vs') + $rest) }
        { $_ -in @('desktop', 'store', 'deploy', 'run32', 'cpu', 'bean', 'code', 'loc', 'bump-build', 'bump-ver', 'clear-cache', 'setup', 'info', 'linux', 'deb') } {
            Invoke-Checked pwsh (@('-NoProfile', '-File', (Join-Path $PSScriptRoot 'tools\diffractor.ps1'), $cmd) + $rest)
        }
        'clean'        { Remove-Item -Recurse -Force -ErrorAction SilentlyContinue build\debug, build\release }
        'fmt'          {
            $cf = Get-Command clang-format -ErrorAction SilentlyContinue
            if (-not $cf) { throw 'clang-format not found on PATH.' }
            $files = Get-ChildItem src -Recurse -File -ErrorAction SilentlyContinue |
                Where-Object { $_.Extension -in @('.h', '.hpp', '.c', '.cpp', '.mm') } |
                Select-Object -ExpandProperty FullName
            if ($files) { Invoke-Checked $cf.Source (@('-i') + $files) }
        }
        default {
            [Console]::Error.WriteLine("Unknown command: $cmd`n")
            Show-Usage -Stderr
            exit 2
        }
    }
}
finally {
    Pop-Location
}
