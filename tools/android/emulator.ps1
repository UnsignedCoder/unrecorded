# The Android emulator for local tests and CI (ROADMAP 14.0.5, ADR-0249): creates the two AVDs and
# starts one headless, waits for it to boot, stops it. Only emulators: every adb call goes through
# AndroidEmulatorCommon.ps1, which refuses any serial that isn't a running local emulator.
#
#   tools\android\emulator.ps1 check                 # hypervisor (WHPX/AEHD) usable?
#   tools\android\emulator.ps1 create [-Api 30|37]   # AVD ytm-api30 / ytm-api37 (both if -Api is omitted)
#   tools\android\emulator.ps1 start -Api 37         # headless, waits for boot, prints the serial
#   tools\android\emulator.ps1 stop  -Api 37         # or -Serial emulator-5572
#   tools\android\emulator.ps1 list                  # AVDs and running emulators
#
# start prints the serial (emulator-5570 for API 30, emulator-5572 for API 37) as its last line;
# tools\android\adb-run.ps1 picks it up from YTM_ANDROID_SERIAL or finds the only running one.
# The emulator's own output goes to out\android\emulator-<port>.log.

param(
    [Parameter(Mandatory, Position = 0)]
    [ValidateSet('check', 'create', 'start', 'stop', 'list')]
    [string]$Command,
    [ValidateSet('30', '37')]
    [string]$Api,
    [string]$Serial,
    # swiftshader_indirect renders in software: works with no window and no GPU driver quirks,
    # and screencap returns real frames. 'host' is faster when a window is wanted.
    [string]$Gpu = 'swiftshader_indirect',
    # Cold boot by default, so every run starts from the same state; -Snapshot loads and saves
    # the quick-boot snapshot instead (faster, for local iteration).
    [switch]$Snapshot,
    [switch]$Window,
    [int]$BootTimeoutSec = 600,
    [int]$MemoryMb = 3072
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'AndroidEmulatorCommon.ps1')
$repo   = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$logDir = Join-Path $repo 'out\android'

function Get-AvdHome {
    if ($env:ANDROID_AVD_HOME) { return $env:ANDROID_AVD_HOME }
    $userHome = if ($env:ANDROID_USER_HOME) { $env:ANDROID_USER_HOME } else { Join-Path $env:USERPROFILE '.android' }
    return Join-Path $userHome 'avd'
}

function Get-SelectedAvds {
    if ($Api) { return @($YtmAvds[$Api]) }
    return @($YtmAvds.Values)
}

function Invoke-Check {
    if (-not (Test-Path $YtmEmulator)) { throw "Emulator not installed at ${YtmEmulator}: sdkmanager --channel=0 emulator (docs/BUILD.md 'Android')." }
    & $YtmEmulator -accel-check
    $code = $LASTEXITCODE
    & $YtmEmulator -version | Select-Object -First 1
    if ($code) { throw "No usable hypervisor for the emulator (accel-check exit $code). Turn on 'Windows Hypervisor Platform' in Windows Features." }
}

function Invoke-Create {
    $avdmanager = Join-Path $YtmSdkRoot 'cmdline-tools\latest\bin\avdmanager.bat'
    foreach ($avd in Get-SelectedAvds) {
        $imageDir = Join-Path $YtmSdkRoot ($avd.Package -replace ';', '\')
        if (-not (Test-Path (Join-Path $imageDir 'system.img'))) {
            throw "$($avd.Package) is not installed: sdkmanager --channel=0 `"$($avd.Package)`" (pins in docs/DEPENDENCIES.md)."
        }
        # 'no' answers "Do you wish to create a custom hardware profile?".
        'no' | & $avdmanager create avd --force --name $avd.Name --package $avd.Package --device pixel_6 --abi google_apis/x86_64
        if ($LASTEXITCODE) { throw "avdmanager failed for $($avd.Name)" }
        # Settings for headless tests: enough RAM for Qt Quick and the engine, a small data
        # partition (the PC's disk), a hardware keyboard so input tests don't pop the IME.
        $config = Join-Path (Get-AvdHome) "$($avd.Name).avd\config.ini"
        $settings = [ordered]@{
            'hw.ramSize' = "$MemoryMb"; 'vm.heapSize' = '256'; 'disk.dataPartition.size' = '4G'
            'hw.keyboard' = 'yes'; 'hw.audioInput' = 'no'; 'hw.audioOutput' = 'no'
            'hw.camera.back' = 'none'; 'hw.camera.front' = 'none'; 'hw.gps' = 'no'
            'fastboot.forceColdBoot' = 'yes'; 'showDeviceFrame' = 'no'
        }
        $lines = @(Get-Content $config | Where-Object { $_ -notmatch "^($(($settings.Keys | ForEach-Object { [regex]::Escape($_) }) -join '|'))\s*=" })
        $lines += $settings.GetEnumerator() | ForEach-Object { "$($_.Key)=$($_.Value)" }
        [IO.File]::WriteAllLines($config, $lines, (New-Object Text.UTF8Encoding $false))
        Write-Host "Created AVD $($avd.Name) ($($avd.Package)) at $(Split-Path $config)"
    }
}

function Wait-Boot([string]$SerialToWait, [System.Diagnostics.Process]$Process) {
    $deadline = (Get-Date).AddSeconds($BootTimeoutSec)
    $phase = 'waiting for the emulator to listen'
    while ((Get-Date) -lt $deadline) {
        if ($Process -and $Process.HasExited) { throw "The emulator exited during boot (code $($Process.ExitCode)); see $logDir." }
        if ((Get-YtmRunningEmulators) -contains $SerialToWait) {
            $phase = 'waiting for sys.boot_completed'
            if ((Get-YtmAdbOutput $SerialToWait @('shell', 'getprop', 'sys.boot_completed')) -eq '1') {
                # The package manager answers a little after boot_completed.
                if ((Get-YtmAdbOutput $SerialToWait @('shell', 'pm', 'path', 'android')) -like 'package:*') { return }
                $phase = 'waiting for the package manager'
            }
        }
        Start-Sleep -Seconds 3
    }
    throw "$SerialToWait did not boot within $BootTimeoutSec s ($phase)."
}

function Invoke-Start {
    if (-not $Api) { throw 'start needs -Api 30 or -Api 37.' }
    $avd = $YtmAvds[$Api]
    $serialToStart = "emulator-$($avd.Port)"
    if ((Get-YtmRunningEmulators) -contains $serialToStart) {
        Write-Host "$serialToStart is already running."
        Wait-Boot $serialToStart $null
        Assert-YtmEmulatorDevice $serialToStart
        Write-Output $serialToStart
        return
    }
    if (-not (Test-Path (Join-Path (Get-AvdHome) "$($avd.Name).avd"))) { throw "AVD $($avd.Name) not found: tools\android\emulator.ps1 create -Api $Api" }
    New-Item -ItemType Directory -Force $logDir | Out-Null
    $arguments = @('-avd', $avd.Name, '-port', "$($avd.Port)", '-no-audio', '-no-boot-anim', '-gpu', $Gpu, '-memory', "$MemoryMb")
    if (-not $Window) { $arguments += '-no-window' }
    if (-not $Snapshot) { $arguments += '-no-snapshot' }
    $log = Join-Path $logDir "emulator-$($avd.Port).log"
    $started = Get-Date
    $process = Start-Process -FilePath $YtmEmulator -ArgumentList $arguments -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput $log -RedirectStandardError "$log.err"
    Write-Host "Started $($avd.Name) (pid $($process.Id)) as $serialToStart; log $log"
    Wait-Boot $serialToStart $process
    Assert-YtmEmulatorDevice $serialToStart
    # Test-friendly state: screen awake and unlocked, no animations, and no crash/ANR dialogs
    # (System UI on API 37 under software rendering often reports an ANR just after boot, and
    # the dialog then covers the screen; app crashes still show in logcat).
    foreach ($cmd in @(
            @('shell', 'settings', 'put', 'global', 'hide_error_dialogs', '1'),
            @('shell', 'input', 'keyevent', 'KEYCODE_WAKEUP'),
            @('shell', 'wm', 'dismiss-keyguard'),
            @('shell', 'settings', 'put', 'global', 'window_animation_scale', '0'),
            @('shell', 'settings', 'put', 'global', 'transition_animation_scale', '0'),
            @('shell', 'settings', 'put', 'global', 'animator_duration_scale', '0'))) {
        Get-YtmAdbOutput $serialToStart $cmd | Out-Null
    }
    $release = Get-YtmAdbOutput $serialToStart @('shell', 'getprop', 'ro.build.version.release')
    $sdk = Get-YtmAdbOutput $serialToStart @('shell', 'getprop', 'ro.build.version.sdk')
    Write-Host ("Booted {0}: Android {1} (API {2}) in {3:n0} s" -f $serialToStart, $release, $sdk, ((Get-Date) - $started).TotalSeconds)
    Write-Output $serialToStart
}

function Invoke-Stop {
    $targets = if ($Serial) { @($Serial) } elseif ($Api) { @("emulator-$($YtmAvds[$Api].Port)") } else { @(Get-YtmRunningEmulators) }
    foreach ($target in $targets) {
        if ((Get-YtmRunningEmulators) -notcontains $target) { Write-Host "$target is not running."; continue }
        $port = [int]($target -replace '^emulator-', '')
        $owner = (Get-NetTCPConnection -State Listen -LocalPort $port -ErrorAction SilentlyContinue | Select-Object -First 1).OwningProcess
        Get-YtmAdbOutput $target @('emu', 'kill') | Out-Null
        $deadline = (Get-Date).AddSeconds(60)
        while ((Get-Date) -lt $deadline -and (Get-YtmRunningEmulators) -contains $target) { Start-Sleep -Seconds 1 }
        if ((Get-YtmRunningEmulators) -contains $target -and $owner) {
            Write-Warning "$target did not stop on 'emu kill'; ending its process $owner."
            Stop-Process -Id $owner -Force
        }
        Write-Host "Stopped $target."
    }
}

function Invoke-List {
    Write-Host 'AVDs:'
    & $YtmEmulator -list-avds | ForEach-Object { "  $_" }
    $running = @(Get-YtmRunningEmulators)
    Write-Host "Running emulators: $(if ($running) { $running -join ', ' } else { 'none' })"
}

switch ($Command) {
    'check'  { Invoke-Check }
    'create' { Invoke-Create }
    'start'  { Invoke-Start }
    'stop'   { Invoke-Stop }
    'list'   { Invoke-List }
}
