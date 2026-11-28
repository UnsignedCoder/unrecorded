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
#                the installer, portable zip and SHA256SUMS are kept as the run's artifacts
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
    $Shell = ". '$Root\tools\dev-shell.ps1' | Out-Null; Set-Location '$Work'; `$env:YTM_DESKTOP_HOME = '$CiDir\home';"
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
        $ok = Invoke-Step 'package' { powershell -NoProfile -ExecutionPolicy Bypass -Command "$Shell .\tools\package.ps1; exit $LASTEXITCODE" }
        if ($ok) {
            $Artifacts = New-Item -ItemType Directory -Force (Join-Path $RunDir 'artifacts')
            Get-ChildItem (Join-Path $Work 'out') -File | Where-Object { $_.Name -match 'setup\.exe$|portable\.zip$|^SHA256SUMS$' } | Copy-Item -Destination $Artifacts
            $Result.artifacts = @(Get-ChildItem $Artifacts -File | ForEach-Object Name)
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
