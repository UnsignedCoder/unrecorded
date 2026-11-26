# Refreshes the dev board's data (tools/devboard/data.js).
#   .\tools\devboard\refresh.ps1            re-read the last test run, git, docs
#   .\tools\devboard\refresh.ps1 -RunTests  run every unit/QML test first
#   .\tools\devboard\refresh.ps1 -Watch 20  keep refreshing every 20 s (an open board updates itself)
param([switch]$RunTests, [int]$Watch = 0)
$ErrorActionPreference = 'Stop'
$Root = Resolve-Path "$PSScriptRoot\..\.."
. "$Root\tools\dev-shell.ps1" *> $null
if (-not $env:YTM_DESKTOP_HOME) { $env:YTM_DESKTOP_HOME = Join-Path $env:TEMP 'ytm-test-home' }
$env:PYTHONIOENCODING = 'utf-8'
$Args = @('-I', "$Root\tools\devboard\export.py")
if ($RunTests) { $Args += '--run-tests' }
if ($Watch -gt 0) { $Args += @('--watch', $Watch) }
python @Args
