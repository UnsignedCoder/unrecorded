# Installs the git post-commit hook that starts local CI (tools\ci\run-ci.ps1) in the background
# after every commit made in the main working copy. Commits in other worktrees (agents, the CI
# worktree itself) don't trigger it, so parallel work doesn't queue heavy builds.
#   tools\ci\install-hook.ps1            # install
#   tools\ci\install-hook.ps1 -Remove    # uninstall
param([switch]$Remove)
$ErrorActionPreference = 'Stop'
$Root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$HooksDir = (git -C $Root rev-parse --git-common-dir).Trim()
if (-not [IO.Path]::IsPathRooted($HooksDir)) { $HooksDir = Join-Path $Root $HooksDir }
$Hook = Join-Path $HooksDir 'hooks\post-commit'
if ($Remove) { Remove-Item $Hook -ErrorAction SilentlyContinue; Write-Output "Removed $Hook"; exit 0 }
$MainTop = $Root.Replace('\', '/')
# POSIX sh: Git for Windows runs hooks with its bundled sh.
$Body = @"
#!/bin/sh
# Local CI trigger (installed by tools/ci/install-hook.ps1). Main working copy only.
top=`$(git rev-parse --show-toplevel)
[ "`$top" = "$MainTop" ] || exit 0
powershell.exe -NoProfile -ExecutionPolicy Bypass -Command "Start-Process powershell.exe -WindowStyle Hidden -ArgumentList '-NoProfile','-ExecutionPolicy','Bypass','-File','$MainTop/tools/ci/run-ci.ps1'" >/dev/null 2>&1 &
exit 0
"@
[IO.File]::WriteAllText($Hook, $Body.Replace("`r`n", "`n"))
Write-Output "Installed $Hook (local CI runs after each commit in $Root)"
