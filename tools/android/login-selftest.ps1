# The sign-in and fallback-player self-test on an emulator (ROADMAP 14.4.1, 14.4.3, 14.4.4; ADR-0348):
#   1. takes the shared emulator lock (C:\wt\emu-locks\<serial>, or -LockRoot), waiting while
#      someone else holds it;
#   2. installs the debug APK (it carries the fake pages and the WebSelfTest instrumentation);
#   3. runs `am instrument -w .../.selftest.WebSelfTest` and saves its report and logcat;
#   4. fails if the report has a FAIL line or no "RESULT ok", or if the made-up session value shows
#      up in logcat (a secret in the log);
#   5. always releases the lock.
# The fake sign-in page, the fake music.youtube.com and the cookies.txt come from the APK's own
# assets through a test-only responder; every other request is refused and a dead proxy catches
# anything that slips through. Nothing loads Google and nothing leaves the machine.
# Only emulators (AndroidEmulatorCommon.ps1); adb always gets -s.
#   tools\android\login-selftest.ps1 -Serial emulator-5572 -Apk <debug apk> [-Out build\selftest-login]
param(
    [string]$Serial = "",
    [string]$Apk = "",
    [string]$Out = "build/selftest-login",
    [string]$LockRoot = "C:\wt\emu-locks",
    [int]$LockWaitMin = 30
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'AndroidEmulatorCommon.ps1')
$serial = Resolve-YtmEmulatorSerial $Serial
Assert-YtmEmulatorDevice $serial
$pkg = 'com.unsignedhub.unrecorded'
New-Item -ItemType Directory -Force $Out | Out-Null
$out = (Resolve-Path $Out).Path
$utf8 = New-Object Text.UTF8Encoding $false

# 1. The lock: New-Item without -Force fails when the folder exists = another run holds the emulator.
New-Item -ItemType Directory -Force $LockRoot | Out-Null
$lock = Join-Path $LockRoot $serial
$deadline = (Get-Date).AddMinutes($LockWaitMin)
while ($true) {
    try { New-Item -ItemType Directory -Path $lock -ErrorAction Stop | Out-Null; break } catch { }
    if ((Get-Date) -gt $deadline) { throw "$serial is still locked ($lock) after $LockWaitMin min" }
    Write-Host "$serial is locked by another run; retrying in 30 s"
    Start-Sleep -Seconds 30
}

$report = @()
try {
    # 2. The APK.
    if ($Apk) { Invoke-YtmAdb $serial @('install', '-r', '-t', $Apk) | Out-Null; Write-Host "installed $Apk" }
    Get-YtmAdbOutput $serial @('shell', 'am', 'force-stop', $pkg) | Out-Null

    # 3. The self-test.
    Invoke-YtmAdb $serial @('logcat', '-c') | Out-Null
    $report = Get-YtmAdbOutput $serial @('shell', 'am', 'instrument', '-w', "$pkg/.selftest.WebSelfTest")
    [IO.File]::WriteAllText((Join-Path $out 'selftest-report.txt'), (($report -join "`n") + "`n"), $utf8)
    $log = Get-YtmAdbOutput $serial @('logcat', '-d')
    [IO.File]::WriteAllText((Join-Path $out 'selftest-logcat.txt'), (($log -join "`n") + "`n"), $utf8)
    $report | ForEach-Object { Write-Host $_ }
}
finally {
    # 5. Release the lock.
    Remove-Item -Recurse -Force $lock -ErrorAction SilentlyContinue
}

# 4. The verdict: the report's own lines (a crash prints neither), and no secret in the log.
$text = $report -join "`n"
$logText = [IO.File]::ReadAllText((Join-Path $out 'selftest-logcat.txt'))
if ($logText -match 'selftest-fake-') {
    Write-Host 'self-test FAILED: a made-up session value reached logcat'; exit 1
}
if ($text -notmatch '(?m)^RESULT ok\s*$' -or $text -match '(?m)^FAIL ' -or $text -match 'Process crashed') {
    Write-Host 'self-test FAILED'; exit 1
}
Write-Host 'self-test passed'
