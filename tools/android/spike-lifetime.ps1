# The 14.2.0 lifetime spike (ADR-0253, ADR-0292), run on an emulator against an installed debug APK:
#   1. launch MainActivity (Qt main() run 1) and start the test tone in PlaybackService;
#   2. destroy MainActivity (its task removed, as by a swipe in Recents) while the tone plays: is the process,
#      EngineHost and the tone still alive?
#   3. launch MainActivity again: does Qt's main() run a second time in the same process?
#   4. stop playback, kill the cached process, then press MEDIA_PLAY: does the media button bring the
#      process, EngineHost and the tone back with no activity?
# -KeepProcess turns on the spike switch (files/spike-keep-process, Spike.kt) before the run.
# Only emulators (AndroidEmulatorCommon.ps1); adb always gets -s. Writes logcat and screenshots to -Out.
#   tools\android\spike-lifetime.ps1 -Serial emulator-5570 -Apk <apk> [-KeepProcess] [-Out build\spike]
param(
    [string]$Serial = "",
    [string]$Apk = "",
    [switch]$KeepProcess,
    [string]$Out = "build/spike"
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'AndroidEmulatorCommon.ps1')
$serial = Resolve-YtmEmulatorSerial $Serial
Assert-YtmEmulatorDevice $serial
$pkg = 'com.unsignedhub.unrecorded'
New-Item -ItemType Directory -Force $Out | Out-Null
$mode = if ($KeepProcess) { 'keep' } else { 'stock' }

function Shell([string[]]$a) { Get-YtmAdbOutput $serial (@('shell') + $a) }
function ProcId { Shell @('pidof', $pkg) }
function Note([string]$text) { $line = "[{0:HH:mm:ss}] $text" -f (Get-Date); Write-Host $line; Add-Content -Path (Join-Path $Out "spike-$mode.txt") -Value $line }
function Shot([string]$name) {
    $file = Join-Path $Out "$mode-$name.png"
    $previous = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try { cmd /c "`"$YtmAdb`" -s $serial exec-out screencap -p > `"$file`"" } finally { $ErrorActionPreference = $previous }
}
function Service { (Shell @('dumpsys', 'activity', 'services', "$pkg/.PlaybackService")) -match 'ServiceRecord' }

Remove-Item (Join-Path $Out "spike-$mode.txt") -ErrorAction SilentlyContinue
if ($Apk) { Invoke-YtmAdb $serial @('install', '-r', '-t', $Apk) | Out-Null; Note "installed $Apk" }
Shell @('am', 'force-stop', $pkg) | Out-Null
if ($KeepProcess) { Shell @('run-as', $pkg, 'touch', 'files/spike-keep-process') | Out-Null }
else { Shell @('run-as', $pkg, 'rm', '-f', 'files/spike-keep-process') | Out-Null }
Invoke-YtmAdb $serial @('logcat', '-c') | Out-Null
Note "mode=$mode serial=$serial sdk=$(Shell @('getprop','ro.build.version.sdk'))"

# 1. Launch and play.
Shell @('am', 'start', '-W', '-n', "$pkg/.MainActivity") | Out-Null
Start-Sleep 5
$pid1 = ProcId; Note "1 launched: pid=$pid1"
Shot '1-launched'
Shell @('am', 'start', '-n', "$pkg/.MainActivity", '-a', "$pkg.action.SPIKE_PLAY") | Out-Null
Start-Sleep 3
Note "1 playing: service=$([bool](Service))"

# 2. Destroy the activity while playing: remove its task, as a swipe in Recents does (the activity is
#    finished and destroyed; the service gets onTaskRemoved).
$stacks = Shell @('am', 'stack', 'list')
$stackId = $null; $current = $null
foreach ($line in ($stacks -split "`n")) {
    if ($line -match '^Stack id=(\d+)') { $current = $matches[1] }
    elseif ($line -match "taskId=\d+: $([regex]::Escape($pkg))/") { $stackId = $current }
}
Note "2 removing stack $stackId"
Shell @('am', 'stack', 'remove', $stackId) | Out-Null
Start-Sleep 6
$pid2 = ProcId; Note "2 activity destroyed: pid=$pid2 (was $pid1) service=$([bool](Service))"

# 3. Relaunch: second main() in the same process? (No -W: a restart hand-off never reports done.)
Shell @('am', 'start', '-n', "$pkg/.MainActivity") | Out-Null
Start-Sleep 10
$pid3 = ProcId; Note "3 relaunched: pid=$pid3 (was $pid2)"
Shot '3-relaunched'

# 4. Stop (from the background too: the media key goes to the session), kill the cached process,
#    then a media button from cold.
Shell @('input', 'keyevent', 'KEYCODE_MEDIA_STOP') | Out-Null
Start-Sleep 2
Shell @('input', 'keyevent', 'KEYCODE_HOME') | Out-Null
Start-Sleep 2
Shell @('input', 'keyevent', 'KEYCODE_MEDIA_STOP') | Out-Null
Start-Sleep 3
Shell @('am', 'kill', $pkg) | Out-Null
Start-Sleep 2
$pid4 = ProcId; Note "4 after stop + am kill: pid='$pid4' (empty = no process)"
Shell @('input', 'keyevent', 'KEYCODE_MEDIA_PLAY') | Out-Null
Start-Sleep 5
$pid5 = ProcId; Note "4 media button from cold: pid=$pid5 service=$([bool](Service))"
Shell @('input', 'keyevent', 'KEYCODE_MEDIA_STOP') | Out-Null
Start-Sleep 2

$log = Join-Path $Out "logcat-$mode.txt"
Get-YtmAdbOutput $serial @('logcat', '-d', '-v', 'time', '-s', 'ytm.host', 'ytm.jni', 'ytm.app', 'ytm.main', 'ytm.spike',
    'ytm.playback', 'ytm.mediabutton', 'ytm.restart', 'ActivityManager', 'AndroidRuntime', 'DEBUG', 'libc', 'Qt', 'qt.qpa', 'QtCore') | Set-Content -Encoding ascii $log
Note "logcat: $log"