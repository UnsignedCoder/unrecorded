# Local CI agent (plan 0.6.2): the "runner" of the local CI/CD platform. Not tied to one version
# control system: it watches every revision source this project has and starts the pipeline
# (tools\ci\run-ci.ps1) when any of them moves.
#   - git: HEAD of the main working copy (the local history)
#   - Diversion: the workspace's commit id (`dv status --commit-id-only`), the active VCS
# A run builds whatever is in git HEAD (both systems are committed together); a Diversion-only
# commit also triggers, so a commit made through the Diversion app is still checked.
#
#   tools\ci\ci-agent.ps1                 # watch every 60 s until stopped (Ctrl+C)
#   tools\ci\ci-agent.ps1 -Once           # check once, run if anything moved, exit
#   tools\ci\ci-agent.ps1 -Package        # also run the package stage (installer artifact)
#
# State lives in local\ci\agent-state.json (last revisions seen). The dev board shows local\ci\latest.json.
param(
    [int]$IntervalSeconds = 60,
    [switch]$Once,
    [switch]$Package
)
$ErrorActionPreference = 'Continue'
$Root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$State = Join-Path $Root 'local\ci\agent-state.json'
$Dv = Join-Path $env:USERPROFILE '.diversion\bin\dv.exe'
New-Item -ItemType Directory -Force (Split-Path $State) | Out-Null

function Get-Revisions {
    $Rev = [ordered]@{ git = ''; diversion = '' }
    $Rev.git = (git -C $Root rev-parse HEAD 2>$null | Select-Object -First 1)
    if (Test-Path $Dv) {
        Push-Location $Root
        $Id = (& $Dv status --commit-id-only 2>$null | Select-Object -First 1)
        Pop-Location
        if ($Id -match '^dv\.commit\.\d+$') { $Rev.diversion = $Id }
    }
    return $Rev
}

do {
    $Now = Get-Revisions
    $Last = if (Test-Path $State) { Get-Content $State -Raw | ConvertFrom-Json } else { $null }
    $Moved = (-not $Last) -or ($Last.git -ne $Now.git) -or ($Last.diversion -ne $Now.diversion)
    if ($Moved) {
        Write-Output ("{0}  new revision (git {1}, Diversion {2}): running the pipeline" -f (Get-Date -Format 'HH:mm:ss'), ($Now.git.Substring(0, [Math]::Min(8, $Now.git.Length))), $Now.diversion)
        # Not $Args: that is PowerShell's automatic variable for unbound arguments.
        $RunArgs = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $PSScriptRoot 'run-ci.ps1'))
        if ($Package) { $RunArgs += '-Package' }
        & powershell.exe @RunArgs | Select-Object -Last 1
        $Now | ConvertTo-Json | Set-Content $State -Encoding utf8
    }
    if (-not $Once) { Start-Sleep -Seconds $IntervalSeconds }
} while (-not $Once)
