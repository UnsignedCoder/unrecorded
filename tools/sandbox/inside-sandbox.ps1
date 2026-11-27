# Runs INSIDE Windows Sandbox (a fresh, throwaway Windows) for the Exit M9 check.
# The host's out\ folder is mapped read-only at C:\M9\out, results go to C:\M9\results (mapped
# read-write to the host's local\m9-sandbox). Steps: silent per-user install, check files and the
# Start-menu shortcut, launch, wait for the first frame in the log, then leave the app open for the
# user to sign in and play. `-Uninstall` (run from the sandbox desktop shortcut afterwards)
# uninstalls silently and checks nothing is left behind.
param([switch]$Uninstall)
$ErrorActionPreference = 'Continue'
$Results = 'C:\M9\results'
New-Item -ItemType Directory -Force $Results | Out-Null
$Report = Join-Path $Results ($(if ($Uninstall) { 'uninstall.txt' } else { 'install.txt' }))
function Note([string]$Text) { "$(Get-Date -Format 'HH:mm:ss')  $Text" | Tee-Object -FilePath $Report -Append }
$AppDir = Join-Path $env:LOCALAPPDATA 'Programs\Unrecorded'

if ($Uninstall) {
    Get-Process ytm-desktop -ErrorAction SilentlyContinue | ForEach-Object { $null = $_.CloseMainWindow(); $_.WaitForExit(10000) | Out-Null }
    $Uninstaller = Get-ChildItem $AppDir -Filter 'unins*.exe' -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $Uninstaller) { Note 'FAIL no uninstaller found'; exit 1 }
    $p = Start-Process $Uninstaller.FullName -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART' -PassThru -Wait
    Note "uninstaller exit code $($p.ExitCode)"
    Start-Sleep -Seconds 3
    Note ("app folder left behind: {0}" -f (Test-Path $AppDir))
    $Shortcut = Get-ChildItem "$env:APPDATA\Microsoft\Windows\Start Menu\Programs" -Recurse -Filter 'Unrecorded*.lnk' -ErrorAction SilentlyContinue
    Note ("start-menu shortcut left behind: {0}" -f [bool]$Shortcut)
    $Uninst = Get-ChildItem 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall' -ErrorAction SilentlyContinue | Where-Object { (Get-ItemProperty $_.PSPath).DisplayName -eq 'Unrecorded' }
    Note ("uninstall entry left behind: {0}" -f [bool]$Uninst)
    Note ("user data folder kept (asked before deleting): {0}" -f (Test-Path "$env:APPDATA\Unrecorded"))
    exit 0
}

$Setup = Get-ChildItem 'C:\M9\out' -Filter 'Unrecorded-*-setup.exe' | Sort-Object LastWriteTime | Select-Object -Last 1
if (-not $Setup) { Note 'FAIL no installer in C:\M9\out'; exit 1 }
Note "installer: $($Setup.Name) ($([math]::Round($Setup.Length / 1MB, 1)) MB)"
$Sums = Get-Content 'C:\M9\out\SHA256SUMS' -ErrorAction SilentlyContinue | Where-Object { $_ -match [regex]::Escape($Setup.Name) }
$Hash = (Get-FileHash $Setup.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
Note ("SHA256 matches SHA256SUMS: {0}" -f ($Sums -and $Sums.ToLowerInvariant().Contains($Hash)))
Note ("WebView2 Evergreen in the sandbox: {0}" -f ((Get-ItemProperty 'HKLM:\SOFTWARE\WOW6432Node\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}' -ErrorAction SilentlyContinue).pv))
$p = Start-Process $Setup.FullName -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', "/LOG=$Results\setup.log" -PassThru -Wait
Note "installer exit code $($p.ExitCode)"
Note ("installed to {0}: {1}" -f $AppDir, (Test-Path (Join-Path $AppDir 'ytm-desktop.exe')))
$Shortcut = Get-ChildItem "$env:APPDATA\Microsoft\Windows\Start Menu\Programs" -Recurse -Filter 'Unrecorded*.lnk' -ErrorAction SilentlyContinue
Note ("start-menu shortcut: {0}" -f [bool]$Shortcut)
Note ("nothing registered under unrecorded:// (opt-in only): {0}" -f (-not (Test-Path 'HKCU:\Software\Classes\unrecorded')))
$App = Start-Process (Join-Path $AppDir 'ytm-desktop.exe') -PassThru
Start-Sleep -Seconds 15
$Log = Get-ChildItem "$env:LOCALAPPDATA\Unrecorded\logs" -Filter 'ytm.log' -ErrorAction SilentlyContinue | Select-Object -First 1
if ($Log) {
    Copy-Item $Log.FullName (Join-Path $Results 'ytm-first-run.log') -Force
    Select-String -Path $Log.FullName -Pattern 'starting|First frame|Engine API|Backend:|WebView2|Critical|Error' | Select-Object -First 12 | ForEach-Object { Note ("log: " + $_.Line) }
} else {
    Note 'FAIL no app log after 15 s'
}
Note ("app still running after 15 s: {0}" -f (-not $App.HasExited))
# The sign-in and the play test are the user's: a desktop shortcut runs the uninstall check afterwards.
$Desktop = [Environment]::GetFolderPath('Desktop')
Set-Content -Path (Join-Path $Desktop 'M9 - uninstall check.cmd') -Value 'powershell -NoProfile -ExecutionPolicy Bypass -File C:\M9\tools\inside-sandbox.ps1 -Uninstall'
Note 'NEXT: sign in, play a track, then double-click "M9 - uninstall check" on the sandbox desktop'
