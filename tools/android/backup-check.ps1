# ROADMAP 14.2.3: prove a backup of Unrecorded contains nothing (allowBackup=false,
# fullBackupContent=false, data_extraction_rules excluding every domain; PLATFORM_ANDROID.md
# "Storage and secrets"). On an emulator only:
#   1. the app writes marker files into filesDir, noBackupFilesDir, cacheDir and a database dir
#      (run-as; the markers are not secrets);
#   2. backups are switched on with Android's local transport; as a control, the settings provider
#      is backed up and must show up in the transport's store (else the check proves nothing);
#      then `bmgr backupnow` runs for the app;
#   3. the store (/data/data/com.android.localtransport/files on API 30+, /data/cache/backup on
#      older images; needs root) is searched for the package name, its base64 form (the @pm@
#      metadata keys) and the markers; the bmgr output and the findings are saved;
#   4. the transport, the backup switch and adbd's root state are put back.
#   tools\android\backup-check.ps1 -Serial emulator-5570 [-Apk <apk>] [-Out build\backup-check]
param(
    [string]$Serial = "",
    [string]$Apk = "",
    [string]$Out = "build/backup-check"
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'AndroidEmulatorCommon.ps1')
$serial = Resolve-YtmEmulatorSerial $Serial
Assert-YtmEmulatorDevice $serial
$pkg = 'com.unsignedhub.unrecorded'
$marker = 'ytm-backup-marker-7d1f'
$Out = (New-Item -ItemType Directory -Force $Out).FullName   # absolute: .NET does not follow Set-Location
$log = Join-Path $Out 'backup-check.txt'
Remove-Item $log -ErrorAction SilentlyContinue

# adb joins its arguments and the device shell parses the result, so anything with a redirect, a
# glob or `sh -c` goes as one string (single quotes only: PowerShell 5.1 mangles embedded ").
function Shell([string[]]$a) { @((Get-YtmAdbOutput $serial (@('shell') + $a)) -join "`n" -split "`r?`n") }   # one line per element
function Note([string]$text) { Write-Host $text; [IO.File]::AppendAllText($log, "$text`n", (New-Object Text.UTF8Encoding $false)) }

if ($Apk) { Invoke-YtmAdb $serial @('install', '-r', '-t', $Apk) | Out-Null; Note "installed $Apk" }
$wasEnabled = (Shell @('bmgr', 'enabled')) -join ' '
$oldTransport = ((Shell @('bmgr', 'list', 'transports')) | Where-Object { $_ -match '^\s*\*' }) -replace '^\s*\*\s*', ''
Note "before: $wasEnabled; transport '$oldTransport'"

$failed = $false
try {
    # 1. Markers in every app directory.
    foreach ($dir in 'files', 'no_backup', 'cache', 'databases', 'shared_prefs') {
        Shell @('run-as', $pkg, 'mkdir', '-p', $dir) | Out-Null
        Shell @("run-as $pkg sh -c 'echo $marker > $dir/$marker.txt'") | Out-Null
    }
    $markers = @(Shell @("run-as $pkg sh -c 'ls */$marker.txt'") | Where-Object { $_ -match $marker })
    Note ("markers written: " + ($markers -join ', '))
    if ($markers.Count -ne 5) { throw "expected 5 marker files, found $($markers.Count)" }

    # 2. A real backup pass through the local transport.
    Invoke-YtmAdb $serial @('root') | Out-Null
    Invoke-YtmAdb $serial @('wait-for-device') | Out-Null
    Start-Sleep -Seconds 2
    Shell @('bmgr', 'enable', 'true') | Out-Null
    Shell @('bmgr', 'transport', 'com.android.localtransport/.LocalTransport') | Out-Null
    $transport = 'com.android.localtransport/.LocalTransport'
    $stores = '/data/data/com.android.localtransport/files /data/cache/backup'
    $control = 'com.android.providers.settings'
    Shell @('bmgr', 'wipe', $transport, $control) | Out-Null
    Shell @('bmgr', 'wipe', $transport, $pkg) | Out-Null
    $controlRun = Shell @('bmgr', 'backupnow', $control)
    Note "control (bmgr backupnow $control):"; $controlRun | ForEach-Object { Note "  $_" }
    $controlStored = @(Shell @("find $stores -name $control 2>/dev/null") | Where-Object { $_ -and $_.Trim() })
    if ($controlStored.Count -eq 0) { throw "control: $control is not in the transport store, so the store can't show what a backup holds" }
    Note ("control stored at: " + ($controlStored -join ', '))
    $backup = Shell @('bmgr', 'backupnow', $pkg)
    Note "bmgr backupnow:"; $backup | ForEach-Object { Note "  $_" }

    # 3. What the transport stored.
    $pkg64 = [Convert]::ToBase64String([Text.Encoding]::ASCII.GetBytes($pkg))
    $stored = Shell @("find $stores -path '*$pkg*' -o -name '$pkg64' 2>/dev/null; grep -rl $marker $stores 2>/dev/null")
    $stored = @($stored | Where-Object { $_ -and $_.Trim() })
    Note ("transport store entries for the app: " + $stored.Count)
    $stored | ForEach-Object { Note "  $_" }
    $refused = ($backup -join "`n") -match 'not allowed|not eligible|BackupNotAllowed|Package .* with result: Backup is not allowed'
    if ($stored.Count -gt 0) { $failed = $true; Note 'FAIL: the backup holds app data' }
    elseif (-not $refused) { Note 'NOTE: bmgr did not say "not allowed"; the store is still empty' }
    if (-not $failed) { Note 'PASS: nothing of the app is in the backup' }
}
finally {
    # 4. Put the emulator back.
    $previous = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try {
        Shell @('bmgr', 'wipe', 'com.android.localtransport/.LocalTransport', 'com.android.providers.settings') | Out-Null   # the control's data
        if ($oldTransport) { Shell @('bmgr', 'transport', $oldTransport) | Out-Null }
        if ($wasEnabled -notmatch 'currently enabled') { Shell @('bmgr', 'enable', 'false') | Out-Null }
        foreach ($dir in 'files', 'no_backup', 'cache', 'databases', 'shared_prefs') { Shell @("run-as $pkg rm -f $dir/$marker.txt") | Out-Null }
        Invoke-YtmAdb $serial @('unroot') | Out-Null
        Invoke-YtmAdb $serial @('wait-for-device') | Out-Null
    } finally { $ErrorActionPreference = $previous }
}
if ($failed) { exit 1 }
