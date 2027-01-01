# The 14.3 media-session checks on an emulator (ROADMAP 14.3.1-14.3.5; ADR-0330..0336), against an
# installed debug APK, with the offline fixture tracks only (ADR-0334: nothing reaches YouTube):
#   1. play from a foreground action: the session, the notification, audio focus, the locks;
#   2. backgrounded right after Play (Android 17 rule): the AAudio stream opens only after the
#      service is in the foreground;
#   3. media buttons through the system's session dispatch (key events on API 30, see Key) and as key events;
#   4. a test MediaController (selftest.SessionProbe): play, pause, seek, next, previous, Like;
#   5. audio focus taken by "another app" (selftest.FocusProbe in its own process): duck, transient
#      loss with resume, permanent loss;
#   6. becoming noisy (headphones unplugged), sent as the system sends it (adb root, then unroot);
#   7. screen off (KEYCODE_SLEEP) and Doze (deviceidle force-idle) while playing; locks while
#      playing and while paused (dumpsys power, dumpsys wifi);
#   8. the process killed while paused (as the low-memory killer would), then a media button:
#      the system restarts the service and the cued song resumes;
#   9. with -FgsTimeout: paused for 10 min 30 s, the service has left the foreground.
# Only emulators (AndroidEmulatorCommon.ps1); adb always gets -s. Writes a report, the dumpsys
# output and logcat to -Out (a folder outside the source tree).
#   tools\android\playback-check.ps1 -Serial emulator-5572 [-Apk <debug apk>] -Out D:\<build>\playback [-FgsTimeout]
param(
    [string]$Serial = "",
    [string]$Apk = "",
    [Parameter(Mandatory = $true)][string]$Out,
    [switch]$FgsTimeout
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'AndroidEmulatorCommon.ps1')
$serial = Resolve-YtmEmulatorSerial $Serial
Assert-YtmEmulatorDevice $serial
$pkg = 'com.unsignedhub.unrecorded'
New-Item -ItemType Directory -Force $Out | Out-Null
$sdk = ([string](Get-YtmAdbOutput $serial @('shell', 'getprop', 'ro.build.version.sdk'))).Trim()
$report = Join-Path $Out "playback-api$sdk.txt"
Remove-Item $report -ErrorAction SilentlyContinue
$script:failures = 0

function Shell([string[]]$a) { [string](Get-YtmAdbOutput $serial (@('shell') + $a) | Out-String) }
function Note([string]$text) { $line = "[{0:HH:mm:ss}] $text" -f (Get-Date); Write-Host $line; Add-Content -Path $report -Value $line }
function Check([string]$name, [bool]$pass) {
    if (-not $pass) { $script:failures++ }
    Note ("{0} {1}" -f $(if ($pass) { 'PASS' } else { 'FAIL' }), $name)
}
function Save([string]$name, [string]$text) { Set-Content -Path (Join-Path $Out "api$sdk-$name.txt") -Value $text -Encoding utf8 }

<# Our session's block of `dumpsys media_session`. #>
function Session {
    $text = Shell @('dumpsys', 'media_session')
    $start = $text.IndexOf("package=$pkg")
    if ($start -lt 0) { return '' }
    $block = $text.Substring([Math]::Max(0, $start - 200))
    $end = $block.IndexOf('package=', 260)
    if ($end -gt 0) { $block = $block.Substring(0, $end) }
    return $block
}
<# PlaybackState of our session ("state=3", or "state=PLAYING(3)" on API 37): 3 playing, 2 paused, 6 buffering, 1 stopped, 0 none. #>
function SessionState { if ((Session) -match 'state=PlaybackState \{state=(?:\w+\()?(\d+)') { [int]$matches[1] } else { -1 } }
function SessionTitle { if ((Session) -match 'description=([^,]*),') { $matches[1].Trim() } else { '' } }
<# True once $probe returns true, polling for up to $seconds (system services apply some changes late). #>
function WaitFor([scriptblock]$probe, [int]$seconds = 5) {
    for ($i = 0; $i -lt $seconds * 2; $i++) { if (& $probe) { return $true }; Start-Sleep -Milliseconds 500 }
    return $false
}
<# The song title once it differs from $old (or $want, when given), polling up to 10 s. #>
function WaitTitle([string]$old, [string]$want = '') {
    for ($i = 0; $i -lt 20; $i++) {
        $t = SessionTitle
        if (($want -and $t -eq $want) -or (-not $want -and $t -ne $old -and $t)) { return $t }
        Start-Sleep -Milliseconds 500
    }
    return SessionTitle
}
function WaitState([int]$want, [int]$seconds = 10) {
    for ($i = 0; $i -lt $seconds * 2; $i++) { if ((SessionState) -eq $want) { return $true }; Start-Sleep -Milliseconds 500 }
    return $false
}
function Foreground { (Shell @('dumpsys', 'activity', 'services', "$pkg/.PlaybackService")) -match 'isForeground=true' }
<# Our wake lock in the current "Wake Locks" list (not the acquire/release history below it). #>
function WakeLock {
    $text = Shell @('dumpsys', 'power')
    if ($text -match '(?s)Wake Locks: size=\d+(.*?)\r?\n\s*\r?\n') { return $matches[1] -match 'unrecorded:playback' }
    return $false
}
<# Our Wi-Fi lock among the held ones (API 34+ turns the high-perf lock into a low-latency one). #>
function WifiLock { (Shell @('dumpsys', 'wifi')) -match 'WifiLock\{unrecorded:playback' }
<# AudioFocus (not selftest.FocusProbe, same package) is in the focus stack. #>
function FocusOwner { (Shell @('dumpsys', 'audio')) -match 'client: \S*com\.unsignedhub\.unrecorded\.AudioFocus' }
function Log([string[]]$tags) { [string](Get-YtmAdbOutput $serial (@('logcat', '-d', '-v', 'time', '-s') + $tags) | Out-String) }
<#
  A media key through the system's media session dispatch, as Bluetooth/AVRCP sends it. On API 30
  `cmd media_session dispatch` arrives with no caller package, and Media3 1.11.2's API 28-30 session
  code throws on that (IllegalArgumentException "packageName should be nonempty", the app crashes),
  so there the same key goes in as a key event, which the system dispatches as "android" (what
  Bluetooth and headsets go through too).
#>
function Key([string]$name) {
    if ([int]$sdk -ge 31) { Shell @('cmd', 'media_session', 'dispatch', $name) | Out-Null; return }
    $code = @{ play = 'KEYCODE_MEDIA_PLAY'; pause = 'KEYCODE_MEDIA_PAUSE'; next = 'KEYCODE_MEDIA_NEXT'; previous = 'KEYCODE_MEDIA_PREVIOUS'; stop = 'KEYCODE_MEDIA_STOP' }[$name]
    Shell @('input', 'keyevent', $code) | Out-Null
}
<# The becoming-noisy broadcast (headphones unplugged); protected, so sent as root. True if it paused. #>
function Noisy {
    Invoke-YtmAdb $serial @('root') | Out-Null
    Invoke-YtmAdb $serial @('wait-for-device') | Out-Null
    Start-Sleep 2
    try {
        Shell @('am', 'broadcast', '-a', 'android.media.AUDIO_BECOMING_NOISY') | Out-Null
        return WaitState 2
    } finally {
        Invoke-YtmAdb $serial @('unroot') | Out-Null
        Invoke-YtmAdb $serial @('wait-for-device') | Out-Null
        Start-Sleep 2
    }
}
function FixturePlay {
    Shell @('am', 'start', '-n', "$pkg/.MainActivity", '-a', "$pkg.action.DEBUG_FIXTURES") | Out-Null
    return WaitState 3 30
}

if ($Apk) { Invoke-YtmAdb $serial @('install', '-r', '-t', '-g', $Apk) | Out-Null; Note "installed $Apk" }
Shell @('am', 'force-stop', $pkg) | Out-Null
if ([int]$sdk -ge 33) { Shell @('pm', 'grant', $pkg, 'android.permission.POST_NOTIFICATIONS') | Out-Null }
Shell @('input', 'keyevent', 'KEYCODE_WAKEUP') | Out-Null
Shell @('wm', 'dismiss-keyguard') | Out-Null
Invoke-YtmAdb $serial @('logcat', '-c') | Out-Null
Note "serial=$serial sdk=$sdk"

# 1. Play from a foreground action. The first start carries DEBUG_FIXTURES: since the UI creates
# the engine at once (ADR-0326), fixture mode has to be on before that (ADR-0334).
Check 'fixture playback starts (session PLAYING)' (FixturePlay)
$first = SessionTitle
Check "the session shows the fixture title ($first)" ($first -like 'Fixture tone*')
Check 'the service is in the foreground' (Foreground)
$notification = Shell @('dumpsys', 'notification', '--noredact')
Save 'notification' $notification
Check 'the media notification is posted with the title' ($notification -match "pkg=$pkg" -and $notification -match 'Fixture tone')
Save 'media_session' (Shell @('dumpsys', 'media_session'))
$audio = Shell @('dumpsys', 'audio')
Save 'audio-playing' $audio
Check 'we hold audio focus' ($audio -match 'client: \S*com\.unsignedhub\.unrecorded\.AudioFocus')
Check 'the wake lock is held while playing' (WakeLock)
Check 'the Wi-Fi lock is held while playing' (WifiLock)
$log = Log @('ytm.host')
$gateOpen = $log.IndexOf('output gate open')
Check 'the output gate opened (service in the foreground)' ($gateOpen -ge 0)

# 2. Backgrounded right after Play.
Key 'pause'
Check 'paused' (WaitState 2)
Start-Sleep 2
Invoke-YtmAdb $serial @('logcat', '-c') | Out-Null
Shell @('am', 'start', '-n', "$pkg/.MainActivity", '-a', "$pkg.action.DEBUG_PLAY") | Out-Null
Shell @('input', 'keyevent', 'KEYCODE_HOME') | Out-Null
Check 'backgrounded right after Play: still playing' (WaitState 3 15)
Check 'backgrounded right after Play: the service is in the foreground' (Foreground)
$log = Log @('ytm.host', 'ytm.playback', 'ytm.player', 'AAudio', 'AAudioStream', 'ytm.focus')
Save 'logcat-background-play' $log
Note ("gate and stream lines:`n" + (($log -split "`n") | Where-Object { $_ -match 'gate|foreground|AAudio.*(open|start)' } | Select-Object -First 20 | Out-String))

# 3. Media buttons.
Key 'pause'
Check 'dispatch pause' (WaitState 2)
Start-Sleep 1
Check 'no wake lock while paused' (WaitFor { -not (WakeLock) })
Check 'no Wi-Fi lock while paused' (WaitFor { -not (WifiLock) } 10) # dumpsys wifi can lag the release by seconds
Key 'play'
Check 'dispatch play' (WaitState 3)
Check 'the wake lock is back while playing' (WaitFor { WakeLock })
$before = SessionTitle
Key 'next'
$after = WaitTitle $before
Check "dispatch next ($before -> $after)" ($after -ne $before -and $after -like 'Fixture tone*')
# Within 3 s of the start Previous goes to the previous song (later it restarts this one).
Key 'previous'
$back = WaitTitle $after $before
Check "dispatch previous ($after -> $back)" ($back -eq $before)
Shell @('input', 'keyevent', 'KEYCODE_MEDIA_PLAY_PAUSE') | Out-Null
Check 'key event PLAY_PAUSE pauses' (WaitState 2)
Shell @('input', 'keyevent', 'KEYCODE_MEDIA_PLAY_PAUSE') | Out-Null
Check 'key event PLAY_PAUSE plays' (WaitState 3)
Shell @('input', 'keyevent', 'KEYCODE_HEADSETHOOK') | Out-Null
Check 'headset hook pauses' (WaitState 2)
Shell @('input', 'keyevent', 'KEYCODE_MEDIA_PLAY') | Out-Null
Check 'key event PLAY plays' (WaitState 3)

# 4. The test MediaController. am instrument restarts the app's process; the probe's controller
#    brings the service back and the engine resumes the cued fixture.
$probe = Shell @('am', 'instrument', '-w', "$pkg/.selftest.SessionProbe")
Save 'session-probe' $probe
Note ("session probe:`n" + (($probe -split "`n") | Where-Object { $_ -match '^(PASS|FAIL|RESULT)' } | Out-String))
Check 'test MediaController (SessionProbe)' ($probe -match 'RESULT ok')
if ((SessionState) -ne 3) { Key 'play'; [void](WaitState 3 15) }

# 5. Audio focus taken by another client.
Invoke-YtmAdb $serial @('logcat', '-c') | Out-Null
Shell @('am', 'broadcast', '-n', "$pkg/.selftest.FocusProbe", '--es', 'take', 'duck') | Out-Null
Start-Sleep 2
$log = Log @('ytm.focus')
Check 'a ducking request: we duck (focus change -3) and keep playing' ($log -match 'focus change -3' -and (SessionState) -eq 3)
Save 'audio-ducked' (Shell @('dumpsys', 'audio'))
Shell @('am', 'broadcast', '-n', "$pkg/.selftest.FocusProbe", '--es', 'take', 'release') | Out-Null
Start-Sleep 2
Check 'focus back after the duck (focus change 1), still playing' ((Log @('ytm.focus')) -match 'focus change 1' -and (SessionState) -eq 3)
Shell @('am', 'broadcast', '-n', "$pkg/.selftest.FocusProbe", '--es', 'take', 'transient') | Out-Null
Check 'a transient loss pauses' (WaitState 2)
Shell @('am', 'broadcast', '-n', "$pkg/.selftest.FocusProbe", '--es', 'take', 'release') | Out-Null
Check 'and playback resumes when focus comes back' (WaitState 3)
Shell @('am', 'broadcast', '-n', "$pkg/.selftest.FocusProbe", '--es', 'take', 'gain') | Out-Null
Check 'a permanent loss pauses' (WaitState 2)
Start-Sleep 1
Check 'and we gave focus up' (-not (FocusOwner))
Shell @('am', 'broadcast', '-n', "$pkg/.selftest.FocusProbe", '--es', 'take', 'release') | Out-Null
Start-Sleep 2
Check 'no resume after a permanent loss' ((SessionState) -eq 2)
Save 'logcat-focus' (Log @('ytm.focus', 'ytm.focusprobe', 'ytm.playback'))
Key 'play'
Check 'play takes focus again' ((WaitState 3) -and (FocusOwner))

# 6. Becoming noisy, as the system sends it (a protected broadcast: root only).
Check 'becoming noisy pauses' (Noisy)
Key 'play'
[void](WaitState 3)

# 7. Screen off and Doze while playing.
Shell @('input', 'keyevent', 'KEYCODE_SLEEP') | Out-Null
Start-Sleep 30
Check 'screen off 30 s: still playing' (WaitState 3 5)
Check 'screen off: the wake lock is held' (WakeLock)
Check 'screen off: the Wi-Fi lock is held' (WifiLock)
Save 'power-screen-off' (Shell @('dumpsys', 'power'))
Shell @('dumpsys', 'deviceidle', 'force-idle') | Out-Null
Start-Sleep 30
Check 'Doze (force-idle) 30 s: still playing' (WaitState 3 5)
Save 'deviceidle' (Shell @('dumpsys', 'deviceidle'))
Shell @('dumpsys', 'deviceidle', 'unforce') | Out-Null
# API 30 does not pass injected media key events to sessions while the screen is off (and the
# dispatch command crashes Media3 there, see Key), so the pause comes from a headset unplug instead.
if ([int]$sdk -ge 31) { Key 'pause'; Check 'screen off: a media key pauses' (WaitState 2) }
else { Check 'screen off: becoming noisy pauses' (Noisy) }
Start-Sleep 2
Check 'screen off and paused: no wake lock' (-not (WakeLock))
Save 'power-paused' (Shell @('dumpsys', 'power'))
Shell @('input', 'keyevent', 'KEYCODE_WAKEUP') | Out-Null
Shell @('wm', 'dismiss-keyguard') | Out-Null

# 9 (optional, long). The foreground stop 10 min after pause.
if ($FgsTimeout) {
    Check 'paused: still in the foreground at first' (Foreground)
    Note 'waiting 10 min 30 s with playback paused...'
    Start-Sleep 630
    Check 'paused 10 min 30 s: the service left the foreground' (-not (Foreground))
    Save 'services-after-timeout' (Shell @('dumpsys', 'activity', 'services', $pkg))
}

# 8. Close, kill the process, then a media button from cold: playback resumption.
Key 'play'
[void](WaitState 3)
$cued = SessionTitle
Key 'pause'
[void](WaitState 2)
Shell @('input', 'keyevent', 'KEYCODE_HOME') | Out-Null
Start-Sleep 2
# The paused service keeps the process out of the cached state, so `am kill` leaves it. Kill it
# the way the low-memory killer would (debug app: run-as), which is the case resumption is for.
foreach ($p in ((Shell @('pidof', $pkg)).Trim() -split '\s+' | Where-Object { $_ })) {
    Shell @('run-as', $pkg, 'kill', '-9', $p) | Out-Null
}
Start-Sleep 3
$pidBefore = (Shell @('pidof', $pkg)).Trim()
Note "process before the cold media button: '$pidBefore' (empty = gone)"
Invoke-YtmAdb $serial @('logcat', '-c') | Out-Null
Key 'play'
Check 'a media button from cold resumes the cued song' (WaitState 3 30)
Check "the resumed song is the one that was cued ($cued -> $(SessionTitle))" ((SessionTitle) -eq $cued)
Save 'logcat-resumption' (Log @('ytm.host', 'ytm.playback', 'ytm.mediabutton', 'ytm.session', 'ActivityManager'))
Key 'pause'
[void](WaitState 2)

Save 'logcat-all' (Log @('ytm.host', 'ytm.jni', 'ytm.app', 'ytm.main', 'ytm.lifetime', 'ytm.playback', 'ytm.player', 'ytm.session',
    'ytm.focus', 'ytm.locks', 'ytm.fixtures', 'ytm.mediabutton', 'ytm.focusprobe', 'ytm.sessionprobe', 'AndroidRuntime', 'DEBUG', 'libc'))
Note "$script:failures failure(s); report $report"
if ($script:failures) { exit 1 }
