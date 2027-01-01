# ROADMAP 14.2.6 / 14.5.7: the phone UI's system integration, checked on an emulator (never a
# phone; TESTING.md "Phone UI on the emulator"). Airplane mode is on for the whole run, so the
# engine starts but nothing reaches the network. Every emulator setting the run changes is put
# back at the end, also when a check fails:
#   1. fresh install state (pm clear): cold start, the system splash, the first run on screen
#      (MApp is created only after the engine attached: ADR-0210, ADR-0326);
#   2. system state through AndroidUi → MobilePlatform: font scale 2.0, animator scale 0 and 0.5,
#      dark and light mode, the tall cutout overlay (insets), and on API 31+ a palette change
#      (theme_customization_overlay_packages) that must reach "System colours";
#   3. the calls, through the debug build's UiCheck instrumentation: haptics (the constant and the
#      View's answer in the log), keep-screen-on (the window flag in dumpsys), the obscured-touch
#      filter, the share sheet for text and for a PNG through the FileProvider (the chooser on
#      screen), the diagnostic bundle (About's share), refused shares, the document picker (a pushed file picked through DocumentsUI and
#      copied back), the battery and notification pages, the signing certificate, leaving;
#   4. predictive back on API 34+ with gesture navigation: an edge swipe, cancelled and committed.
# Screenshots and logcat go to -Out; the report is ui-check.txt (PASS/FAIL lines, RESULT).
#   tools\android\ui-check.ps1 -Serial emulator-5570 -Apk <Unrecorded debug apk> [-Out build\ui-check]
param(
    [Parameter(Mandatory)] [string]$Serial,
    [string]$Apk = "",
    [string]$Out = "build/ui-check"
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'AndroidEmulatorCommon.ps1')
if ($Serial -notmatch '^emulator-\d{4}$') { throw "Refusing '$Serial': the UI check runs on an emulator only." }
Assert-YtmEmulatorSerial $Serial
Assert-YtmEmulatorDevice $Serial
$pkg = 'com.unsignedhub.unrecorded'
$Out = (New-Item -ItemType Directory -Force (Join-Path $Out $Serial)).FullName
$report = Join-Path $Out 'ui-check.txt'
Remove-Item $report -ErrorAction SilentlyContinue
$script:failed = $false

function Shell([string]$command) { Get-YtmAdbOutput $Serial @('shell', $command) }
function Note([string]$text) { Write-Host $text; [IO.File]::AppendAllText($report, "$text`n", (New-Object Text.UTF8Encoding $false)) }
function Check([bool]$ok, [string]$what) { if ($ok) { Note "PASS $what" } else { Note "FAIL $what"; $script:failed = $true } }
function Shot([string]$name) {
    Shell "screencap -p /data/local/tmp/ytm-ui-check.png" | Out-Null
    Get-YtmAdbOutput $Serial @('pull', '/data/local/tmp/ytm-ui-check.png', (Join-Path $Out "$name.png")) | Out-Null
    Shell "rm -f /data/local/tmp/ytm-ui-check.png" | Out-Null
}
function UiLog { Get-YtmAdbOutput $Serial @('logcat', '-d', '-v', 'brief', '-s', 'ytm.ui:*', 'ytm.uicheck:*', 'ytm.host:*', 'ytm.diag:*') }
<# Waits (up to Seconds) for a logcat line matching Pattern written after the last ClearLog. #>
function WaitLog([string]$pattern, [int]$seconds = 15) {
    $until = (Get-Date).AddSeconds($seconds)
    while ((Get-Date) -lt $until) {
        $hit = @((UiLog) -split "`r?`n" | Where-Object { $_ -match $pattern })
        if ($hit.Count -gt 0) { return $hit[-1] }
        Start-Sleep -Milliseconds 500
    }
    return ''
}
function ClearLog { Get-YtmAdbOutput $Serial @('logcat', '-c') | Out-Null }
function TopActivity { (Shell "dumpsys activity activities") -split "`r?`n" | Where-Object { $_ -match 'mResumedActivity|topResumedActivity=' } | Select-Object -First 1 }
<# Runs the UiCheck instrumentation with these actions; returns its report lines. #>
function UiCheck([string]$actions) {
    @((Get-YtmAdbOutput $Serial @('shell', "am instrument -w -e actions '$actions' $pkg/.selftest.UiCheck")) -split "`r?`n")
}
<# Starts UiCheck in the background (for actions that hold the screen while we look). #>
function StartUiCheck([string]$actions) {
    $adb = $YtmAdb; $s = $Serial
    Start-Job { param($adb, $s, $a, $p) & $adb -s $s shell "am instrument -w -e actions '$a' $p/.selftest.UiCheck" } -ArgumentList $adb, $s, $actions, $pkg
}
<# Starts UiCheck in the background and waits until its first action ran in the app (each
   instrumentation run restarts the app, which takes a few seconds on a busy host). #>
function StartUiCheckAndWait([string]$actions) {
    ClearLog
    $job = StartUiCheck $actions
    $first = ($actions -split ',')[0] -replace ':.*$', ''
    $line = WaitLog "ytm\.uicheck.*: $([regex]::Escape($first))" 40
    Start-Sleep -Seconds 2
    return @{ Job = $job; Line = $line }
}
function StopUiCheck($run) { Wait-Job $run.Job -Timeout 60 | Out-Null; $out = @(Receive-Job $run.Job); Remove-Job $run.Job -Force; return ($out -join "`n") }
<# The `dumpsys window windows` blocks of our own windows, joined. #>
function OurWindows {
    $blocks = (Shell "dumpsys window windows") -split '(?m)^\s*Window #'
    ($blocks | Where-Object { ($_ -split "`n")[0] -match [regex]::Escape($pkg) }) -join "`n"
}
function Density { $d = Shell "wm density"; if ($d -match 'Override density: (\d+)') { [int]$matches[1] } elseif ($d -match '(\d+)') { [int]$matches[1] } else { 420 } }
function ScreenSize { $w = Shell "wm size"; if ($w -match '(\d+)x(\d+)\s*$') { @([int]$matches[1], [int]$matches[2]) } else { @(1080, 2400) } }

$api = [int](Shell "getprop ro.build.version.sdk")
Note "ui-check on $Serial (API $api) $(Get-Date -Format s)"

# What we change, read first so the finally block can put it back.
$saved = @{
    font      = Shell "settings get system font_scale"
    animator  = Shell "settings get global animator_duration_scale"
    night     = Shell "cmd uimode night"
    airplane  = Shell "settings get global airplane_mode_on"
    overlays  = Shell "cmd overlay list android"
    custom    = Shell "settings get secure theme_customization_overlay_packages"
    navmode   = Shell "settings get secure navigation_mode"
    stayon    = Shell "settings get global stay_on_while_plugged_in"
}
Note ("saved: font=$($saved.font) animator=$($saved.animator) night='$($saved.night)' airplane=$($saved.airplane) navmode=$($saved.navmode) palette=$($saved.custom)")
$cutoutWasOn = $saved.overlays -match '\[x\] com\.android\.internal\.display\.cutout\.emulation\.tall'
$gesturalWasOn = $false

try {
    # --- 0. Offline and installed ---
    Shell "cmd connectivity airplane-mode enable" | Out-Null
    Check ((Shell "settings get global airplane_mode_on") -eq '1') 'airplane mode on (nothing reaches the network)'
    Shell "svc power stayon true" | Out-Null
    Shell "input keyevent KEYCODE_WAKEUP" | Out-Null
    Shell "wm dismiss-keyguard" | Out-Null
    if ($Apk) {
        $installed = Get-YtmAdbOutput $Serial @('install', '-r', '-t', $Apk)
        Check ($installed -match 'Success') "installed $Apk"
    }
    Shell "pm clear $pkg" | Out-Null
    $test = Shell "pm list instrumentation"
    Check ($test -match "$pkg/\.selftest\.UiCheck|$pkg\.selftest\.UiCheck") 'the debug APK carries the UiCheck instrumentation'
    # The notification permission (API 33+) starts refused after pm clear: the first run's tip shows.

    # --- 1. Cold start: splash → window → first run ---
    ClearLog
    $start = Shell "am start -W -n $pkg/.MainActivity"
    Note ("am start: " + (($start -split "`r?`n" | Where-Object { $_ -match 'TotalTime|WaitTime|Status' }) -join '; '))
    $released = WaitLog 'splash: released' 20
    Check ($released -ne '') "the system splash was handed over on Qt's first frame ($released)"
    $state = WaitLog 'native state:' 20
    Check ($state -match "api=$api") "MobilePlatform got the snapshot ($state)"
    $engine = WaitLog 'engine: created' 30
    Check ($engine -ne '') "the engine started after the window ($engine)"
    Start-Sleep -Seconds 3
    Shot '1-first-run'
    Note "screenshot 1-first-run.png: the first run's sign-in step (MApp exists only after the engine attached)"

    # --- 2. System state ---
    ClearLog
    Shell "settings put system font_scale 2.0" | Out-Null
    $s = WaitLog 'native state: .*font=2' 15
    Check ($s -ne '') "font scale 2.0 reached MobilePlatform ($s)"
    Start-Sleep -Seconds 2
    Shot '2-font-200'
    ClearLog
    Shell "settings put system font_scale 1.0" | Out-Null
    Check ((WaitLog 'native state: .*font=1 ' 15) -ne '') 'font scale back to 1.0'

    Shell "settings put global animator_duration_scale 1" | Out-Null
    WaitLog 'native state: .*animator=1 ' 10 | Out-Null
    ClearLog
    Shell "settings put global animator_duration_scale 0" | Out-Null
    $s = WaitLog 'native state: .*animator=0 animations=0' 15
    Check ($s -ne '') "animator scale 0 turns the UI's animations off ($s)"
    ClearLog
    Shell "settings put global animator_duration_scale 0.5" | Out-Null
    $s = WaitLog 'native state: .*animator=0.5 animations=1' 15
    Check ($s -ne '') "animator scale 0.5 reached Theme ($s)"
    Shell "settings put global animator_duration_scale 1" | Out-Null

    ClearLog
    Shell "cmd uimode night yes" | Out-Null
    $s = WaitLog 'native state: .*dark=1' 15
    Check ($s -ne '') "dark mode reached MobilePlatform ($s)"
    Start-Sleep -Seconds 2
    Shot '3-dark'
    ClearLog
    Shell "cmd uimode night no" | Out-Null
    $s = WaitLog 'native state: .*dark=0' 15
    Check ($s -ne '') "light mode reached MobilePlatform ($s)"
    Start-Sleep -Seconds 2
    Shot '4-light'

    $before = WaitLog 'native state:' 2
    $topBefore = if ($before -match 'insets=([\d.]+),') { [double]$matches[1] } else { -1 }
    ClearLog
    Shell "cmd overlay enable com.android.internal.display.cutout.emulation.tall" | Out-Null
    # Changing an overlay restarts the app's process; take the largest top inset reported within 25 s.
    $topAfter = -1
    $until = (Get-Date).AddSeconds(25)
    while ((Get-Date) -lt $until -and $topAfter -le $topBefore) {
        foreach ($l in ((UiLog) -split "`r?`n" | Where-Object { $_ -match 'native state: .*insets=([\d.]+),' })) {
            if ($l -match 'insets=([\d.]+),') { $topAfter = [math]::Max($topAfter, [double]$matches[1]) }
        }
        Start-Sleep -Milliseconds 500
    }
    # The inset must cover the cutout. API 30's image has none, so the top inset grows; API 37's
    # image has a punch hole already as deep as the emulated one, so it stays.
    $cut = Shell "dumpsys window displays"
    $cutPx = if ($cut -match 'DisplayCutout\{insets=Rect\(\d+, (\d+) - ') { [double]$matches[1] } else { 0 }
    $cutDp = [math]::Round($cutPx * 160 / (Density), 2)
    $grew = $topAfter -gt $topBefore -or $cutDp -le $topBefore + 0.5
    Check ($cutDp -gt 0 -and $topAfter -ge $cutDp - 0.5 -and $grew) "the top inset covers the tall cutout ($topBefore -> $topAfter dp; cutout $cutDp dp)"
    Start-Sleep -Seconds 2
    Shot '5-cutout'
    if (-not $cutoutWasOn) { Shell "cmd overlay disable com.android.internal.display.cutout.emulation.tall" | Out-Null }

    if ($api -ge 31) {
        # Overlay changes restart the app's process: start it again and take its colours first.
        ClearLog
        Shell "am start -W -n $pkg/.MainActivity" | Out-Null
        $first = WaitLog 'state: api=.*accent500=' 20
        ClearLog
        Shell "settings put secure theme_customization_overlay_packages '{\`"android.theme.customization.system_palette\`":\`"B71C1C\`",\`"android.theme.customization.theme_style\`":\`"VIBRANT\`"}'" | Out-Null
        $changed = WaitLog 'state: api=.*accent500=' 30
        $native = WaitLog 'native state:' 5
        $accentBefore = if ($first -match 'accent500=(#\w+)') { $matches[1] } else { '?' }
        $accentAfter = if ($changed -match 'accent500=(#\w+)') { $matches[1] } else { '' }
        Check ($accentAfter -ne '' -and $accentAfter -ne $accentBefore -and $native -match 'dynamicColour=1 systemTheme=1') "a new system palette reaches System colours (before: $first; after: $changed; $native)"
        Start-Sleep -Seconds 2
    } else {
        $s = WaitLog 'native state:' 2
        Check ($s -match 'dynamicColour=0 systemTheme=0') "API ${api}: no dynamic colour, System colours hidden ($s)"
    }

    # --- 3. Calls through MobilePlatform (UiCheck) ---
    ClearLog
    $lines = UiCheck 'state,haptic:confirm,haptic:virtualKey,haptic:longPress,haptic:toggleOn,haptic:segmentTick,haptic:reject,haptic:nonsense,cert,refusedShare,wait:2000'
    $lines | Where-Object { $_ -match '^(PASS|FAIL|RESULT)' } | ForEach-Object { Note "  ui-check: $_" }
    Check (($lines -join "`n") -match 'FAIL haptic:nonsense: refused') 'an unknown haptic kind is refused'
    $haptics = @((UiLog) -split "`r?`n" | Where-Object { $_ -match 'haptic: constant=' })
    $haptics | ForEach-Object { Note "  log: $_" }
    Check ($haptics.Count -ge 6) "six haptics reached View.performHapticFeedback ($($haptics.Count) log lines)"
    Check (($lines -join "`n") -match 'PASS cert: [0-9A-F]{2}(:[0-9A-F]{2}){31}') 'the signing certificate SHA-256 reads back'
    Check (($lines -join "`n") -match 'PASS refusedShare: both refused') 'shares of HTML and of a remote URL are refused before Android'

    $run = StartUiCheckAndWait 'keepScreenOn:1,obscured:1,wait:5000,keepScreenOn:0,obscured:0,wait:2000'
    $ours = OurWindows
    Check ($ours -match 'KEEP_SCREEN_ON') 'keepScreenOnFor sets FLAG_KEEP_SCREEN_ON on our window'
    Start-Sleep -Seconds 5
    $ours = OurWindows
    Check ($ours -notmatch 'KEEP_SCREEN_ON') 'and clears it again'
    Check ((UiLog) -match 'obscured touch filter: true') 'the obscured-touch filter reached the views'
    StopUiCheck $run | Out-Null

    $run = StartUiCheckAndWait 'shareText,wait:5000'
    Shot '6-share-text'
    $top = TopActivity
    Check ($top -match 'Chooser|ResolverActivity|intentresolver') "shareText opens the system share sheet ($top)"
    StopUiCheck $run | Out-Null
    Shell "input keyevent KEYCODE_BACK" | Out-Null

    $run = StartUiCheckAndWait 'shareFile,wait:6000'
    Shot '7-share-file'
    $top = TopActivity
    Check ($top -match 'Chooser|ResolverActivity|intentresolver') "shareFile opens the share sheet with the PNG ($top; preview in 7-share-file.png)"
    Check ((UiLog) -match 'share sheet: image/png') 'the PNG went through the FileProvider'
    $staged = Shell "run-as $pkg ls cache/share"
    Check ($staged -match '^[0-9a-f-]{36}\.png') "the file was staged under a random name in cache/share ($staged)"
    StopUiCheck $run | Out-Null
    Shell "input keyevent KEYCODE_BACK" | Out-Null

    # Settings > About's diagnostic bundle (14.2.5) through the same provider as the share sheet.
    $run = StartUiCheckAndWait 'diagnostics,wait:8000'
    $diag = WaitLog 'bundle ready; opening the share sheet' 15
    Shot '7b-diagnostics'
    $top = TopActivity
    Check ([bool]$diag -and $top -match 'Chooser|ResolverActivity|intentresolver') "the diagnostic bundle opens the share sheet ($top)"
    $bundles = Shell "run-as $pkg ls cache/diagnostics"
    Check ($bundles -match '\.zip') "the bundle was written to cache/diagnostics ($bundles)"
    StopUiCheck $run | Out-Null
    Shell "input keyevent KEYCODE_BACK" | Out-Null

    # The picker: a file in Downloads, picked in DocumentsUI by its name.
    Shell "echo '{\`"ui-check\`":true}' > /sdcard/Download/ytm-ui-check.json" | Out-Null
    # A file the shell wrote is in MediaStore only once scanned; DocumentsUI lists Downloads from there.
    Shell "am broadcast -a android.intent.action.MEDIA_SCANNER_SCAN_FILE -d file:///sdcard/Download/ytm-ui-check.json" | Out-Null
    Start-Sleep -Seconds 2
    $run = StartUiCheckAndWait 'pickFile,wait:30000,picked'
    Shot '8-picker'
    Check ((TopActivity) -match 'documentsui|DocumentsActivity|FilesActivity') 'pickFile opens the system document picker'
    # DocumentsUI ignores injected taps on its file list (it filters touches as obscured), so the
    # drawer is opened by touch and the file is chosen with the keyboard: Tab to it, then Enter.
    function UiDump { Shell "uiautomator dump /data/local/tmp/ytm-ui.xml" | Out-Null; Shell "cat /data/local/tmp/ytm-ui.xml" }
    function Centre([string]$xml, [string]$pattern) {
        if ($xml -match ($pattern + '[^>]*bounds="\[(\d+),(\d+)\]\[(\d+),(\d+)\]"')) {
            return "$([int](([int]$matches[1] + [int]$matches[3]) / 2)) $([int](([int]$matches[2] + [int]$matches[4]) / 2))"
        }
        return ''
    }
    $tapped = $false
    $xml = UiDump
    if ($xml -notmatch 'text="ytm-ui-check\.json"') {
        $at = Centre $xml 'content-desc="Show roots"'
        if ($at) { Shell "input tap $at" | Out-Null; Start-Sleep -Seconds 2 }
        $at = Centre (UiDump) 'text="Downloads"'
        if ($at) { Shell "input tap $at" | Out-Null; Start-Sleep -Seconds 3 }
    }
    for ($i = 0; $i -lt 10 -and -not $tapped; $i++) {
        $xml = UiDump
        if ($xml -match '<node[^>]*resource-id="com\.google\.android\.documentsui:id/item_root"[^>]*focused="true"' -and $xml -match 'text="ytm-ui-check\.json"') {
            Shell "input keyevent KEYCODE_ENTER" | Out-Null
            $tapped = $true
        } else {
            Shell "input keyevent KEYCODE_TAB" | Out-Null
            Start-Sleep -Milliseconds 500
        }
    }
    Start-Sleep -Seconds 2
    Note "  picker: file chosen with the keyboard: $tapped"
    Shell "rm -f /data/local/tmp/ytm-ui.xml" | Out-Null
    $pick = StopUiCheck $run
    $pickLine = ($pick -split "`r?`n" | Where-Object { $_ -match 'picked:' }) -join ' '
    Check ($tapped -and $pickLine -match 'picked /data/.*/cache/picked/[0-9a-f-]{36}\.bin') "the picked document came back as a copy in cache/picked ($pickLine)"
    Shell "rm -f /sdcard/Download/ytm-ui-check.json" | Out-Null

    $run = StartUiCheckAndWait 'settings:battery,wait:4000'
    $top = TopActivity
    Check ($top -match 'Settings|HighPower|BatteryOptimization') "openSystemSettings('battery') opens the battery list ($top)"
    Shot '9-battery'
    StopUiCheck $run | Out-Null
    Shell "input keyevent KEYCODE_BACK" | Out-Null

    $run = StartUiCheckAndWait 'notifications,wait:4000'
    $top = TopActivity
    if ($api -ge 33) { Check ($top -match 'GrantPermissionsActivity|permissioncontroller') "requestNotifications asks for POST_NOTIFICATIONS ($top)" }
    else { Check ($top -match 'Settings|Notification') "requestNotifications opens the notification settings on API $api ($top)" }
    Shot '10-notifications'
    StopUiCheck $run | Out-Null
    Shell "input keyevent KEYCODE_BACK" | Out-Null

    $lines = UiCheck 'leave,wait:1500'
    Start-Sleep -Seconds 1
    Check ((TopActivity) -notmatch "$pkg/") 'moveTaskToBack leaves the app (it keeps running)'

    # --- 4. Predictive back (API 34+, gesture navigation) ---
    if ($api -ge 34) {
        if ($saved.navmode -ne '2') {
            Shell "cmd overlay enable-exclusive --category com.android.internal.systemui.navbar.gestural" | Out-Null
            $gesturalWasOn = $false
            Start-Sleep -Seconds 3
        } else { $gesturalWasOn = $true }
        ClearLog
        Shell "am start -W -n $pkg/.MainActivity" | Out-Null
        Start-Sleep -Seconds 3
        $size = ScreenSize; $mid = [int]($size[1] / 2)
        # A swipe from the left edge that comes back before letting go: cancelled. `input motionevent`
        # keeps one pointer down across the moves (a plain `input swipe` is a straight line).
        Shell "input motionevent DOWN 2 $mid" | Out-Null
        foreach ($x in 60, 140, 220, 140, 60, 10) { Shell "input motionevent MOVE $x $mid" | Out-Null; Start-Sleep -Milliseconds 60 }
        Shell "input motionevent UP 10 $mid" | Out-Null
        Start-Sleep -Seconds 2
        # A long one: committed, delivered as the Back key.
        Shell "input swipe 2 $mid $([int]($size[0] * 0.6)) $mid 500" | Out-Null
        Start-Sleep -Seconds 2
        $back = @((UiLog) -split "`r?`n" | Where-Object { $_ -match 'back: ' })
        $back | ForEach-Object { Note "  log: $_" }
        Check (($back -join "`n") -match 'back: started from the left edge') 'an edge swipe reaches the predictive-back callback'
        Check (($back -join "`n") -match 'back: cancelled') 'a swipe that comes back is cancelled'
        Check (($back -join "`n") -match 'back: invoked') 'a committed swipe is sent as the Back key'
    } else {
        Note "SKIP predictive back: API $api has only the Back key (ADR-0327)"
    }
}
catch {
    Note "FAIL ui-check stopped: $($_.Exception.Message)"
    $script:failed = $true
}
finally {
    $previous = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try {
        Get-YtmAdbOutput $Serial @('logcat', '-d', '-v', 'time') | Set-Content -Encoding utf8 (Join-Path $Out 'logcat.txt')
        Shell "am force-stop $pkg" | Out-Null
        foreach ($k in 'font_scale') { if ($saved.font -and $saved.font -ne 'null') { Shell "settings put system font_scale $($saved.font)" | Out-Null } else { Shell "settings delete system font_scale" | Out-Null } }
        if ($saved.animator -and $saved.animator -ne 'null') { Shell "settings put global animator_duration_scale $($saved.animator)" | Out-Null } else { Shell "settings delete global animator_duration_scale" | Out-Null }
        if ($saved.night -match 'yes') { Shell "cmd uimode night yes" | Out-Null } elseif ($saved.night -match 'auto') { Shell "cmd uimode night auto" | Out-Null } else { Shell "cmd uimode night no" | Out-Null }
        if ($cutoutWasOn) { Shell "cmd overlay enable com.android.internal.display.cutout.emulation.tall" | Out-Null }
        else { Shell "cmd overlay disable com.android.internal.display.cutout.emulation.tall" | Out-Null }
        if ($api -ge 31) {
            # Windows PowerShell hands adb the command line as is: escape the JSON's quotes for adb's parser.
            if ($saved.custom -and $saved.custom -ne 'null') { Shell "settings put secure theme_customization_overlay_packages '$($saved.custom -replace '"', '\"')'" | Out-Null }
            else { Shell "settings delete secure theme_customization_overlay_packages" | Out-Null }
        }
        if ($api -ge 34 -and -not $gesturalWasOn -and $saved.navmode -ne '2') {
            $back = switch ($saved.navmode) { '0' { 'threebutton' } '1' { 'twobutton' } default { 'threebutton' } }
            Shell "cmd overlay enable-exclusive --category com.android.internal.systemui.navbar.$back" | Out-Null
        }
        if ($saved.airplane -ne '1') { Shell "cmd connectivity airplane-mode disable" | Out-Null }
        if ($saved.stayon -and $saved.stayon -ne 'null' -and $saved.stayon -ne '0') { Shell "settings put global stay_on_while_plugged_in $($saved.stayon)" | Out-Null } else { Shell "svc power stayon false" | Out-Null }
        $after = "font=$(Shell 'settings get system font_scale') animator=$(Shell 'settings get global animator_duration_scale') night='$(Shell 'cmd uimode night')' airplane=$(Shell 'settings get global airplane_mode_on') navmode=$(Shell 'settings get secure navigation_mode') cutout=$((Shell 'cmd overlay list android') -match '\[x\] com\.android\.internal\.display\.cutout\.emulation\.tall') palette=$(Shell 'settings get secure theme_customization_overlay_packages')"
        Note "restored: $after"
    } finally { $ErrorActionPreference = $previous }
}
Note $(if ($script:failed) { 'RESULT fail' } else { 'RESULT ok' })
if ($script:failed) { exit 1 }
