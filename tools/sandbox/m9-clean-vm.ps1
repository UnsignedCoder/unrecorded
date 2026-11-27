# Exit M9 clean-VM test on Windows Sandbox (Windows 11 Pro; enable once, elevated:
#   Enable-WindowsOptionalFeature -Online -FeatureName Containers-DisposableClientVM -All
# then restart). Writes a .wsb that maps out\ read-only and local\m9-sandbox read-write, with
# networking on (sign-in and streaming need it) and no clipboard or printer redirection, then opens it.
# Results land in local\m9-sandbox (gitignored). The sandbox is discarded when its window closes.
param([string]$Out = (Join-Path (Split-Path $PSScriptRoot -Parent | Split-Path -Parent) 'out'))
$ErrorActionPreference = 'Stop'
$Root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
if (-not (Test-Path "$env:windir\System32\WindowsSandbox.exe")) {
    throw 'Windows Sandbox is not enabled (see the comment at the top of this script; it needs a restart).'
}
$Out = (Resolve-Path $Out).Path
if (-not (Get-ChildItem $Out -Filter 'Unrecorded-*-setup.exe' -ErrorAction SilentlyContinue)) { throw "No installer in $Out (run tools\package.ps1 first)." }
$Results = Join-Path $Root 'local\m9-sandbox'
New-Item -ItemType Directory -Force $Results | Out-Null
$Wsb = Join-Path $Results 'm9.wsb'
$Config = @"
<Configuration>
  <Networking>Enable</Networking>
  <ClipboardRedirection>Disable</ClipboardRedirection>
  <PrinterRedirection>Disable</PrinterRedirection>
  <AudioInput>Disable</AudioInput>
  <VideoInput>Disable</VideoInput>
  <ProtectedClient>Enable</ProtectedClient>
  <MappedFolders>
    <MappedFolder><HostFolder>$Out</HostFolder><SandboxFolder>C:\M9\out</SandboxFolder><ReadOnly>true</ReadOnly></MappedFolder>
    <MappedFolder><HostFolder>$PSScriptRoot</HostFolder><SandboxFolder>C:\M9\tools</SandboxFolder><ReadOnly>true</ReadOnly></MappedFolder>
    <MappedFolder><HostFolder>$Results</HostFolder><SandboxFolder>C:\M9\results</SandboxFolder><ReadOnly>false</ReadOnly></MappedFolder>
  </MappedFolders>
  <LogonCommand>
    <Command>powershell -NoProfile -ExecutionPolicy Bypass -File C:\M9\tools\inside-sandbox.ps1</Command>
  </LogonCommand>
</Configuration>
"@
Set-Content -Path $Wsb -Value $Config -Encoding UTF8
Write-Output "Opening Windows Sandbox; results will appear in $Results"
Start-Process $Wsb
