# Installs an APK on the emulator, starts it, and checks that it is still running after a
# settle time; saves its logcat and a screenshot under out\android (ROADMAP 14.0.4, ADR-0249).
# Emulator only, like the other scripts here: every adb call is "adb -s emulator-NNNN".
#
#   tools\android\run-apk.ps1 -Apk <file.apk> [-Serial emulator-NNNN] [-Name hello-api30]
#
# Exit code 0 if the app's process is alive after -SettleSec and logcat shows no fatal error
# from it; 1 otherwise.

param(
    [Parameter(Mandatory)] [string]$Apk,
    [string]$Serial,
    [string]$Package = 'com.unsignedhub.unrecorded',
    [string]$Activity = 'org.qtproject.qt.android.bindings.QtActivity',
    [string]$Name,
    [int]$SettleSec = 15
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'AndroidEmulatorCommon.ps1')
$repo = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$outDir = Join-Path $repo 'out\android'
New-Item -ItemType Directory -Force $outDir | Out-Null

$Serial = Resolve-YtmEmulatorSerial $Serial
Assert-YtmEmulatorDevice $Serial
$api = Get-YtmAdbOutput $Serial @('shell', 'getprop', 'ro.build.version.sdk')
if (-not $Name) { $Name = "$([IO.Path]::GetFileNameWithoutExtension($Apk))-api$api" }

function Invoke-Checked([string[]]$AdbArgs) {
    $ErrorActionPreference = 'Continue'
    $out = Invoke-YtmAdb $Serial $AdbArgs 2>&1
    if ($LASTEXITCODE) { throw "adb $($AdbArgs -join ' ') failed: $($out | Out-String)" }
    return $out
}

Write-Host "Installing $Apk on $Serial (API $api)"
Invoke-Checked @('install', '-r', '-t', (Resolve-Path $Apk).Path) | Out-Host
Invoke-Checked @('logcat', '-c') | Out-Null
$start = Invoke-Checked @('shell', 'am', 'start', '-W', '-n', "$Package/$Activity")
$start | Out-Host
Start-Sleep -Seconds $SettleSec

$appPid = Get-YtmAdbOutput $Serial @('shell', 'pidof', $Package)
$log = Join-Path $outDir "$Name.logcat.txt"
$ErrorActionPreference = 'Continue'
Invoke-YtmAdb $Serial @('logcat', '-d', '-v', 'threadtime') 2>$null | Set-Content -Encoding utf8 $log
$ErrorActionPreference = 'Stop'

# Screenshot: exec-out keeps the PNG bytes binary (shell would turn \n into \r\n).
$png = Join-Path $outDir "$Name.png"
$psi = New-Object System.Diagnostics.ProcessStartInfo $YtmAdb, "-s $Serial exec-out screencap -p"
$psi.UseShellExecute = $false; $psi.RedirectStandardOutput = $true
Assert-YtmEmulatorSerial $Serial
$proc = [System.Diagnostics.Process]::Start($psi)
$file = [IO.File]::Create($png)
try { $proc.StandardOutput.BaseStream.CopyTo($file) } finally { $file.Dispose() }
$proc.WaitForExit()

$appLines = if ($appPid) { @(Get-Content $log | Where-Object { $_ -match "^\S+\s+\S+\s+$appPid\s" }) } else { @() }
$fatal = @(Get-Content $log | Where-Object { $_ -match 'FATAL EXCEPTION|Fatal signal|AndroidRuntime: Process: ' -and $_ -match [regex]::Escape($Package) -or ($appPid -and $_ -match "^\S+\s+\S+\s+$appPid\s.*\sF\s") })
Write-Host "pid: $(if ($appPid) { $appPid } else { 'not running' }); $($appLines.Count) logcat lines from it; log $log; screenshot $png ($((Get-Item $png).Length) bytes)"
$appLines | Where-Object { $_ -match '\s[IWE]\s+(Qt|qt|libapp|default)' } | Select-Object -First 15 | ForEach-Object { "  $_" }
if (-not $appPid -or $fatal) {
    $fatal | Select-Object -First 10 | ForEach-Object { "  $_" }
    Write-Host 'FAILED: the app is not running or crashed.'
    exit 1
}
Write-Host 'OK: the app started and is running.'
exit 0
