# Shared by tools/android/emulator.ps1 and tools/android/adb-run.ps1 (ROADMAP 14.0.5, ADR-0249).
# Dot-source it. Every adb call in these scripts goes through Invoke-YtmAdb, which refuses any
# serial that is not a running local emulator: a phone may be plugged in over USB, and these
# scripts must never touch it. Nothing here runs adb without -s.

$YtmSdkRoot = if ($env:ANDROID_SDK_ROOT) { $env:ANDROID_SDK_ROOT }
              elseif ($env:YTM_ANDROID_SDK_ROOT) { $env:YTM_ANDROID_SDK_ROOT }
              else { Join-Path $env:LOCALAPPDATA 'Android\Sdk' }
$YtmAdb      = Join-Path $YtmSdkRoot 'platform-tools\adb.exe'
$YtmEmulator = Join-Path $YtmSdkRoot 'emulator\emulator.exe'
if (-not $env:JAVA_HOME) {
    # avdmanager needs a JDK; the pinned one (tools/dev-shell-android.ps1).
    $env:JAVA_HOME = Join-Path $env:LOCALAPPDATA 'Programs\Temurin\jdk-21.0.13.1+2'
}
$env:ANDROID_SDK_ROOT = $YtmSdkRoot
$env:ANDROID_HOME     = $YtmSdkRoot

# The emulator's console ports are the even ports 5554 to 5682; its adb port is console + 1, and
# adb names it emulator-<console port>.
$YtmEmulatorPortMin = 5554
$YtmEmulatorPortMax = 5682

# One AVD per API level: the oldest and the newest the app supports (ADR-0260). Fixed console
# ports keep the serials stable (emulator-5570, emulator-5572) and out of Android Studio's way,
# which starts at 5554. Pins: tools/dev-shell-android.ps1 and docs/DEPENDENCIES.md.
$YtmAvds = [ordered]@{
    '30' = @{ Name = 'ytm-api30'; Package = 'system-images;android-30;google_apis;x86_64';   Port = 5570 }
    '37' = @{ Name = 'ytm-api37'; Package = 'system-images;android-37.0;google_apis;x86_64'; Port = 5572 }
}

<# Serials (emulator-NNNN) of the emulators running on this PC, found by the console ports their
   qemu process listens on. Does not call adb, so it can't reach a USB device. #>
function Get-YtmRunningEmulators {
    $ids = @(Get-Process -Name 'qemu-system-*', 'emulator*' -ErrorAction SilentlyContinue | ForEach-Object Id)
    if (-not $ids) { return @() }
    $ports = Get-NetTCPConnection -State Listen -ErrorAction SilentlyContinue | Where-Object {
        ($ids -contains $_.OwningProcess) -and $_.LocalPort -ge $YtmEmulatorPortMin -and
        $_.LocalPort -le $YtmEmulatorPortMax -and ($_.LocalPort % 2 -eq 0)
    } | ForEach-Object LocalPort | Sort-Object -Unique
    return @($ports | ForEach-Object { "emulator-$_" })
}

# Serials this process has already seen listening, with when (Assert-YtmEmulatorSerial). The port
# table query takes about half a second, and adb-run.ps1 makes several adb calls per test.
$script:YtmCheckedSerials = @{}

<# Throws unless Serial is emulator-NNNN with NNNN a console port a local emulator listens on.
   The port table is read again when this process last saw the serial over 30 s ago. #>
function Assert-YtmEmulatorSerial([string]$Serial) {
    # Opt-in for one named test phone: YTM_ANDROID_TEST_DEVICE must equal the serial exactly.
    # Never set it for a personal phone.
    if ($env:YTM_ANDROID_TEST_DEVICE -and $Serial -ceq $env:YTM_ANDROID_TEST_DEVICE) { return }
    if ($Serial -notmatch '^emulator-(\d{4})$') {
        throw "Refusing serial '$Serial': these scripts only talk to an emulator (emulator-NNNN), never to a physical device."
    }
    $port = [int]$matches[1]
    if ($port -lt $YtmEmulatorPortMin -or $port -gt $YtmEmulatorPortMax -or $port % 2) {
        throw "Refusing serial '$Serial': $port is not an emulator console port."
    }
    $seen = $script:YtmCheckedSerials[$Serial]
    if ($seen -and ((Get-Date) - $seen).TotalSeconds -lt 30) { return }
    if ((Get-YtmRunningEmulators) -notcontains $Serial) {
        $script:YtmCheckedSerials.Remove($Serial)
        throw "No local emulator is listening on console port $port ($Serial). Start one: tools\android\emulator.ps1 start -Api 30|37"
    }
    $script:YtmCheckedSerials[$Serial] = Get-Date
}

<# Runs adb against one emulator: always "adb -s <serial> <AdbArgs>", after Assert-YtmEmulatorSerial.
   Pass the adb arguments as one array (@('install', '-r', $apk)). Output goes to the pipeline;
   $LASTEXITCODE is adb's. #>
function Invoke-YtmAdb([string]$Serial, [string[]]$AdbArgs) {
    Assert-YtmEmulatorSerial $Serial
    & $YtmAdb -s $Serial @AdbArgs
}

<# Like Invoke-YtmAdb, for queries: returns trimmed stdout, drops stderr (device not yet online). #>
function Get-YtmAdbOutput([string]$Serial, [string[]]$AdbArgs) {
    Assert-YtmEmulatorSerial $Serial
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'   # adb's stderr must not become a terminating error here
    try { $out = & $YtmAdb -s $Serial @AdbArgs 2>$null } finally { $ErrorActionPreference = $previous }
    if ($null -eq $out) { return '' }
    return (($out | Out-String).Trim())
}

<# Second check, once the device answers: the system says it is an emulator (qemu). #>
function Assert-YtmEmulatorDevice([string]$Serial) {
    if ($env:YTM_ANDROID_TEST_DEVICE -and $Serial -ceq $env:YTM_ANDROID_TEST_DEVICE) { return }
    # An empty answer is adb failing (it happens under load or while the adb server reconnects),
    # not a "no": ask again a few times. Any other answer than 1 still refuses at once.
    for ($attempt = 1; $attempt -le 4; $attempt++) {
        $qemu = Get-YtmAdbOutput $Serial @('shell', 'getprop', 'ro.boot.qemu')
        if ($qemu -ne '1') { $qemu = Get-YtmAdbOutput $Serial @('shell', 'getprop', 'ro.kernel.qemu') }
        if ($qemu -eq '1') { return }
        if ($qemu -ne '') { break }
        Start-Sleep -Seconds $attempt
    }
    throw "$Serial does not report ro.boot.qemu=1 or ro.kernel.qemu=1: not an emulator, refusing."
}

<# The serial to use: the one given, else YTM_ANDROID_SERIAL, else the only running emulator. #>
function Resolve-YtmEmulatorSerial([string]$Serial) {
    if (-not $Serial) { $Serial = $env:YTM_ANDROID_SERIAL }
    if (-not $Serial) {
        $running = @(Get-YtmRunningEmulators)
        if ($running.Count -eq 1) { $Serial = $running[0] }
        elseif ($running.Count -eq 0) { throw 'No emulator is running. Start one: tools\android\emulator.ps1 start -Api 30|37' }
        else { throw "Several emulators are running ($($running -join ', ')): pass -Serial or set YTM_ANDROID_SERIAL." }
    }
    Assert-YtmEmulatorSerial $Serial
    return $Serial
}
