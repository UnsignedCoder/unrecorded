# Installs the git post-commit hook that starts local CI (tools\ci\run-ci.ps1) in the background
# after every commit made in the main working copy. Commits in other worktrees (agents, the CI
# worktree itself) don't trigger it, so parallel work doesn't queue heavy builds.
#   tools\ci\install-hook.ps1            # install
#   tools\ci\install-hook.ps1 -Remove    # uninstall
# The hook goes where git looks for hooks (`git rev-parse --git-path hooks`): core.hooksPath when
# it is set, otherwise the common .git\hooks shared by every worktree. A post-commit hook that
# this script didn't write is never overwritten or removed.
param([switch]$Remove)
$ErrorActionPreference = 'Stop'
$Root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$Marker = '# Local CI trigger (installed by tools/ci/install-hook.ps1)'
# Relative answers (the default .git/hooks, a relative core.hooksPath) are relative to the
# working-copy root, which is where git -C runs this and where git runs hooks.
$HooksDir = (git -C $Root rev-parse --git-path hooks)
if ($LASTEXITCODE -ne 0 -or -not $HooksDir) { throw "git rev-parse --git-path hooks failed in $Root" }
$HooksDir = $HooksDir.Trim()
if (-not [IO.Path]::IsPathRooted($HooksDir)) { $HooksDir = Join-Path $Root $HooksDir }
$Hook = Join-Path $HooksDir 'post-commit'
$Ours = (Test-Path -LiteralPath $Hook) -and ((Get-Content -LiteralPath $Hook -Raw) -match [regex]::Escape($Marker))
if ($Remove) {
    if (-not (Test-Path -LiteralPath $Hook)) { Write-Output "No hook at $Hook"; exit 0 }
    if (-not $Ours) { throw "$Hook was not installed by this script: left in place" }
    Remove-Item -LiteralPath $Hook
    Write-Output "Removed $Hook"
    exit 0
}
if ((Test-Path -LiteralPath $Hook) -and -not $Ours) { throw "$Hook already exists and was not installed by this script: merge the trigger into it by hand" }
New-Item -ItemType Directory -Force $HooksDir | Out-Null
$MainTop = $Root.Replace('\', '/')
# POSIX sh: Git for Windows runs hooks with its bundled sh.
$Body = @"
#!/bin/sh
$Marker. Main working copy only.
top=`$(git rev-parse --show-toplevel)
[ "`$top" = "$MainTop" ] || exit 0
powershell.exe -NoProfile -ExecutionPolicy Bypass -Command "Start-Process powershell.exe -WindowStyle Hidden -ArgumentList '-NoProfile','-ExecutionPolicy','Bypass','-File','$MainTop/tools/ci/run-ci.ps1'" >/dev/null 2>&1 &
exit 0
"@
[IO.File]::WriteAllText($Hook, $Body.Replace("`r`n", "`n"))
Write-Output "Installed $Hook (local CI runs after each commit in $Root)"
