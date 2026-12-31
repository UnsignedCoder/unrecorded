# The 14.4.0 sign-in spike (docs/engine/AUTH.md "Android", ADR-0347): does Google's real sign-in
# work in Unrecorded's Android WebView, and with which user agent? A PERSON signs in with their own
# account; this script never types anything and no test or agent runs it.
#
#   tools\android\login-spike.ps1 -Apk <debug apk> [-Api 37|30] [-TimeoutSec 600] [-Keep] [-Restart]
#
# It starts the Google APIs emulator with a window (ytm-api37 by default), takes the shared
# emulator lock, installs the debug APK and runs the LoginSpike instrumentation: Unrecorded's real
# LoginActivity opens on accounts.google.com in the emulator's window. Sign in there (2-step
# verification too). The report (saved to -Out) has: signed in or not, the session's cookie NAMES
# (never values), the WebView version and user agent, whether Google answered
# `disallowed_useragent`, and the hosts the navigation allowlist blocked. The session is dropped,
# never stored, and the WebView profile is wiped afterwards unless -Keep.
# If the emulator is already running without a window (automated tests use it headless), the script
# stops; -Restart stops it and starts it again with a window.
param(
    [string]$Apk = "",
    [ValidateSet('30', '37')]
    [string]$Api = '37',
    [int]$TimeoutSec = 600,
    [switch]$Keep,
    [switch]$Restart,
    [string]$Out = "build/login-spike",
    [string]$LockRoot = "C:\wt\emu-locks"
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'AndroidEmulatorCommon.ps1')
$pkg = 'com.unsignedhub.unrecorded'
$serial = if ($Api -eq '30') { 'emulator-5570' } else { 'emulator-5572' }
$emulatorScript = Join-Path $PSScriptRoot 'emulator.ps1'

if (-not $Apk) { throw "-Apk <debug apk> is required (the debug build carries the LoginSpike instrumentation)" }
$running = @(Get-YtmRunningEmulators) -contains $serial
if ($running -and -not $Restart) {
    Write-Host "$serial is already running. If you can't see its window (automated runs start it headless),"
    Write-Host "rerun with -Restart: the script stops it and starts it again with a window."
    $answer = Read-Host "Is its window on screen? (y/N)"
    if ($answer -notmatch '^[yY]') { exit 2 }
}
elseif ($running) {
    & $emulatorScript stop -Serial $serial
    $running = $false
}
if (-not $running) {
    & $emulatorScript start -Api $Api -Window -Gpu host -Snapshot
}
Assert-YtmEmulatorDevice $serial

New-Item -ItemType Directory -Force $Out | Out-Null
$out = (Resolve-Path $Out).Path
New-Item -ItemType Directory -Force $LockRoot | Out-Null
$lock = Join-Path $LockRoot $serial
while ($true) {
    try { New-Item -ItemType Directory -Path $lock -ErrorAction Stop | Out-Null; break } catch { }
    Write-Host "$serial is locked by an automated run; retrying in 30 s"
    Start-Sleep -Seconds 30
}
try {
    Invoke-YtmAdb $serial @('install', '-r', '-t', $Apk) | Out-Null
    Get-YtmAdbOutput $serial @('shell', 'am', 'force-stop', $pkg) | Out-Null
    Write-Host ""
    Write-Host "Sign in on the emulator's window now (you have $TimeoutSec s). Cancel closes the screen."
    $instrument = @('shell', 'am', 'instrument', '-w', '-e', 'timeoutSec', "$TimeoutSec")
    if ($Keep) { $instrument += @('-e', 'keep', '1') }
    $report = Get-YtmAdbOutput $serial ($instrument + @("$pkg/.selftest.LoginSpike"))
    $utf8 = New-Object Text.UTF8Encoding $false
    [IO.File]::WriteAllText((Join-Path $out 'spike-report.txt'), (($report -join "`n") + "`n"), $utf8)
    $report | ForEach-Object { Write-Host $_ }
    Write-Host ""
    Write-Host "Report saved to $(Join-Path $out 'spike-report.txt') (no cookie values in it)."
}
finally {
    Remove-Item -Recurse -Force $lock -ErrorAction SilentlyContinue
}
