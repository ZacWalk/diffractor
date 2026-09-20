<#
.SYNOPSIS
    Diffractor repository lint: the mechanically checkable subset of AGENTS.md.

.DESCRIPTION
    AGENTS.md states architectural rules as prose. Prose is advisory; this script is not.
    Every rule here corresponds to a named rule in AGENTS.md and fails the build when broken,
    so a boundary violation is caught by `.\dd.ps1 test` rather than by review.

    Only rules that can be decided by inspecting text belong here. Rules that need type or
    call-graph knowledge -- "no I/O under an index lock", "no UI-owned object captured by a
    worker" -- stay in AGENTS.md as review rules, because a lint that guesses at them would
    produce false positives and be turned off.

.PARAMETER Fix
    Reserved. No rule is auto-fixable today.

.EXAMPLE
    pwsh -File tools/lint_repo.ps1
#>

[CmdletBinding()]
param(
    [switch]$Quiet
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
Push-Location $repo

function Get-BlankedSource {
    <#
        Replaces comments and literals with spaces of the same length, so offsets and line numbers
        stay valid while brackets inside them stop counting as structure.
    #>
    param([string]$Text)

    $sb = [System.Text.StringBuilder]::new($Text)
    $n = $Text.Length
    $i = 0

    $blank = {
        param($at)
        if ($Text[$at] -ne "`n" -and $Text[$at] -ne "`r") { $sb[$at] = ' ' }
    }

    while ($i -lt $n) {
        $c = $Text[$i]
        $next = if ($i + 1 -lt $n) { $Text[$i + 1] } else { [char]0 }

        # A C++14 digit separator (100'000) does not open a character literal. The token the quote
        # ends decides it: a number starts with a digit, and a literal prefix (u8'x', L'x') does
        # not. Read as a literal, one separator blanked everything up to the next quote in the file.
        $isSeparator = $false
        if ($c -eq "'" -and $i -gt 0) {
            $s = $i
            while ($s -gt 0 -and "$($Text[$s - 1])" -match '[0-9A-Za-z_.]') { $s-- }
            $isSeparator = $s -lt $i -and [char]::IsDigit($Text[$s])
        }

        if ($c -eq '/' -and $next -eq '/') {
            while ($i -lt $n -and $Text[$i] -ne "`n") { & $blank $i; $i++ }
        }
        elseif ($c -eq '/' -and $next -eq '*') {
            & $blank $i; $i++
            while ($i -lt $n) {
                if ($Text[$i] -eq '*' -and $i + 1 -lt $n -and $Text[$i + 1] -eq '/') {
                    & $blank $i; & $blank ($i + 1); $i += 2
                    break
                }
                & $blank $i; $i++
            }
        }
        elseif ($c -eq 'R' -and $next -eq '"') {
            $open = $Text.IndexOf('(', $i + 2)
            if ($open -lt 0) { $i++; continue }
            $terminator = ')' + $Text.Substring($i + 2, $open - ($i + 2)) + '"'
            $end = $Text.IndexOf($terminator, $open)
            if ($end -lt 0) { $i++; continue }
            for ($k = $i; $k -lt $end + $terminator.Length; $k++) { & $blank $k }
            $i = $end + $terminator.Length
        }
        elseif (($c -eq '"' -or $c -eq "'") -and -not $isSeparator) {
            $quote = $c
            & $blank $i; $i++
            while ($i -lt $n -and $Text[$i] -ne $quote) {
                if ($Text[$i] -eq '\') { & $blank $i; $i++; if ($i -lt $n) { & $blank $i; $i++ }; continue }
                & $blank $i; $i++
            }
            if ($i -lt $n) { & $blank $i; $i++ }
        }
        else { $i++ }
    }

    return $sb.ToString()
}

$script:blankedSources = @{}

function Get-BlankedFile {
    <#
        A source file's text with comments and literals blanked, read and blanked once however many
        rules ask for it: blanking is most of what the lint costs.
    #>
    param([string]$Path)

    if (-not $script:blankedSources.ContainsKey($Path)) {
        $raw = Get-Content -Raw -LiteralPath $Path
        $script:blankedSources[$Path] = if ($raw) { Get-BlankedSource $raw } else { '' }
    }

    return $script:blankedSources[$Path]
}

function Find-TypeDefinitions {
    <#
        The struct, union, and enum types a header defines at file scope, each as its name and
        where it is defined. Forward declarations (without a body) are passed over.
    #>
    param([string]$Path)

    $text = Get-BlankedFile $Path
    if (-not $text) { return }

    $token = [regex]'(?:typedef\s+)?\b(?:struct|union|enum)\s+([A-Za-z_]\w*)\s*\{|[{}]'
    $depth = 0
    $line = 1
    $counted = 0

    foreach ($m in $token.Matches($text)) {
        if ($m.Value -eq '}') {
            if ($depth -gt 0) { $depth-- }
        }
        elseif ($m.Value -eq '{') {
            $depth++
        }
        else {
            if ($depth -eq 0) {
                $line += $text.Substring($counted, $m.Index - $counted).Split("`n").Count - 1
                $counted = $m.Index
                [pscustomobject]@{ Name = $m.Groups[1].Value; At = "src/$(Split-Path $Path -Leaf):$line" }
            }
            $depth++
        }
    }
}

try {
    # secrets.h is generated locally and git-ignored; it is not part of the source contract.
    # dd_test.h is vendored from dd.
    $srcFiles = Get-ChildItem src -File -Include *.c, *.h -Recurse |
        Where-Object { $_.Name -ne 'secrets.h' }
    $testFiles = Get-ChildItem tests -File -Include *.c, *.h -Recurse |
        Where-Object { $_.Name -ne 'dd_test.h' }
    $sourceFiles = @($srcFiles) + @($testFiles)

    # The documentation set is what the repository publishes, so it is what git tracks. A private
    # working note left in docs/ -- ignored, excluded, or simply not added yet -- owns nothing and
    # promises nothing, and failing the ownership rule for one only teaches the reader to ignore it.
    $trackedDocs = [System.Collections.Generic.HashSet[string]]::new(
        [string[]]@(git ls-files 'docs/*.md' 2>$null | ForEach-Object { Split-Path $_ -Leaf }),
        [System.StringComparer]::OrdinalIgnoreCase)

    $publishedDocs = { Get-ChildItem docs -Filter *.md | Where-Object { $trackedDocs.Contains($_.Name) } }

    # What an agent is told to read: the published documents, AGENTS.md and the README.
    $docFiles = @(& $publishedDocs) + @(Get-Item AGENTS.md) + @(Get-Item README.md)

    $rules = [ordered]@{}

    # ---------------------------------------------------------------- code boundaries

    $rules['purpose-comment'] = @{
        Why   = 'AGENTS.md "Rules": every src and test file states what it is for.'
        Check = {
            $sourceFiles | Where-Object {
                ((Get-Content $_.FullName -TotalCount 25) -join "`n") -notmatch '//\s*Purpose:'
            } | ForEach-Object {
                $rel = Resolve-Path -Relative $_.FullName
                "$($rel -replace '^\.[\\/]', '' -replace '\\', '/'): no '// Purpose:' in the first 25 lines"
            }
        }
    }

    $rules['no-app-threads'] = @{
        Why   = 'AGENTS.md "Rules": work is posted to a queue, or a real-time loop runs on sys_thread_start, never a raw OS or C thread.'
        Check = {
            $sourceFiles |
                Where-Object { $_.Name -notmatch '^(platform_|test_)' } |
                Select-String -Pattern '\b(?:CreateThread|_beginthread|_beginthreadex|pthread_create|thrd_create|SDL_CreateThread)\s*\(' |
                ForEach-Object { "$($_.Filename):$($_.LineNumber): $($_.Line.Trim())" }
        }
    }

    $rules['platform-containment'] = @{
        Why   = 'AGENTS.md "Rules": system calls belong in platform* files.'
        Check = {
            $sourceFiles |
                Where-Object { $_.Name -notmatch '^(platform_|platform\.h$|test_platform_|test_runner_win\.c$)' } |
                Select-String -Pattern '#include\s*[<"](?:[Ww]indows\.h|d3d11|dxgi|dwrite|shlobj|shellapi|wincodec)|\b(?:HWND|LRESULT|WPARAM|LPARAM)\b' |
                ForEach-Object { "$($_.Filename):$($_.LineNumber): $($_.Line.Trim())" }
        }
    }

    $rules['sqlite-containment'] = @{
        Why   = 'docs/design.md "The database": SQLite belongs to the database modules.'
        Check = {
            $sourceFiles |
                Where-Object { $_.Name -notmatch '^(model_db|model_tile_cache|test_)' } |
                Select-String -Pattern '\bsqlite3_' |
                ForEach-Object { "$($_.Filename):$($_.LineNumber): $($_.Line.Trim())" }
        }
    }

    $rules['one-definition'] = @{
        Why   = 'AGENTS.md "Rules": two headers defining a struct, union, or enum of the same name collide when both are included.'
        Check = {
            $sourceFiles | Where-Object { $_.Extension -eq '.h' } | ForEach-Object { Find-TypeDefinitions $_.FullName } |
                Group-Object Name |
                Where-Object { @($_.Group | ForEach-Object { ($_.At -split ':')[0] } | Select-Object -Unique).Count -gt 1 } |
                ForEach-Object {
                    "$($_.Name) is defined in $(@($_.Group | ForEach-Object { $_.At }) -join ' and ') -- rename one, or keep it internal to its .c file"
                }
        }
    }

    $rules['one-build-description'] = @{
        Why   = 'CMake is the only description of the build; a second one drifts from it.'
        Check = {
            $tracked = @(git ls-files '*.sln' '*.vcxproj' '*.vcxproj.filters' 2>$null) |
                Where-Object { $_ }

            $tracked | ForEach-Object { "$_ -- describe the build in CMakeLists.txt or cmake/vendored/" }
        }
    }

    # ---------------------------------------------------------------- documentation integrity
    # Docs are read as fact by an agent, so a stale one is worse than a missing one.

    $rules['doc-links'] = @{
        Why   = 'A broken link in a doc an agent is told to consult sends it to the wrong place.'
        Check = {
            $workspace = Split-Path -Parent $repo
            foreach ($d in $docFiles) {
                $text = Get-Content $d.FullName -Raw
                foreach ($m in [regex]::Matches($text, '\]\(([^)#:]+?)(?:#[^)]*)?\)')) {
                    $target = $m.Groups[1].Value.Trim()
                    if ($target -match '^(https?:|mailto:)') { continue }
                    $full = [System.IO.Path]::GetFullPath((Join-Path $d.DirectoryName $target))
                    if (Test-Path $full) { continue }
                    # A link into a sibling repository is checked where the sibling is checked out beside
                    # this one, as in the workspace; a lone clone, as in CI, cannot check it.
                    if (-not $full.StartsWith($repo + [System.IO.Path]::DirectorySeparatorChar, 'OrdinalIgnoreCase')) {
                        $sibling = ($full.Substring($workspace.Length).TrimStart('\', '/') -split '[\\/]')[0]
                        if (-not $sibling -or -not (Test-Path (Join-Path $workspace $sibling))) { continue }
                    }
                    "$($d.Name): broken link -> $target"
                }
            }
        }
    }

    $rules['doc-anchors'] = @{
        Why   = 'A link to a section that no longer exists lands the reader at the top of a 1200-line document.'
        Check = {
            # GitHub slug rules: lower-case, punctuation dropped, spaces to hyphens.
            $headings = @{}
            $slugsFor = {
                param($path)
                $set = @{}
                foreach ($line in (Get-Content $path)) {
                    if ($line -match '^#{1,6}\s+(.*)$') {
                        $s = $Matches[1].Trim().ToLowerInvariant()
                        $s = $s -replace '`', '' -replace '\[([^\]]*)\]\([^)]*\)', '$1'
                        $s = $s -replace '[^\p{L}\p{Nd} _-]', ''
                        $set[($s -replace ' ', '-')] = $true
                    }
                }
                $set
            }

            foreach ($d in $docFiles) {
                $text = Get-Content $d.FullName -Raw
                foreach ($m in [regex]::Matches($text, '\]\(([^)\s]*?)#([^)\s]+)\)')) {
                    $target = $m.Groups[1].Value
                    $file = if ($target) { Join-Path $d.DirectoryName $target } else { $d.FullName }
                    if (-not (Test-Path $file)) { continue }   # doc-links already reports this
                    $key = (Resolve-Path $file).Path
                    if (-not $headings.ContainsKey($key)) { $headings[$key] = & $slugsFor $key }
                    $frag = $m.Groups[2].Value.ToLowerInvariant()
                    if (-not $headings[$key].ContainsKey($frag)) {
                        "$($d.Name): #$frag is not a heading in $(Split-Path $file -Leaf)"
                    }
                }
            }
        }
    }

    $rules['doc-code-anchors'] = @{
        # third-party.md is excluded: its "src/..." paths are paths inside vendored packages,
        # not paths in this repository.
        Why   = 'The "Where this lives" anchors are the routing an agent uses; a renamed file must not silently orphan one.'
        Check = {
            foreach ($d in ($docFiles | Where-Object { $_.Name -ne 'third-party.md' })) {
                $text = Get-Content $d.FullName -Raw
                # Longest extension first, and a boundary after it: bare 'h' would otherwise claim
                # the '.h' of a '.hlsl' shader and report the truncation as a missing file.
                foreach ($m in [regex]::Matches($text, '(?<![\w./-])(?:\.\./)*(src/[A-Za-z0-9_./-]+\.(?:hlsli|hlsl|cpp|c|h))(?![\w])')) {
                    $p = $m.Groups[1].Value
                    if (-not (Test-Path $p)) { "$($d.Name): references missing $p" }
                }
            }
        }
    }

    $rules['doc-ownership'] = @{
        Why   = 'AGENTS.md "Where to look": every document is routed from AGENTS.md, or an agent never finds it.'
        Check = {
            $agents = Get-Content AGENTS.md -Raw
            # v-*.md are release records; only the current one is named in AGENTS.md.
            & $publishedDocs |
                Where-Object { $_.Name -notmatch '^v-\d' } |
                Where-Object { $agents -notmatch [regex]::Escape("docs/$($_.Name)") } |
                ForEach-Object { "AGENTS.md: docs/$($_.Name) is not named in 'Where to look'" }
        }
    }

    $rules['doc-where-this-lives'] = @{
        # v-*.md are version records -- release notes and post-release context -- not subject
        # documents, and own no code.
        Why   = 'Each subject document names the source that implements it, so a reader can route without searching.'
        Check = {
            & $publishedDocs |
                Where-Object { $_.Name -notmatch '^v-' } |
                Where-Object { (Get-Content $_.FullName -Raw) -notmatch '(?m)^##+\s+Where this lives\s*$' } |
                ForEach-Object { "docs/$($_.Name): no '## Where this lives' section" }
        }
    }

    $rules['test-taxonomy'] = @{
        Why   = 'docs/testing.md "Taxonomy": a test file with no row is a subject nobody has claimed.'
        Check = {
            $testing = Get-Content docs\testing.md -Raw
            Get-ChildItem tests -Filter 'test_*.c' |
                Where-Object { $testing -notmatch [regex]::Escape($_.Name) } |
                ForEach-Object { "docs/testing.md: no row for tests/$($_.Name)" }
        }
    }

    # ---------------------------------------------------------------- run

    $failed = 0
    $violationCount = 0

    foreach ($name in $rules.Keys) {
        $violations = @(& $rules[$name].Check)

        if ($violations.Count -eq 0) {
            if (-not $Quiet) { Write-Host ("  PASS  {0}" -f $name) -ForegroundColor DarkGray }
        }
        else {
            $failed++
            $violationCount += $violations.Count
            Write-Host ("  FAIL  {0} ({1})" -f $name, $violations.Count) -ForegroundColor Red
            Write-Host ("        {0}" -f $rules[$name].Why) -ForegroundColor Yellow
            $violations | Select-Object -First 20 | ForEach-Object { Write-Host "        $_" }
            if ($violations.Count -gt 20) {
                Write-Host ("        ... and {0} more" -f ($violations.Count - 20))
            }
        }
    }

    Write-Host ""
    if ($failed -eq 0) {
        Write-Host ("Lint passed: {0} rules, no violations." -f $rules.Count) -ForegroundColor Green
        exit 0
    }

    Write-Host ("Lint FAILED: {0} of {1} rules, {2} violations." -f $failed, $rules.Count, $violationCount) -ForegroundColor Red
    exit 1
}
finally {
    Pop-Location
}
