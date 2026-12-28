# Local CI (plan 0.6.2): the GitHub Actions workflow, run on this machine instead.
#
# Checks out the commit into a dedicated worktree (local\ci\work, detached, never your working
# copy), then runs the same jobs as .github/workflows/ci.yml plus what CI can't do here (the Qt app):
#   1. hygiene   no secrets or account data in tracked files, no bytecode, valid findings.json,
#                no duplicate ADR numbers
#   1b. cve      tools\cve-check.ps1: every pin against OSV.dev + npm audit (docs/DEPENDENCIES.md);
#                a failure marks the run red but doesn't stop the build and tests
#   2. configure cmake --preset win-debug (vcpkg binary cache shared with the dev build)
#   3. build     cmake --build --preset win-debug (engine, CLI, app, tests)
#   4. test      ctest --preset win-debug (unit tests; live tests are never run by CI)
#   5. package   (-Package, the CD stage) tools\package.ps1: Release build, dist checks, installer;
#   5b. artifacts SHA256SUMS and exactly the files it lists (installer, portable zip, symbols),
#                each re-hashed, are kept as the run's artifacts
# Results: local\ci\runs\<time>-<sha>\ (one log per step + result.json), local\ci\latest.json.
# The dev board shows the latest run. Exit code 0 = green.
#
#   tools\ci\run-ci.ps1                 # HEAD of the main working copy
#   tools\ci\run-ci.ps1 -Ref phase/09-windows -Clean
#
# -Clean wipes the CI build folder first (a from-scratch build, like a fresh runner).
param(
    [string]$Ref = 'HEAD',
    [switch]$Clean,
    [switch]$Package
)
$ErrorActionPreference = 'Stop'
$Root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$CiDir = Join-Path $Root 'local\ci'
$Work = Join-Path $CiDir 'work'
$Lock = Join-Path $CiDir 'ci.lock'
New-Item -ItemType Directory -Force $CiDir | Out-Null

# One run at a time: a second trigger while one runs just exits (the hook re-runs on the next commit).
try { $LockStream = [IO.File]::Open($Lock, 'OpenOrCreate', 'ReadWrite', 'None') } catch { Write-Output 'Local CI is already running; skipped.'; exit 0 }

$Sha = (git -C $Root rev-parse $Ref).Trim()
$Short = $Sha.Substring(0, 8)
$Branch = (git -C $Root rev-parse --abbrev-ref $Ref).Trim()
$Stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$RunDir = Join-Path $CiDir "runs\$Stamp-$Short"
New-Item -ItemType Directory -Force $RunDir | Out-Null
$Steps = [System.Collections.Generic.List[object]]::new()
$Result = [ordered]@{ sha = $Sha; branch = $Branch; started = (Get-Date).ToString('o'); status = 'running'; steps = $Steps; tests = $null }
function Save-Result { $Result | ConvertTo-Json -Depth 5 | Set-Content (Join-Path $RunDir 'result.json') -Encoding utf8; Copy-Item (Join-Path $RunDir 'result.json') (Join-Path $CiDir 'latest.json') -Force }

function Invoke-Step([string]$Name, [scriptblock]$Body) {
    $Log = Join-Path $RunDir "$Name.log"
    $Watch = [Diagnostics.Stopwatch]::StartNew()
    $Status = 'passed'
    $global:LASTEXITCODE = 0
    # Native tools write progress to stderr; a step fails on its exit code, not on stderr text.
    $ErrorActionPreference = 'Continue'
    try {
        & $Body *>&1 | Out-File $Log -Encoding utf8
        if ($LASTEXITCODE -and $LASTEXITCODE -ne 0) { $Status = 'failed' }
    } catch {
        $_ | Out-File $Log -Append -Encoding utf8
        $Status = 'failed'
    }
    $Steps.Add([ordered]@{ name = $Name; status = $Status; seconds = [math]::Round($Watch.Elapsed.TotalSeconds, 1); log = $Log })
    Save-Result
    return $Status -eq 'passed'
}

Save-Result
try {
    # --- checkout: a detached worktree at the commit (created once, reused) ---
    $ok = Invoke-Step 'checkout' {
        if (-not (Test-Path (Join-Path $Work '.git'))) {
            git -C $Root worktree add --detach $Work $Sha
        } else {
            git -C $Work checkout --detach --force $Sha
            # Drop stray files but keep the build tree (incremental unless -Clean).
            git -C $Work clean -fdq -e build/
        }
        $global:LASTEXITCODE = 0
    }
    if ($ok -and $Clean -and (Test-Path (Join-Path $Work 'build'))) {
        # cmd's rmdir never follows junctions (PowerShell 5.1's Remove-Item -Recurse does).
        cmd /c rmdir /s /q (Join-Path $Work 'build')
    }

    # --- hygiene: the checks a reviewer would otherwise do by hand ---
    if ($ok) {
        $ok = Invoke-Step 'hygiene' {
            Push-Location $Work
            $Problems = @()
            $Tracked = git ls-files
            $Banned = $Tracked | Where-Object { $_ -match '(^|/)(cookies\.(bin|txt)|install_salt\.bin)$|\.ytmc$|(^|/)__pycache__/|\.pyc$|(^|/)CLAUDE(\.local)?\.md$|^\.claude/|^local/' }
            if ($Banned) { $Problems += "Tracked files that must never be committed: $($Banned -join ', ')" }
            # Secrets and account data by shape (cookie values, OAuth tokens, SAPISID hashes). Test sources
            # are skipped (redaction tests feed fake secrets on purpose); recorded fixtures are scanned.
            $Pattern = 'SAPISID=[A-Za-z0-9_/\-]{10,}|__Secure-3PAPISID=[A-Za-z0-9_/\-]{10,}|SAPISIDHASH [0-9]{10}_[0-9a-f]{40}|ya29\.[A-Za-z0-9_\-]{20,}|1//0[A-Za-z0-9_\-]{30,}|-----BEGIN (RSA |EC )?PRIVATE KEY-----'
            $Hits = git grep -I -n -E $Pattern -- . ':!tools/ci/run-ci.ps1' ':!tests/engine' ':!tests/app' 2>$null
            if ($Hits) { $Problems += "Possible secrets:`n$($Hits -join "`n")" }
            # The scrubbed fixtures must not carry the real account (names come from the env, never this file).
            foreach ($Needle in @($env:YTM_CI_ACCOUNT_NAMES -split ';' | Where-Object { $_ })) {
                $Found = git grep -I -n -i -F $Needle -- tests/fixtures 2>$null
                if ($Found) { $Problems += "Account data in fixtures ('$Needle'):`n$($Found -join "`n")" }
            }
            try { $null = Get-Content docs\security\findings.json -Raw | ConvertFrom-Json } catch { $Problems += "docs/security/findings.json is not valid JSON: $($_.Exception.Message)" }
            $Adrs = Select-String -Path docs\DECISIONS.md -Pattern '^### ADR-(\d{4}[a-z]?):' | ForEach-Object { $_.Matches[0].Groups[1].Value }
            $Dupes = $Adrs | Group-Object | Where-Object Count -gt 1 | ForEach-Object Name
            if ($Dupes) { $Problems += "Duplicate ADR numbers: $($Dupes -join ', ')" }
            Pop-Location
            if ($Problems) { $Problems | ForEach-Object { Write-Output $_ }; $global:LASTEXITCODE = 1 } else { Write-Output 'hygiene ok'; $global:LASTEXITCODE = 0 }
        }
    }

    # --- cve: known advisories against the pins (network: OSV.dev and the npm registry only) ---
    $CveOk = $true
    if ($ok) {
        $CveOk = Invoke-Step 'cve' { powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Work 'tools\cve-check.ps1') -Root $Work }
    }

    # --- configure / build / test: the workflow's job, app included ---
    # $Shell is expanded here, so the paths become single-quoted literals (a ' in a path is doubled).
    # Anything the child must evaluate itself is escaped (`$env:..., `$LASTEXITCODE): unescaped, it
    # would expand to this script's value when the step starts (always 0, Invoke-Step resets it).
    function ConvertTo-PsLiteral([string]$Text) { "'" + $Text.Replace("'", "''") + "'" }
    $Shell = ". $(ConvertTo-PsLiteral "$Root\tools\dev-shell.ps1") | Out-Null; Set-Location $(ConvertTo-PsLiteral $Work); `$env:YTM_DESKTOP_HOME = $(ConvertTo-PsLiteral "$CiDir\home");"
    if ($ok) { $ok = Invoke-Step 'configure' { powershell -NoProfile -ExecutionPolicy Bypass -Command "$Shell cmake --preset win-debug; exit `$LASTEXITCODE" } }
    if ($ok) { $ok = Invoke-Step 'build' { powershell -NoProfile -ExecutionPolicy Bypass -Command "$Shell cmake --build --preset win-debug; exit `$LASTEXITCODE" } }
    if ($ok) {
        $ok = Invoke-Step 'test' { powershell -NoProfile -ExecutionPolicy Bypass -Command "$Shell ctest --preset win-debug -j 1; exit `$LASTEXITCODE" }
        $Summary = Select-String -Path (Join-Path $RunDir 'test.log') -Pattern '(\d+)% tests passed, (\d+) tests failed out of (\d+)' | Select-Object -Last 1
        if ($Summary) {
            $g = $Summary.Matches[0].Groups
            $Result.tests = [ordered]@{ total = [int]$g[3].Value; failed = [int]$g[2].Value; passed = [int]$g[3].Value - [int]$g[2].Value }
        }
    }
    if ($ok -and $Package) {
        $ok = Invoke-Step 'package' { powershell -NoProfile -ExecutionPolicy Bypass -Command "$Shell .\tools\package.ps1; exit `$LASTEXITCODE" }
        if ($ok) {
            # The artifacts are exactly what SHA256SUMS lists, plus SHA256SUMS: out\ is kept between runs
            # (gitignored, so git clean leaves it), and anything else in it is not part of this build.
            $ok = Invoke-Step 'artifacts' {
                $OutDir = Join-Path $Work 'out'
                $Artifacts = New-Item -ItemType Directory -Force (Join-Path $RunDir 'artifacts')
                $Sums = Join-Path $OutDir 'SHA256SUMS'
                $Listed = @(Get-Content -LiteralPath $Sums -ErrorAction Stop | Where-Object { $_ } | ForEach-Object {
                    if ($_ -notmatch '^([0-9a-f]{64})  ([^\\/:]+)$') { throw "SHA256SUMS: unexpected line '$_'" }
                    [pscustomobject]@{ Hash = $Matches[1]; Name = $Matches[2] }
                })
                if (-not $Listed) { throw 'SHA256SUMS lists no files' }
                foreach ($Entry in $Listed) {
                    $File = Join-Path $OutDir $Entry.Name
                    $Hash = (Get-FileHash -LiteralPath $File -Algorithm SHA256 -ErrorAction Stop).Hash.ToLowerInvariant()
                    if ($Hash -ne $Entry.Hash) { throw "$($Entry.Name) does not match SHA256SUMS" }
                    Copy-Item -LiteralPath $File -Destination $Artifacts -ErrorAction Stop
                }
                Copy-Item -LiteralPath $Sums -Destination $Artifacts -ErrorAction Stop
                $Result.artifacts = @(Get-ChildItem $Artifacts -File | ForEach-Object Name)
                Write-Output "artifacts: $($Result.artifacts -join ', ')"
                $global:LASTEXITCODE = 0
            }
        }
    }
    $Result.status = if ($ok -and $CveOk) { 'passed' } else { 'failed' }
} finally {
    if ($Result.status -eq 'running') { $Result.status = 'failed' }
    $Result.finished = (Get-Date).ToString('o')
    Save-Result
    $LockStream.Dispose()
}
Write-Output ("Local CI {0} for {1} ({2}): {3}" -f $Result.status, $Short, $Branch, $RunDir)
if ($Result.status -ne 'passed') { exit 1 }
