# Downloads and offline mode on an emulator (ROADMAP 14.7.2, 14.7.3; ADR-0354, ADR-0355, ADR-0358),
# against a debug APK. The download fixtures (-a <pkg>.action.DEBUG_DOWNLOADS) stand in for YouTube:
# a slow local source that is as online as the device. Nothing reaches the network.
#   1. a queued download runs in a user-initiated data transfer job (API 34+) or the dataSync
#      foreground service (API 30-33), with a progress notification that has Cancel;
#   2. airplane mode in the middle: the transfer stops, and continues after it from the bytes on
#      disk, not from zero;
#   3. Wi-Fi only: on a metered network the queue waits; once it is unmetered it goes on;
#   4. the process is killed in the middle: the next start continues where the file ends;
#   5. Cancel in the notification ends the job or service and drops what wasn't finished;
#   6. downloaded tracks are in no_backup/cache/audio, and no partial files are left;
#   7. airplane mode: the banner, Downloads first in Library, and a tap plays a downloaded track.
# Every emulator setting it changes is put back at the end. Report, screenshots and logcat go to -Out.
#   tools\android\downloads-check.ps1 -Serial emulator-5572 [-Apk <debug apk>] -Out D:\<build>\downloads
param(
    [string]$Serial = "",
    [string]$Apk = "",
    [Parameter(Mandatory = $true)][string]$Out
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'AndroidEmulatorCommon.ps1')
$serial = Resolve-YtmEmulatorSerial $Serial
if ($serial -notmatch '^emulator-\d{4}$') { throw "Refusing '$serial': this check clears the app's data and runs on an emulator only." }
Assert-YtmEmulatorDevice $serial
$pkg = 'com.unsignedhub.unrecorded'
$Out = (New-Item -ItemType Directory -Force $Out).FullName
function Shell([string]$command) { [string](Get-YtmAdbOutput $serial @('shell', $command)) }
$sdk = [int](Shell 'getprop ro.build.version.sdk')
$report = Join-Path $Out "downloads-api$sdk.txt"
Remove-Item $report -ErrorAction SilentlyContinue
$script:failures = 0
function Note([string]$text) { $line = "[{0:HH:mm:ss}] $text" -f (Get-Date); Write-Host $line; Add-Content -Path $report -Value $line }
function Check([string]$name, [bool]$pass) {
    if (-not $pass) { $script:failures++ }
    Note ("{0} {1}" -f $(if ($pass) { 'PASS' } else { 'FAIL' }), $name)
}
function WaitFor([scriptblock]$probe, [int]$seconds = 10) {
    $until = (Get-Date).AddSeconds($seconds)
    do { if (& $probe) { return $true }; Start-Sleep -Milliseconds 400 } while ((Get-Date) -lt $until)
    return $false
}
function Log { Shell "logcat -d -v brief -s 'ytm.fixtures:*' 'ytm.download:*' 'ytm.host:*'" }
function ClearLog { Shell 'logcat -c' | Out-Null }
<# Byte offsets the fixture source was read at since the last ClearLog, for one track. #>
function Offsets([string]$id) { @([regex]::Matches((Log), "download source $id read \d+ at (\d+)") | ForEach-Object { [long]$_.Groups[1].Value }) }
function Shot([string]$name) {
    Shell 'screencap -p /data/local/tmp/ytm-downloads.png' | Out-Null
    Get-YtmAdbOutput $serial @('pull', '/data/local/tmp/ytm-downloads.png', (Join-Path $Out "api$sdk-$name.png")) | Out-Null
    Shell 'rm -f /data/local/tmp/ytm-downloads.png' | Out-Null
}
<# The download notification's block, or ''. #>
function Notification {
    $text = Shell 'dumpsys notification --noredact'
    $list = ($text -split 'Notification List:')[1]
    foreach ($block in (($list -split 'NotificationRecord\(') | Select-Object -Skip 1)) {
        if ($block -match "pkg=$pkg" -and $block -match 'id=41\b') { return $block }
    }
    return ''
}
function JobState { Shell "cmd jobscheduler get-job-state $pkg 4101" }
function Files { Shell "run-as $pkg ls no_backup/cache/audio" }
function WifiUp { (Shell 'cmd wifi status') -match 'Wifi is connected to' }
<# Airplane mode off (and the emulator's Wi-Fi joined: it can take its time, and Wi-Fi only waits for it) or on. #>
function Online([bool]$on) {
    Shell "cmd connectivity airplane-mode $(if ($on) { 'disable' } else { 'enable' })" | Out-Null
    if (-not $on) { return }
    Shell 'svc wifi enable' | Out-Null
    if (WaitFor { WifiUp } 12) { return }
    Shell 'cmd wifi connect-network AndroidWifi open' | Out-Null
    if (-not (WaitFor { WifiUp } 40)) { throw 'the emulator did not join its Wi-Fi network' }
}
<# The first offset read since the last ClearLog, or -1. #>
function FirstOffset([string]$id) { $all = Offsets $id; if ($all.Count) { $all[0] } else { -1 } }
function Start-Fixtures([string]$extras = '') { Shell "am start -n $pkg/.MainActivity -a $pkg.action.DEBUG_DOWNLOADS $extras" | Out-Null }
function Kill-App {
    foreach ($p in ((Shell "pidof $pkg") -split '\s+' | Where-Object { $_ })) { Shell "run-as $pkg kill -9 $p" | Out-Null }
}
<# Centre of the first node on screen whose text or description matches, or $null. #>
function Node([string]$pattern) {
    $xml = Shell 'uiautomator dump /data/local/tmp/ytm-ui.xml >/dev/null 2>&1; cat /data/local/tmp/ytm-ui.xml; rm -f /data/local/tmp/ytm-ui.xml'
    foreach ($m in [regex]::Matches($xml, '<node [^>]*>')) {
        $n = $m.Value
        if (($n -match " text=`"$pattern" -or $n -match " content-desc=`"$pattern") -and $n -match 'bounds="\[(-?\d+),(-?\d+)\]\[(-?\d+),(-?\d+)\]"') {
            $box = 1..4 | ForEach-Object { [int]$matches[$_] }
            return [pscustomobject]@{ X = [int](($box[0] + $box[2]) / 2); Y = [int](($box[1] + $box[3]) / 2); Left = $box[0]; Top = $box[1]; Xml = $n }
        }
    }
    return $null
}
function Tap([string]$pattern, [int]$seconds = 20) {
    $script:hit = $null
    if (-not (WaitFor { $script:hit = Node $pattern; $null -ne $script:hit } $seconds)) { return $false }
    Shell "input tap $($script:hit.X) $($script:hit.Y)" | Out-Null
    return $true
}
<# Another run may have replaced the app: the one installed must be the one under test. #>
function Assert-Apk {
    if (-not $Apk) { return }
    $there = ((Shell "md5sum `$(pm path $pkg | cut -d: -f2)") -split '\s+')[0]
    if ($there -ne (Get-FileHash $Apk -Algorithm MD5).Hash) { throw 'the app on the emulator is not the APK under test (did another run install its own?)' }
}
function SessionPlaying {
    $text = Shell 'dumpsys media_session'
    $at = $text.IndexOf("package=$pkg")
    return $at -ge 0 -and $text.Substring($at, [Math]::Min(3000, $text.Length - $at)) -match 'state=PlaybackState \{state=(?:PLAYING\()?3'
}

if ($Apk) { Invoke-YtmAdb $serial @('install', '-r', '-t', '-g', $Apk) | Out-Null; Note "installed $Apk" }
$ssid = $null
$toneWait = 240 # the device encodes each track on first use: up to a minute and more on a busy PC
try {
    Online $true
    Shell "pm clear $pkg" | Out-Null
    if ($sdk -ge 33) { Shell "pm grant $pkg android.permission.POST_NOTIFICATIONS" | Out-Null }
    Shell 'input keyevent KEYCODE_WAKEUP; wm dismiss-keyguard' | Out-Null
    ClearLog
    Note "serial=$serial sdk=$sdk"

    Assert-Apk
    # 1. The transfer runs where the system allows it.
    Start-Fixtures
    $fixtures = WaitFor { (Log) -match 'fixture mode: downloads' } 40
    Check 'the app starts with the download fixtures' $fixtures
    # Without them (an APK of another branch, a release build) the app would talk to YouTube: stop here.
    if (-not $fixtures) { Shell "am force-stop $pkg" | Out-Null; throw 'the installed app has no download fixtures' }
    Check 'the first run can be skipped' (Tap 'Skip' 30)
    Start-Fixtures '--ez queue true'
    Check 'the download reads its source' (WaitFor { (Offsets 'ytmDownlod1').Count -ge 1 } $toneWait)
    if ($sdk -ge 34) {
        $jobs = Shell "dumpsys jobscheduler $pkg"
        Set-Content (Join-Path $Out "api$sdk-jobs.txt") $jobs -Encoding utf8
        Check 'it is a running user-initiated job' ((JobState) -match 'active' -and $jobs -match '(?i)user.?initiated')
    } else {
        $service = Shell "dumpsys activity services $pkg/.DownloadService"
        Set-Content (Join-Path $Out "api$sdk-service.txt") $service -Encoding utf8
        Check 'the dataSync service is in the foreground' ($service -match 'isForeground=true')
    }
    Check 'a progress notification with Cancel' (WaitFor { $n = Notification; $n -match 'Downloading 1 of 3' -and $n -match '"Cancel"' } 10)
    Set-Content (Join-Path $Out "api$sdk-notification.txt") (Notification) -Encoding utf8
    Check 'its text is the track' ((Notification) -match 'Download tone A')

    # 2. The connection goes away past the first sealed record (256 KB) and comes back.
    Check 'more than 256 KB arrived' (WaitFor { (Offsets 'ytmDownlod1' | Measure-Object -Maximum).Maximum -ge 400000 } 30)
    Online $false
    Start-Sleep 2
    Check 'airplane mode: nothing is read any more' (WaitFor { ClearLog; Start-Sleep 3; (Offsets 'ytmDownlod1').Count -eq 0 } 10)
    Online $true
    Check 'back online: it goes on by itself' (WaitFor { (Offsets 'ytmDownlod1').Count -ge 1 } 60)
    $resumed = FirstOffset 'ytmDownlod1'
    Check "it continues from the bytes on disk (offset $resumed)" ($resumed -ge 262144)
    Check 'the first track is done' (WaitFor { (Offsets 'ytmDownlod2').Count -ge 1 } $toneWait)

    # 3. Wi-Fi only on a metered network.
    $ssid = ([regex]::Match((Shell 'cmd netpolicy list wifi-networks'), '(?m)^(.+?);(true|false|none)')).Groups[1].Value
    if ($ssid) {
        Shell "cmd netpolicy set metered-network '$ssid' true" | Out-Null
        Start-Sleep 5
        ClearLog
        Start-Sleep 3
        Check "metered Wi-Fi ($ssid): the queue waits" ((Offsets 'ytmDownlod2').Count -eq 0)
        Shell "cmd netpolicy set metered-network '$ssid' false" | Out-Null
        Check 'unmetered again: it goes on' (WaitFor { (Offsets 'ytmDownlod2').Count -ge 1 } 60)
    } else { Check 'the emulator has a Wi-Fi network to make metered' $false }

    # 4. The process dies with a partial file on disk.
    Check 'the second track has more than 256 KB' (WaitFor { (Offsets 'ytmDownlod2' | Measure-Object -Maximum).Maximum -ge 400000 } 40)
    Kill-App
    Start-Sleep 1
    ClearLog
    Start-Fixtures
    Check 'after a kill the queue goes on' (WaitFor { (Offsets 'ytmDownlod2').Count -ge 1 } 60)
    $resumed = FirstOffset 'ytmDownlod2'
    Check "from the bytes on disk (offset $resumed)" ($resumed -ge 262144)

    # 5. Cancel in the notification (with the shade open, as a user does it). The third track is slow on purpose.
    Check 'the third track has started' (WaitFor { (Offsets 'ytmDownlod3').Count -ge 1 } $toneWait)
    Shell 'cmd statusbar expand-notifications' | Out-Null
    Start-Sleep 2
    Shot 'shade'
    $tapped = Tap 'Cancel' 4
    if (-not $tapped) { # collapsed: open the notification first
        Tap 'Expand' 4 | Out-Null
        $tapped = Tap 'Cancel' 12
    }
    Check 'Cancel can be tapped in the shade' $tapped
    Check 'the cancel reaches the app' (WaitFor { (Log) -match 'cancelled from the notification' } 10)
    Shell 'cmd statusbar collapse' | Out-Null
    if ($sdk -ge 34) { Check 'the job is gone' (WaitFor { (JobState) -notmatch 'active|pending' } 15) }
    else { Check 'the service is gone' (WaitFor { (Shell "dumpsys activity services $pkg/.DownloadService") -notmatch 'isForeground=true' } 15) }
    Check 'the notification is gone' (WaitFor { (Notification) -eq '' } 10)

    # 6. The files.
    $files = Files
    Note "files: $($files -replace '\s+', ' ')"
    Check 'two finished tracks in no_backup/cache/audio' (@([regex]::Matches($files, '\.ytmc')).Count -eq 2)
    Check 'no partial file is left' ($files -notmatch '\.part')

    # 7. Airplane mode: browse and play (a new process, so nothing is left in memory).
    Assert-Apk
    Shell "am force-stop $pkg" | Out-Null
    Online $false
    ClearLog
    Start-Fixtures
    Check 'offline: the banner' (WaitFor { $null -ne (Node "[^`"]*offline") } 40)
    Check 'Library opens' (Tap 'Library' 15)
    Check 'the downloaded songs are on screen without another tap' (WaitFor { $null -ne (Node '[^"]*Download tone A') } 15)
    $downloads = Node 'Downloads'
    $playlists = Node 'Playlists'
    Check 'Downloads is the first section' ($null -ne $downloads -and ($null -eq $playlists -or $downloads.Left -lt $playlists.Left))
    Shot 'offline-library'
    Check 'a downloaded song can be tapped' (Tap '[^"]*Download tone A' 5)
    Check 'it plays without a connection' (WaitFor { SessionPlaying } 20)
    Start-Sleep 4 # the mini player slides in
    Check 'and still plays a few seconds later' (SessionPlaying)
    Check 'the mini player shows it' ($null -ne (Node 'Now playing: Download tone A \(330 Hz\) by Unrecorded test'))
    Shot 'offline-playing'
    Online $true
    Check 'back online: the banner goes' (WaitFor { $null -eq (Node "[^`"]*offline") -and $null -ne (Node 'Library') } 40)
} finally {
    Online $true
    if ($ssid) { Shell "cmd netpolicy set metered-network '$ssid' false" | Out-Null }
    Shell 'cmd statusbar collapse' | Out-Null
    Set-Content (Join-Path $Out "api$sdk-logcat.txt") (((Shell 'logcat -d -v time') -split "`r?`n" | Where-Object { $_ -notmatch ' I/adbd|Unsupported image format' }) -join "`n") -Encoding utf8
    Shell "am force-stop $pkg" | Out-Null
}
Note "$script:failures failure(s); report $report"
if ($script:failures) { exit 1 }
